"""Additional checks against the rebuilt ARM firmware; run after stage5 checks.
Hardware, scheduler dispatch and physical timing still require board acceptance.
"""
import struct
import unittest
from test_stage5_emulation import Firmware, TaskComplete, SCRATCH, EXECUTE

TX_OK, MAX_TX, PENDING, TIMEOUT, ERROR = 0x20, 0x10, 0xFD, 0xFE, 0xFF


def byte(fw, symbol, value=None):
    address = fw.symbols[symbol]
    if value is not None:
        fw.uc.mem_write(address, bytes([value]))
    return fw.uc.mem_read(address, 1)[0]


def initialize_objects(fw):
    """Use actual FreeRTOS allocators/creation APIs, including the startup stack."""
    def fail(file, line, *_):
        raise AssertionError(f"firmware assert at 0x{file:x}:{line}")
    fw.stub("AppAssertFailed", fail)
    fw.word("uxCriticalNesting", 0)
    fw.uc.mem_write(SCRATCH, b"startup\0")
    self_handle = SCRATCH + 128
    result = fw.call("xTaskCreate", fw.symbols["AppTaskCreate"], SCRATCH, 512, 0, 1, self_handle)
    assert result == 1
    startup = struct.unpack("<I", fw.uc.mem_read(self_handle, 4))[0]
    deletions = []
    fw.stub("vTaskDelete", lambda handle, *_: deletions.append(handle))
    fw.call("AppTaskCreate", 0)
    assert deletions == [0]
    fw.hooks.pop(fw.symbols["vTaskDelete"] & ~1)
    # Model startup having returned its memory, with Monitor as the current TCB.
    fw.word("pxCurrentTCB", fw.word("g_monitor_task"))
    fw.call("vTaskDelete", startup)
    return fw.call("xPortGetFreeHeapSize")


