"""Run compiled ARM code with hardware/kernel calls stubbed (no board timing claims).

Rebuild Project/remote.uvprojx first, then:
  python -m pip install --target Project/Objects/stage5-testdeps unicorn==1.0.3 pyelftools==0.33
  python tests/test_stage5_emulation.py
Build output and dependencies stay in the ignored Objects directory.
"""
import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "Project/Objects/stage5-testdeps"))
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3, UC_ARM_REG_SP, UC_ARM_REG_LR,
                               UC_ARM_REG_PC)

REGS = (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)
SCRATCH = 0x20010000
STOP = 0x0801FFF0
EXECUTE = object()


class TaskComplete(Exception):
    pass


class Firmware:
    def __init__(self):
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        self.uc.mem_map(0x08000000, 0x20000)
        self.uc.mem_map(0x20000000, 0x20000)
        self.uc.mem_map(0x40000000, 0x30000)
        self.uc.mem_map(0xE000E000, 0x2000)
        with (ROOT / "Project/Objects/remote.axf").open("rb") as stream:
            elf = ELFFile(stream)
            self.symbols = {s.name: s["st_value"]
                            for s in elf.get_section_by_name(".symtab").iter_symbols()}
            for section in elf.iter_sections():
                if section["sh_flags"] & 2 and section["sh_type"] != "SHT_NOBITS":
                    self.uc.mem_write(section["sh_addr"], section.data())
        self.hooks = {}
        self.uc.hook_add(UC_HOOK_CODE, self._step)
        self.returned = False

    def _step(self, uc, address, size, data):
        if address == STOP:
            self.returned = True
            uc.emu_stop()
        elif address in self.hooks:
            result = self.hooks[address](*[uc.reg_read(r) for r in REGS])
            if result is EXECUTE:
                return
            uc.reg_write(UC_ARM_REG_R0, 0 if result is None else result)
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def stub(self, name, callback):
        self.hooks[self.symbols[name] & ~1] = callback

    def call(self, name, *args, task=False):
        self.returned = False
        self.uc.reg_write(UC_ARM_REG_SP, 0x2001F000)
        self.uc.reg_write(UC_ARM_REG_LR, STOP | 1)
        if len(args) > 4:
            self.uc.mem_write(0x2001F000, struct.pack("<" + "I" * (len(args) - 4), *args[4:]))
        for reg, value in zip(REGS, args):
            self.uc.reg_write(reg, value)
        try:
            self.uc.emu_start(self.symbols[name] | 1, STOP + 2, count=1000000)
        except TaskComplete:
            # Unicorn 1.x retains callback exceptions across emu_start calls.
            self.uc._hook_exception = None
            if not task:
                raise
            self.returned = True
        if not self.returned:
            raise AssertionError(f"{name} did not return within instruction budget")
        return self.uc.reg_read(UC_ARM_REG_R0)

    def word(self, name, value=None):
        address = self.symbols[name]
        if value is not None:
            self.uc.mem_write(address, struct.pack("<I", value))
        return struct.unpack("<I", self.uc.mem_read(address, 4))[0]


