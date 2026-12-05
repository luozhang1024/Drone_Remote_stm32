#include "app_rtos.h"
#include "app_tasks.h"
#include "adc.h"
#include "timing_trigger.h"
#include "sendpacket.h"
#include "pair_freq.h"
#include "nrf24l01.h"
#include "key.h"
#include "led.h"
#include "oled.h"
#include "systick.h"
#include "app_radio.h"
#include "app_services.h"

volatile uint32_t g_slow_count;
volatile uint32_t g_adc_sample_count;
volatile uint32_t g_adc_received_count;
volatile uint32_t g_adc_dropped_count;
volatile uint32_t g_adc_stale_count;
volatile uint32_t g_adc_timeout_count;
volatile uint32_t g_adc_max_age_ticks;
volatile uint32_t g_radio_max_frame_latency_ticks;
volatile uint32_t g_radio_test_delay_ms;
AdcFrame g_last_adc_frame;

static void PublishUiSnapshot(uint8_t sampling_fault)
{
    static uint8_t previous_step = 0xFFU, pair_hint_timeout;
    static TickType_t pairing_started;
    UiSnapshot snapshot = {0};
    EventBits_t bits = 0U;
    uint8_t hint;
    if (previous_step != (uint8_t)pair.step) {
        previous_step = (uint8_t)pair.step;
        pairing_started = xTaskGetTickCount();
        pair_hint_timeout = 0U;
    }
    AppPairHintUpdate(pair.step == STEP1);
    if (xQueueReceive(g_pair_hint_queue, &hint, 0) == pdPASS && pair.step == STEP1 &&
        (TickType_t)(xTaskGetTickCount() - pairing_started) >= pdMS_TO_TICKS(APP_PAIR_HINT_MS)) {
        pair_hint_timeout = 1U; /* 提示不擅自改变无线地址、配对状态或控制数据。 */
    }
    snapshot.pair_hint_timeout = pair_hint_timeout;
    snapshot.radio_ready = g_radio_hardware_ready;
    snapshot.pair_step = (uint8_t)pair.step;
    /* 本函数和无线收发在同一任务内执行，不会读到一半被另一任务改写。 */
    snapshot.online = NrfGetAckState(&snapshot.unlocked, &snapshot.low_battery);
    snapshot.sampling_fault = sampling_fault;
    snapshot.tx_success = (g_radio_last_result == TX_OK);
    snapshot.tx_ok = g_radio_tx_ok;
    snapshot.tx_fail = g_radio_tx_fail;
    if (snapshot.radio_ready) bits |= EVT_RADIO_READY;
    if (pair.step == DONE) bits |= EVT_PAIRED;
    if (snapshot.online) bits |= EVT_LINK_ONLINE;
    if (sampling_fault) bits |= EVT_ADC_FAULT;
    xEventGroupClearBits(g_system_events, EVT_SYSTEM_MASK & ~bits);
    xEventGroupSetBits(g_system_events, bits);
    xQueueOverwrite(g_ui_queue, &snapshot);
}