class CompletionTests(unittest.TestCase):
    def setUp(self):
        self.fw = Firmware()

    def radio(self, mode=1, results=(TX_OK,), signals=(1,), prepare=0, abort=0):
        fw, trace, ticks = self.fw, [], [0]
        fw.word("g_radio_wait_mode", mode)
        byte(fw, "g_radio_hardware_ready", 1)
        finish_values, signal_values = list(results), list(signals)
        fw.stub("xTaskGetTickCount", lambda *_: ticks[0])
        fw.stub("NRF24L01_PrepareTx", lambda *_: trace.append("prepare") or prepare)
        fw.stub("EXTI_ClearITPendingBit", lambda *_: trace.append("clear_exti"))
        fw.stub("NVIC_ClearPendingIRQ", lambda *_: trace.append("clear_nvic"))
        fw.stub("NRF24L01_StartTx", lambda *_: trace.append("start"))
        fw.stub("NRF24L01_TX_Mode", lambda *_: trace.append("reconfigure"))
        fw.stub("vTaskDelay", lambda ms, *_: trace.append(("powerup", ms)))
        fw.stub("NRF24L01_FinishTx", lambda *_: trace.append("finish") or finish_values.pop(0))
        fw.stub("NRF24L01_AbortTx", lambda *_: trace.append("abort") or abort)
        fw.stub("NrfInvalidateRx", lambda *_: trace.append("invalidate"))
        def wait(kind, duration):
            if duration == 0:
                trace.append("drain_" + kind)
                return 0
            trace.append((kind, duration))
            result = signal_values.pop(0)
            ticks[0] += 3 if result else duration
            return result
        fw.stub("ulTaskNotifyTake", lambda clear, duration, *_: wait("notify", duration))
        fw.stub("xQueueGenericReceive", lambda queue, data, duration, *_: wait("binary", duration))
        return trace

    def test_irq_before_wait_and_mode_change_only_next_transaction(self):
        fw = self.fw
        trace = self.radio()
        def start(*_):
            trace.append("start")
            fw.word("g_radio_wait_mode", 0)  # ISR must retain this transaction's selected mode.
        fw.stub("NRF24L01_StartTx", start)
        self.assertEqual(fw.call("AppRadioTransfer", SCRATCH), TX_OK)
        self.assertEqual(byte(fw, "active_wait_mode"), 1)
        self.assertLess(trace.index("drain_notify"), trace.index("start"))
        self.assertLess(trace.index("drain_binary"), trace.index("start"))
        self.assertIn(("notify", 15), trace)
        self.assertNotIn(("binary", 15), trace)

    def test_binary_wait_late_irq_and_hardware_max_retry(self):
        trace = self.radio(mode=0, results=(MAX_TX,))
        self.assertEqual(self.fw.call("AppRadioTransfer", SCRATCH), MAX_TX)
        self.assertIn(("binary", 15), trace)
        self.assertEqual(byte(self.fw, "g_radio_hardware_ready"), 1)
        self.assertNotIn("invalidate", trace)  # Last valid ACK expires independently.

    def test_missing_irq_timeout_then_fresh_transaction(self):
        fw = self.fw
        trace = self.radio(results=(PENDING,), signals=(0,))
        self.assertEqual(fw.call("AppRadioTransfer", SCRATCH), TIMEOUT)
        self.assertIn("abort", trace)
        self.assertEqual(fw.word("g_radio_irq_timeouts"), 1)
        trace = self.radio(results=(TX_OK,), signals=(1,))
        self.assertEqual(fw.call("AppRadioTransfer", SCRATCH), TX_OK)
        self.assertLess(trace.index("drain_notify"), trace.index("start"))

    def test_spurious_wakeup_uses_remaining_deadline(self):
        trace = self.radio(results=(PENDING, TX_OK), signals=(1, 1))
        self.assertEqual(self.fw.call("AppRadioTransfer", SCRATCH), TX_OK)
        self.assertIn(("notify", 12), trace)
        self.assertEqual(self.fw.word("g_radio_spurious_irqs"), 1)

    def test_prepare_failure_and_recovery_configuration(self):
        fw = self.fw
        trace = self.radio(prepare=ERROR, results=(), signals=())
        self.assertEqual(fw.call("AppRadioTransfer", SCRATCH), ERROR)
        self.assertNotIn("start", trace)
        self.assertEqual(byte(fw, "g_radio_hardware_ready"), 0)
        trace = self.radio()
        byte(fw, "g_radio_hardware_ready", 0)
        self.assertEqual(fw.call("AppRadioTransfer", SCRATCH), TX_OK)
        self.assertLess(trace.index("reconfigure"), trace.index("prepare"))
        self.assertIn(("powerup", 2), trace)

    def test_exti_handler_dispatches_without_spi(self):
        fw = self.fw
        calls = []
        fw.word("g_radio_task", SCRATCH)
        fw.word("g_radio_done", SCRATCH + 4)
        fw.stub("EXTI_GetITStatus", lambda *_: 1)
        fw.stub("EXTI_ClearITPendingBit", lambda *_: calls.append("clear"))
        fw.stub("vTaskNotifyGiveFromISR", lambda task, higher, *_:
                calls.append(("notify", task)))
        fw.stub("xQueueGiveFromISR", lambda queue, higher, *_:
                calls.append(("binary", queue)) or 1)
        for mode, expected in ((1, ("notify", SCRATCH)), (0, ("binary", SCRATCH + 4))):
            calls.clear()
            byte(fw, "active_wait_mode", mode)
            fw.call("AppRadioIrqHandler")
            self.assertEqual(calls, ["clear", expected])
        self.assertEqual(fw.word("g_radio_irq_count"), 2)

    def test_driver_verifies_status_and_does_not_accept_rx_only(self):
        fw = self.fw
        writes, acks, invalidations = [], [], []
        status = [0x40]
        fw.stub("NRF24L01_Read_Reg", lambda *_: status[0])
        fw.stub("NRF24L01_Write_Reg", lambda reg, data, *_: writes.append((reg, data)) or 0)
        fw.stub("NRF24L01_Write_Buf", lambda reg, *_: writes.append((reg,)) or 0)
        fw.stub("GPIO_ReadInputDataBit", lambda *_: 1)
        fw.stub("NrfRxPacket", lambda *_: acks.append(1))
        fw.stub("NrfInvalidateRx", lambda *_: invalidations.append(1))
        self.assertEqual(fw.call("NRF24L01_FinishTx"), PENDING)
        self.assertEqual(acks, [])
        status[0] = TX_OK
        self.assertEqual(fw.call("NRF24L01_FinishTx"), TX_OK)
        self.assertEqual(acks, [1])
        fw.stub("GPIO_ReadInputDataBit", lambda *_: 0)  # IRQ stuck after clearing flags.
        self.assertEqual(fw.call("NRF24L01_FinishTx"), ERROR)
        self.assertEqual(invalidations, [1])

    def test_real_startup_allocations_memory_coalescing_and_demo_budget(self):
        fw = self.fw
        free = initialize_objects(fw)
        minimum = fw.call("xPortGetMinimumEverFreeHeapSize")
        self.assertGreater(free, 2048)
        self.assertGreater(minimum, 256)
        for _ in range(3):
            fw.word("g_memory_test_command", 1)
            fw.call("MemoryExperiment")
            self.assertEqual(fw.word("g_memory_test_result"), 1)
            self.assertEqual(fw.word("g_memory_test_before"), fw.word("g_memory_test_after"))
        fw.word("g_sync_test_command", 1)
        fw.call("AppExperimentsPoll")
        self.assertEqual(fw.word("g_sync_test_busy"), 1)
        remaining = fw.call("xPortGetFreeHeapSize")
        self.assertGreater(remaining, 256)
        print(f"heap: startup minimum={minimum}, reclaimed={free}, demo resident={remaining}")

    def test_real_log_pool_saturation_and_slot_return(self):
        fw = self.fw
        initialize_objects(fw)
        for index in range(4):
            self.assertEqual(fw.call("AppLogSubmit", 1, index, 2, 3), 1)
        self.assertEqual(fw.call("AppLogSubmit", 1, 99, 2, 3), 0)
        self.assertEqual(fw.word("g_log_dropped"), 1)
        lines, receives = [], [0]
        fw.stub("WriteLogLine", lambda pointer, *_:
                lines.append(bytes(fw.uc.mem_read(pointer, 80)).split(b"\0")[0]) or 1)
        ready_queue = fw.word("log_ready_indices")
        def receive(queue, data, wait, *_):
            if queue == ready_queue and wait == 0xFFFFFFFF:
                receives[0] += 1
                if receives[0] == 2:
                    raise TaskComplete()
            return EXECUTE
        fw.stub("xQueueGenericReceive", receive)
        fw.word("pxCurrentTCB", fw.word("g_log_task"))
        fw.call("AppLogTask", 0, task=True)
        self.assertEqual(lines, [b"rtos code=1 a=0 b=2 c=3\r\n"])
        self.assertEqual(fw.call("AppLogSubmit", 1, 100, 2, 3), 1)
        self.assertEqual(fw.call("AppLogSubmit", 1, 101, 2, 3), 0)

    def test_timer_commands_clamp_period_and_count_queue_failure(self):
        fw, calls = self.fw, []
        fw.stub("xTaskGetTickCount", lambda *_: 100)
        fw.stub("xTimerGenericCommand", lambda timer, command, value, *_:
                calls.append((command, value)) or 1)
        for command, expected in ((1, 3), (2, 1), (3, 2)):
            fw.word("g_timer_test_command", command)
            fw.call("AppServicesPoll")
            self.assertEqual(calls[-1][0], expected)
            self.assertEqual(fw.word("g_timer_test_command"), 0)
        for period, expected in ((1, 100), (100000, 60000)):
            fw.word("g_timer_test_period_ms", period)
            fw.word("g_timer_test_command", 4)
            fw.call("AppServicesPoll")
            self.assertEqual(calls[-1], (4, expected))
        fw.stub("xTimerGenericCommand", lambda *_: 0)
        fw.word("g_timer_test_command", 1)
        fw.call("AppServicesPoll")
        self.assertEqual(fw.word("g_timer_command_failures"), 1)

    def test_timer_callbacks_only_send_nonblocking_work(self):
        fw, notices = self.fw, []
        fw.word("g_monitor_task", SCRATCH)
        fw.stub("xTaskGenericNotify", lambda task, value, action, *_:
                notices.append(("monitor", task, action)) or 1)
        def send(queue, pointer, wait, position):
            notices.append(("hint", bytes(fw.uc.mem_read(pointer, 1)), wait, position))
            return 1
        fw.stub("xQueueGenericSend", send)
        fw.call("MaintenanceCallback", 0)
        fw.call("PairHintCallback", 0)
        self.assertEqual(notices, [("monitor", SCRATCH, 2), ("hint", b"\x01", 0, 2)])
        self.assertEqual(fw.word("g_maintenance_callbacks"), 1)
        self.assertEqual(fw.word("g_pair_hint_callbacks"), 1)

    def test_snapshot_events_preserve_paired_when_ack_is_lost(self):
        fw, clear, sets, snapshots = self.fw, [], [], []
        byte(fw, "g_radio_hardware_ready", 1)
        fw.word("pair", 2)
        byte(fw, "g_radio_last_result", TX_OK)
        online = [1]
        fw.stub("xTaskGetTickCount", lambda *_: 100)
        fw.stub("xQueueGenericReceive", lambda *_: 0)
        def ack(unlocked, battery, *_):
            fw.uc.mem_write(unlocked, bytes([online[0]]))
            fw.uc.mem_write(battery, bytes([online[0]]))
            return online[0]
        fw.stub("NrfGetAckState", ack)
        fw.stub("xEventGroupClearBits", lambda group, bits, *_: clear.append(bits))
        fw.stub("xEventGroupSetBits", lambda group, bits, *_: sets.append(bits))
        fw.stub("xQueueGenericSend", lambda queue, data, *_:
                snapshots.append(bytes(fw.uc.mem_read(data, 16))) or 1)
        fw.call("PublishUiSnapshot", 0)
        self.assertEqual((clear[-1], sets[-1]), (8, 7))
        self.assertEqual(snapshots[-1][:8], bytes([2, 1, 1, 1, 0, 1, 0, 1]))
        online[0] = 0
        fw.call("PublishUiSnapshot", 1)
        self.assertEqual((clear[-1], sets[-1]), (4, 11))
        self.assertEqual(snapshots[-1][1], 0)
        self.assertEqual(snapshots[-1][0], 2)

    def test_metrics_identity_capacity_and_counter_wrap(self):
        fw = self.fw
        idle, worker = SCRATCH + 0x300, SCRATCH + 0x400
        names = [SCRATCH + 0x800, SCRATCH + 0x820]
        fw.uc.mem_write(names[0], b"IDLE\0")
        fw.uc.mem_write(names[1], b"worker\0")
        window = {"total": 10000, "idle": 6000, "worker": 3000, "number": 7, "count": 2}
        fw.stub("vTaskSuspendAll", lambda *_: None)
        fw.stub("xTaskResumeAll", lambda *_: 1)
        fw.stub("xTaskGetIdleTaskHandle", lambda *_: idle)
        fw.stub("xPortGetFreeHeapSize", lambda *_: 2000)
        fw.stub("xPortGetMinimumEverFreeHeapSize", lambda *_: 700)
        def capture(destination, capacity, total_pointer, *_):
            if window["count"] == 0:
                return 0
            self.assertEqual(capacity, 16)
            fw.uc.mem_write(total_pointer, struct.pack("<I", window["total"]))
            records = []
            for handle, name, number, counter in (
                    (idle, names[0], 1, window["idle"]),
                    (worker, names[1], window["number"], window["worker"])):
                records.append(struct.pack("<8IH2x", handle, name, number, 2, 1, 1, counter, SCRATCH, 90))
            fw.uc.mem_write(destination, b"".join(records))
            return 2
        fw.stub("uxTaskGetSystemState", capture)
        fw.call("CollectMetrics")
        self.assertEqual(fw.word("g_monitor_cpu_valid"), 0)
        window.update(total=20000, idle=12000, worker=6000)
        fw.call("CollectMetrics")
        self.assertEqual(fw.word("g_monitor_cpu_valid"), 1)
        self.assertEqual(fw.word("g_monitor_cpu_permille"), 400)
        address = fw.symbols["g_task_metrics"]
        self.assertEqual(struct.unpack("<H", fw.uc.mem_read(address + 40 + 36, 2))[0], 300)
        # Same handle reused by a different task number must establish a new baseline.
        window.update(total=30000, idle=18000, worker=10, number=8)
        fw.call("CollectMetrics")
        self.assertEqual(struct.unpack("<H", fw.uc.mem_read(address + 40 + 36, 2))[0], 0)
        window.update(total=100, idle=300, worker=100)
        fw.call("CollectMetrics")
        self.assertEqual(fw.word("g_monitor_cpu_valid"), 0)
        window.update(total=10100, idle=6300, worker=3100)
        fw.call("CollectMetrics")
        self.assertEqual(fw.word("g_monitor_cpu_permille"), 400)
        window["count"] = 0
        fw.call("CollectMetrics")
        self.assertEqual(fw.word("g_monitor_task_count"), 0)
        self.assertEqual(fw.word("g_monitor_cpu_valid"), 0)
        self.assertEqual(fw.word("g_monitor_stats_overflow"), 1)
        self.assertEqual(fw.word("g_monitor_sequence") % 2, 0)

    def test_real_mutex_inheritance_and_binary_without_inheritance(self):
        for mode, expected_priority in ((1, 3), (2, 1)):
            fw = Firmware()
            initialize_objects(fw)
            fw.word("g_sync_test_command", mode)
            fw.call("AppExperimentsPoll")
            low, high, lock = fw.word("low_task"), fw.word("high_task"), fw.word("selected_lock")
            fw.word("pxCurrentTCB", low)
            self.assertEqual(fw.call("xQueueGenericReceive", lock, 0, 0, 0), 1)
            fw.word("pxCurrentTCB", high)
            def before_block(*_):
                raise TaskComplete()
            # Run the real receive path through inheritance; stop before dispatch is needed.
            fw.stub("vTaskPlaceOnEventList", before_block)
            fw.call("xQueueGenericReceive", lock, 0, 100, 0, task=True)
            self.assertEqual(fw.call("uxTaskPriorityGet", low), expected_priority)
            fw.hooks.pop(fw.symbols["vTaskPlaceOnEventList"] & ~1)
            fw.call("prvUnlockQueue", lock)
            fw.call("xTaskResumeAll")
            fw.word("pxCurrentTCB", low)
            self.assertEqual(fw.call("xQueueGenericSend", lock, 0, 0, 0), 1)
            self.assertEqual(fw.call("uxTaskPriorityGet", low), 1)

    def test_real_notifications_and_binary_preserve_early_arrival(self):
        fw = self.fw
        initialize_objects(fw)
        radio = fw.word("g_radio_task")
        fw.word("pxCurrentTCB", radio)
        for _ in range(2):
            self.assertEqual(fw.call("xTaskGenericNotify", radio, 0, 2, 0), 1)
        self.assertEqual(fw.call("ulTaskNotifyTake", 1, 0), 2)
        self.assertEqual(fw.call("ulTaskNotifyTake", 1, 0), 0)
        semaphore = fw.word("g_radio_done")
        self.assertEqual(fw.call("xQueueGenericSend", semaphore, 0, 0, 0), 1)
        self.assertEqual(fw.call("xQueueGenericSend", semaphore, 0, 0, 0), 0)
        self.assertEqual(fw.call("xQueueGenericReceive", semaphore, 0, 0, 0), 1)
        self.assertEqual(fw.call("xQueueGenericReceive", semaphore, 0, 0, 0), 0)

    def test_runtime_clock_apb_divider_and_isr_counter(self):
        fw = self.fw
        fw.stub("AppAssertFailed", lambda *_: self.fail("invalid timer clock"))
        # NVIC Group_4, matching BSP startup.
        fw.uc.mem_write(0xE000ED0C, struct.pack("<I", 0x300))
        pclk1 = [36000000]
        def clocks(pointer, *_):
            fw.uc.mem_write(pointer, struct.pack("<5I", 72000000, 72000000,
                                                pclk1[0], 72000000, 12000000))
        fw.stub("RCC_GetClocksFreq", clocks)
        fw.uc.mem_write(0x40021004, struct.pack("<I", 0x400))  # APB1 /2 => timer x2.
        fw.call("AppRunTimeTimerInit")
        self.assertEqual(struct.unpack("<I", fw.uc.mem_read(0x40000028, 4))[0], 71)
        self.assertEqual(struct.unpack("<I", fw.uc.mem_read(0x4000002C, 4))[0], 99)
        fw.uc.mem_write(0x40000010, struct.pack("<I", 1))
        fw.call("TIM2_IRQHandler")
        self.assertEqual(fw.call("AppRunTimeCounter"), 1)
        fw.call("TIM2_IRQHandler")
        self.assertEqual(fw.call("AppRunTimeCounter"), 1)
        fw.word("runtime_ticks", 0xFFFFFFFF)
        fw.uc.mem_write(0x40000010, struct.pack("<I", 1))
        fw.call("TIM2_IRQHandler")
        self.assertEqual(fw.call("AppRunTimeCounter"), 0)
        # PPRE1=0b001 also means DIV1; it must not trigger the x2 rule.
        pclk1[0] = 72000000
        fw.uc.mem_write(0x40021004, struct.pack("<I", 0x100))
        fw.call("AppRunTimeTimerInit")
        self.assertEqual(struct.unpack("<I", fw.uc.mem_read(0x40000028, 4))[0], 71)

    def test_radio_configuration_readback_rejects_missing_module(self):
        fw = self.fw
        pair = fw.symbols["pair"]
        address = bytes(fw.uc.mem_read(pair + 4, 5))
        channel = fw.uc.mem_read(pair + 9, 1)[0]
        registers = {0: 0x0E, 3: 3, 5: channel}
        corrupt = [False]
        fw.stub("NRF24L01_Write_Reg", lambda *_: 0)
        fw.stub("NRF24L01_Write_Buf", lambda *_: 0)
        fw.stub("NRF24L01_Read_Reg", lambda register, *_: registers[register])
        def read(register, destination, length, *_):
            value = bytes([address[0] ^ int(corrupt[0])]) + address[1:]
            fw.uc.mem_write(destination, value)
            return 0
        fw.stub("NRF24L01_Read_Buf", read)
        self.assertEqual(fw.call("NRF24L01_TX_Mode"), 0)
        registers[0] = 0  # MISO stuck low must not pass configuration verification.
        self.assertEqual(fw.call("NRF24L01_TX_Mode"), ERROR)
        registers[0] = 0x0E
        corrupt[0] = True
        self.assertEqual(fw.call("NRF24L01_TX_Mode"), ERROR)
        corrupt[0] = False
        fw.stub("NRF24L01_Write_Reg", lambda *_: ERROR)
        self.assertEqual(fw.call("NRF24L01_TX_Mode"), ERROR)

    def test_static_idle_and_timer_memory_lifetimes_and_depths(self):
        fw = self.fw
        stacks, controls = [], []
        for callback, expected in (("vApplicationGetIdleTaskMemory", 128),
                                   ("vApplicationGetTimerTaskMemory", 256)):
            fw.call(callback, SCRATCH, SCRATCH + 4, SCRATCH + 8)
            control, stack, depth = struct.unpack("<3I", fw.uc.mem_read(SCRATCH, 12))
            self.assertEqual(depth, expected)
            self.assertGreaterEqual(stack, 0x20000000)
            self.assertLessEqual(stack + depth * 4, 0x20005000)
            controls.append(control)
            stacks.append(stack)
        self.assertNotEqual(stacks[0], stacks[1])
        self.assertNotEqual(controls[0], controls[1])

    def test_heap_exhaustion_routes_to_failure_hook(self):
        fw = self.fw
        initialize_objects(fw)
        errors = []
        def fail(file, line, *_):
            errors.append(bytes(fw.uc.mem_read(file, 16)).split(b"\0")[0])
            raise TaskComplete()
        fw.stub("AppAssertFailed", fail)
        fw.call("pvPortMalloc", 12000, task=True)
        self.assertEqual(errors, [b"malloc"])

    def test_usage_arithmetic_64bit_and_zero_window(self):
        fw = self.fw
        for delta, total, expected in ((0, 0, 0), (3, 10, 300),
                                       (0xFFFFFFFF, 0xFFFFFFFF, 1000),
                                       (100, 10, 1000), (1, 10000, 0)):
            self.assertEqual(fw.call("UsagePermille", delta, total), expected)


if __name__ == "__main__":
    unittest.main(verbosity=2)