class Stage5Tests(unittest.TestCase):
    def setUp(self):
        self.fw = Firmware()

    def test_key_task_bounce_dual_press_release_and_hold(self):
        fw = self.fw
        # 1 = released GPIO; test short bounce, simultaneous hold and independent releases.
        inputs = [(1, 1), (0, 1), (1, 1), (0, 0), (0, 0), (0, 0)]
        inputs += [(0, 0)] * 300  # Long hold must not repeat messages or wrap counters.
        inputs += [(0, 1), (0, 1), (0, 1), (1, 1), (1, 1), (1, 1)]
        inputs += [(1, 1)] * 300
        reads, messages, delays = [], [], []
        fw.stub("xTaskGetTickCount", lambda *_: 0)
        def gpio(*_):
            position = len(reads)
            reads.append(position)
            return inputs[position // 2][position % 2]
        fw.stub("GPIO_ReadInputDataBit", gpio)
        fw.stub("xQueueGenericSend", lambda queue, data, *rest:
                messages.append(bytes(fw.uc.mem_read(data, 2))) or 1)
        def delay(previous, period, *_):
            delays.append(period)
            if len(delays) == len(inputs):
                raise TaskComplete()
        fw.stub("vTaskDelayUntil", delay)
        fw.call("AppKeyTask", 0, task=True)
        self.assertEqual(delays, [10] * len(inputs))
        self.assertEqual(messages, [b"\0\0", b"\xe1\xc8", b"\xe1\0", b"\0\0"])
        self.assertEqual(fw.word("g_key_scan_count"), len(inputs))

    def test_ui_ignores_counters_and_detects_each_display_field(self):
        fw = self.fw
        fw.uc.mem_write(SCRATCH, bytes(32))
        for offset in range(16):
            changed = bytearray(16)
            changed[offset] = 1
            fw.uc.mem_write(SCRATCH + 16, bytes(changed))
            result = fw.call("UiDisplayChanged", SCRATCH, SCRATCH + 16)
            self.assertEqual(bool(result), offset in (0, 1, 2, 3, 4, 6, 7), f"byte {offset}")

    def test_ui_redraw_timeout_and_recovery(self):
        fw = self.fw
        # Counter-only changes do not redraw; low battery, timeout, recovery do.
        states = [bytes([2, 1, 0, 0, 0, 1, 0, 1]) + struct.pack("<II", n, 0)
                  for n in (1, 2)]
        states += [bytes([2, 1, 0, 1, 0, 1, 0, 1]) + bytes(8), None, None, states[0]]
        iteration, draws, leds, periods, cycles = [0], [], [], [], [0]
        fw.stub("xTaskGetTickCount", lambda *_: iteration[0] * 100)
        def receive(queue, destination, *_):
            value = states[iteration[0]]
            if value is None:
                return 0
            fw.uc.mem_write(destination, value)
            return 1
        fw.stub("xQueueGenericReceive", receive)
        fw.stub("OLED_Clear", lambda *_: None)
        fw.stub("OledDisplayPairStatus", lambda source, *_:
                draws.append(bytes(fw.uc.mem_read(source, 16))))
        fw.stub("LedColorSet", lambda color, *_: leds.append(color))
        def cycle(*_):
            cycles[0] += 50
            return cycles[0]
        fw.stub("GetCycleCount", cycle)
        def delay(period, *_):
            periods.append(period)
            iteration[0] += 1
            if iteration[0] == len(states):
                raise TaskComplete()
        fw.stub("vTaskDelay", delay)
        fw.call("AppUiTask", 0, task=True)
        self.assertEqual(len(periods), len(states))
        self.assertEqual(periods, [100] * len(states))
        self.assertEqual(len(draws), 4)
        self.assertEqual([d[4] for d in draws], [0, 0, 1, 0])
        self.assertEqual([d[3] for d in draws], [0, 1, 1, 0])
        self.assertEqual(leds, [2, 2, 2, 2, 4, 2])
        self.assertEqual(fw.word("g_ui_draw_count"), 4)
        self.assertEqual(fw.word("g_ui_max_draw_cycles"), 50)

    def test_management_commands_and_no_calls_after_delete(self):
        fw = self.fw
        calls = []
        for name in ("vTaskSuspend", "vTaskResume", "vTaskPrioritySet", "vTaskDelete",
                     "eTaskGetState", "uxTaskPriorityGet"):
            def callback(handle, priority, *rest, name=name):
                calls.append((name, handle, priority))
                return 2 if name == "eTaskGetState" else 1
            fw.stub(name, callback)
        fw.word("g_slow_task", SCRATCH)
        expected = ["vTaskSuspend", "vTaskResume", "vTaskPrioritySet",
                    "vTaskPrioritySet", "eTaskGetState", "vTaskDelete"]
        for command, first in enumerate(expected, 1):
            calls.clear()
            fw.word("g_slow_test_command", command)
            fw.call("PollSlowTaskExperiment")
            self.assertEqual(calls[0][:2], (first, SCRATCH))
            self.assertEqual(fw.word("g_slow_test_command"), 0)
            if command in (3, 4):
                self.assertEqual(calls[0][2], 3 if command == 3 else 1)
        self.assertEqual(fw.word("g_slow_task"), 0)
        self.assertEqual(fw.word("g_slow_test_state"), 4)  # eDeleted
        for command in range(1, 7):
            calls.clear()
            fw.word("g_slow_test_command", command)
            fw.call("PollSlowTaskExperiment")
            self.assertEqual(calls, [])
            self.assertEqual(fw.word("g_slow_test_command"), 0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