void AppRadioTask(void *argument)
{
    AdcFrame frame;
    KeyState keys;
    uint8_t packet[TX_PLOAD_WIDTH];
    uint8_t result, previous_result = 0U;
    uint32_t previous_sequence = 0U;
    TickType_t age;
    (void)argument;

    /* 到这里调度器已运行，队列也已创建，才允许 DMA 中断唤醒任务。
     * main 仅配置 TIM4，没有启动；因此 ADC 现在还不会被触发。 */
    AppRadioIrqInit();
    DMA_ClearITPendingBit(DMA1_IT_GL1);
    NVIC_ClearPendingIRQ(DMA1_Channel1_IRQn);
    NVIC_EnableIRQ(DMA1_Channel1_IRQn);
    timing_trigger_start();

    for (;;) {
        /* 没有采样时任务进入 Blocked，让其他任务运行，不空转等数据。 */
        if (xQueueReceive(g_adc_queue, &frame, pdMS_TO_TICKS(100)) != pdPASS) {
            ++g_adc_timeout_count;
            NrfInvalidateRx();
            PublishUiSnapshot(1U);
            /* 采样停了就不再发送旧油门，等待下一帧新采样。 */
            continue;
        }
        ++g_adc_received_count;
        /* 序号之间缺了几帧，就说明任务忙时队列覆盖了几帧。
         * 无符号减法也适用于 sequence 自然回绕。 */
        g_adc_dropped_count += (uint32_t)(frame.sequence - previous_sequence - 1U);
        previous_sequence = frame.sequence;
        g_last_adc_frame = frame; /* 供暂停调试时查看，不供别的任务读取。 */
        age = xTaskGetTickCount() - frame.tick;
        if (age > g_adc_max_age_ticks) g_adc_max_age_ticks = age;
        if (age >= pdMS_TO_TICKS(100)) {
            ++g_adc_stale_count;
            NrfInvalidateRx();
            PublishUiSnapshot(1U);
            continue;
        }

        /* KeyTask 独占 GPIO 扫描；没有新消息时保留上次稳定键值。 */
        if (xQueueReceive(g_key_queue, &keys, 0) == pdPASS) {
            key.l = keys.left;
            key.r = keys.right;
        }
        analyze_packet(frame.adc);  /* 原始 ADC 数值转换成协议中的油门/方向。 */
        WaitPairing();              /* 只有这个任务修改配对状态和无线寄存器。 */
        data_exchange(packet);     /* 每次按最新配对状态重新组包。 */
        result = AppRadioTransfer(packet); /* 无线等待时任务阻塞，ADC 队列仍保留最新帧。 */
        if (result != previous_result && result != TX_OK) {
            AppLogSubmit(LOG_RADIO_ERROR, result, g_radio_irq_timeouts, g_radio_spurious_irqs);
        }
        previous_result = result;
        age = xTaskGetTickCount() - frame.tick;
        if (age > g_radio_max_frame_latency_ticks) g_radio_max_frame_latency_ticks = age;
        g_radio_last_result = result;
        if (result == TX_OK) {
            ++g_radio_tx_ok;
        } else {
            ++g_radio_tx_fail;
            if (result == NRF24L01_TIMEOUT) ++g_radio_tx_timeout;
        }
        /* OLED 与 LED 由 UiTask 消费同一份快照后更新。 */
        PublishUiSnapshot(0U);
        if (g_radio_test_delay_ms != 0U) {
            vTaskDelay(pdMS_TO_TICKS(g_radio_test_delay_ms));
        }
    }
}

void AppSlowTask(void *argument)
{
    (void)argument;
    for (;;) {
        ++g_slow_count; /* 默认约每秒增加 10；可用有限负载实验观察 Idle 下降。 */
        if (g_cpu_test_load_ms) AppBoundedWork(g_cpu_test_load_ms);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

volatile uint32_t g_key_scan_count;
volatile uint32_t g_ui_draw_count;
volatile uint32_t g_ui_max_draw_cycles;
volatile uint32_t g_slow_test_command;
volatile eTaskState g_slow_test_state = eInvalid;
volatile UBaseType_t g_slow_test_priority;

typedef struct {
    uint8_t candidate;
    uint8_t count;
    uint8_t stable;
} KeyDebounce;

/* 每键独立计数：连续三次相同采样才接受，双键互不覆盖。 */
static uint8_t DebounceKey(KeyDebounce *state, uint8_t pressed)
{
    if (pressed != state->candidate) {
        state->candidate = pressed;
        state->count = 1U;
    } else if (state->count < 3U) {
        ++state->count;
    }
    if (state->count >= 3U) state->stable = state->candidate;
    return state->stable;
}

static void PollSlowTaskExperiment(void)
{
    uint32_t command = g_slow_test_command;
    if (command == SLOW_TEST_NONE) return;
    g_slow_test_command = SLOW_TEST_NONE;
    /* NULL 在多个内核 API 中表示当前任务，删除后必须先判断。 */
    if (g_slow_task == NULL) return;
    switch (command) {
    case SLOW_TEST_SUSPEND: vTaskSuspend(g_slow_task); break;
    case SLOW_TEST_RESUME: vTaskResume(g_slow_task); break;
    case SLOW_TEST_PRIORITY_HIGH: vTaskPrioritySet(g_slow_task, 3); break;
    case SLOW_TEST_PRIORITY_NORMAL: vTaskPrioritySet(g_slow_task, 1); break;
    case SLOW_TEST_DELETE:
        vTaskDelete(g_slow_task);
        g_slow_task = NULL;
        g_slow_test_state = eDeleted;
        g_slow_test_priority = 0U;
        return;
    default: break; /* QUERY 只读取下面的状态。 */
    }
    g_slow_test_state = eTaskGetState(g_slow_task);
    g_slow_test_priority = uxTaskPriorityGet(g_slow_task);
}

void AppKeyTask(void *argument)
{
    KeyDebounce left = {0}, right = {0};
    KeyState current, previous = {0};
    uint8_t first = 1U;
    TickType_t last_wake = xTaskGetTickCount();
    (void)argument;
    for (;;) {
        current.left = DebounceKey(&left, key_left == 0U) ? 0xE1U : 0U;
        current.right = DebounceKey(&right, key_right == 0U) ? 0xC8U : 0U;
        ++g_key_scan_count;
        if (first || current.left != previous.left || current.right != previous.right) {
            xQueueOverwrite(g_key_queue, &current);
            previous = current;
            first = 0U;
        }
        PollSlowTaskExperiment();
        AppServicesPoll();
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(10));
    }
}

/* 累计收发计数和 LED 状态变化不应触发整屏重画；逐字段比较避开结构体填充。 */
static BaseType_t UiDisplayChanged(const UiSnapshot *a, const UiSnapshot *b)
{
    return a->pair_step != b->pair_step || a->online != b->online ||
           a->unlocked != b->unlocked || a->low_battery != b->low_battery ||
           a->sampling_fault != b->sampling_fault ||
           a->pair_hint_timeout != b->pair_hint_timeout || a->radio_ready != b->radio_ready;
}

void AppUiTask(void *argument)
{
    UiSnapshot current = {0}, displayed = {0};
    uint8_t first = 1U;
    TickType_t last_snapshot = xTaskGetTickCount();
    TickType_t now;
    uint32_t started, elapsed;
    (void)argument;
    current.sampling_fault = 1U;
    for (;;) {
        now = xTaskGetTickCount();
        if (xQueueReceive(g_ui_queue, &current, 0) == pdPASS) {
            last_snapshot = now;
        } else if ((TickType_t)(now - last_snapshot) >= pdMS_TO_TICKS(200)) {
            /* 无线任务若停止发布，也不能让屏幕一直显示旧的正常状态。 */
            current.sampling_fault = 1U;
            current.online = 0U;
        }
        if (first || UiDisplayChanged(&current, &displayed)) {
            started = GetCycleCount();
            OLED_Clear();
            OledDisplayPairStatus(&current);
            elapsed = GetCycleCount() - started;
            if (elapsed > g_ui_max_draw_cycles) g_ui_max_draw_cycles = elapsed;
            ++g_ui_draw_count;
            displayed = current;
            first = 0U;
        }
        if (current.sampling_fault || !current.radio_ready) {
            LedColorSet(YELLOW);
        } else if (current.online && current.tx_success) {
            LedColorSet(GREEN);
        } else {
            /* 以 tick 控制约 500 ms 的亮/灭，不再依赖无线调用次数。 */
            LedColorSet(((now / pdMS_TO_TICKS(500)) & 1U) ? YELLOW : 0U);
        }
        /* 从本次绘制结束后等待，慢刷新也不会追赶节拍、连续重画。 */
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
