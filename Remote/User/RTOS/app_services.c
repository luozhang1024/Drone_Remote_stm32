#include "app_services.h"
#include "app_experiments.h"
#include "systick.h"
#include "usart1.h"
#include <stdio.h>
#include <string.h>

SemaphoreHandle_t g_radio_done;
SemaphoreHandle_t g_uart_mutex;
EventGroupHandle_t g_system_events;
QueueHandle_t g_pair_hint_queue;
TaskHandle_t g_monitor_task;
TaskHandle_t g_log_task;
TimerHandle_t g_maintenance_timer;
TimerHandle_t g_pair_hint_timer;
volatile uint32_t g_timer_test_command;
volatile uint32_t g_timer_test_period_ms = 1000U;
volatile uint32_t g_timer_command_failures;
volatile uint32_t g_maintenance_callbacks;
volatile uint32_t g_pair_hint_callbacks;
volatile uint32_t g_log_dropped;
volatile uint32_t g_log_uart_errors;
volatile uint32_t g_log_test_delay_ms;
volatile uint32_t g_log_test_burst_count;
volatile uint32_t g_memory_test_command;
volatile uint32_t g_memory_test_before;
volatile uint32_t g_memory_test_after;
volatile uint32_t g_memory_test_result;
volatile uint32_t g_cpu_test_load_ms;
volatile uint32_t g_monitor_sequence;
volatile uint32_t g_monitor_task_count;
volatile uint32_t g_monitor_free_heap;
volatile uint32_t g_monitor_min_heap;
volatile uint32_t g_monitor_cpu_permille;
volatile uint32_t g_monitor_cpu_valid;
volatile uint32_t g_monitor_stats_overflow;
volatile uint32_t g_monitor_ready_timeouts;
volatile uint32_t g_monitor_events;
AppTaskMetric g_task_metrics[APP_STATS_CAPACITY];

typedef struct { AppLogCode code; uint32_t a, b, c; } LogBlock;
static LogBlock log_pool[4];
static SemaphoreHandle_t log_slots;
static QueueHandle_t log_free_indices, log_ready_indices;
static TaskStatus_t raw_status[APP_STATS_CAPACITY];
typedef struct { TaskHandle_t handle; UBaseType_t number; uint32_t counter; } RunBaseline;
static RunBaseline previous[APP_STATS_CAPACITY];
static UBaseType_t previous_count;
static uint32_t previous_total;
static uint8_t have_baseline;

/* 这些计数有多个任务更新；volatile 不能替代读-改-写保护。 */
static void CountLogDrop(void)
{
    taskENTER_CRITICAL();
    ++g_log_dropped;
    taskEXIT_CRITICAL();
}

static void CountTimerFailure(void)
{
    taskENTER_CRITICAL();
    ++g_timer_command_failures;
    taskEXIT_CRITICAL();
}

static void MaintenanceCallback(TimerHandle_t timer)
{
    (void)timer;
    ++g_maintenance_callbacks;
    xTaskNotifyGive(g_monitor_task); /* Monitor 独占自己的通知槽；不阻塞、不打印。 */
}

static void PairHintCallback(TimerHandle_t timer)
{
    uint8_t hint = 1U;
    (void)timer;
    ++g_pair_hint_callbacks;
    xQueueOverwrite(g_pair_hint_queue, &hint); /* 长度 1，回调等待时间为 0。 */
}

void AppServicesInit(void)
{
    uint8_t index;
    BaseType_t result;
    g_radio_done = xSemaphoreCreateBinary();
    g_uart_mutex = xSemaphoreCreateMutex();
    g_system_events = xEventGroupCreate();
    g_pair_hint_queue = xQueueCreate(1, sizeof(uint8_t));
    log_slots = xSemaphoreCreateCounting(4, 4);
    log_free_indices = xQueueCreate(4, sizeof(uint8_t));
    log_ready_indices = xQueueCreate(4, sizeof(uint8_t));
    configASSERT(g_radio_done && g_uart_mutex && g_system_events && g_pair_hint_queue);
    configASSERT(log_slots && log_free_indices && log_ready_indices);
    for (index = 0U; index < 4U; ++index) {
        result = xQueueSend(log_free_indices, &index, 0);
        configASSERT(result == pdPASS);
    }
    g_maintenance_timer = xTimerCreate("maintenance", pdMS_TO_TICKS(1000), pdTRUE, NULL, MaintenanceCallback);
    g_pair_hint_timer = xTimerCreate("pair_hint", pdMS_TO_TICKS(APP_PAIR_HINT_MS), pdFALSE, NULL, PairHintCallback);
    configASSERT(g_maintenance_timer && g_pair_hint_timer);
    result = xTimerStart(g_maintenance_timer, 0);
    configASSERT(result == pdPASS); /* 入队成功，不代表已经执行回调。 */
    AppExperimentsInit();
}

void AppPairHintUpdate(uint8_t pairing)
{
    static uint8_t was_pairing;
    BaseType_t result;
    if (pairing == was_pairing) return;
    result = pairing ? xTimerReset(g_pair_hint_timer, 0) : xTimerStop(g_pair_hint_timer, 0);
    if (result == pdPASS) was_pairing = pairing;
    else CountTimerFailure(); /* 下一轮重试，不在控制任务等待定时器队列。 */
}

void AppServicesPoll(void)
{
    uint32_t command = g_timer_test_command;
    uint32_t period;
    BaseType_t result = pdPASS;
    if (command) {
        g_timer_test_command = 0U;
        switch (command) {
        case 1: result = xTimerStop(g_maintenance_timer, 0); break;
        case 2: result = xTimerStart(g_maintenance_timer, 0); break;
        case 3: result = xTimerReset(g_maintenance_timer, 0); break;
        case 4:
            period = g_timer_test_period_ms;
            if (period < 100U) period = 100U;
            if (period > 60000U) period = 60000U;
            result = xTimerChangePeriod(g_maintenance_timer, pdMS_TO_TICKS(period), 0);
            break;
        default: break;
        }
        if (result != pdPASS) CountTimerFailure();
    }
    /* 即使停止周期维护，也能通过按键任务唤醒监控，处理调试请求。 */
    if (g_sync_test_command || g_memory_test_command || g_log_test_burst_count) {
        xTaskNotifyGive(g_monitor_task);
    }
}

BaseType_t AppLogSubmit(AppLogCode code, uint32_t a, uint32_t b, uint32_t c)
{
    uint8_t index;
    if (xSemaphoreTake(log_slots, 0) != pdTRUE) {
        CountLogDrop();
        return pdFAIL;
    }
    if (xQueueReceive(log_free_indices, &index, 0) != pdPASS) {
        xSemaphoreGive(log_slots);
        CountLogDrop();
        return pdFAIL;
    }
    log_pool[index].code = code;
    log_pool[index].a = a;
    log_pool[index].b = b;
    log_pool[index].c = c;
    if (xQueueSend(log_ready_indices, &index, 0) != pdPASS) {
        BaseType_t restored = xQueueSend(log_free_indices, &index, 0);
        configASSERT(restored == pdPASS);
        xSemaphoreGive(log_slots);
        CountLogDrop();
        return pdFAIL;
    }
    return pdPASS; /* 槽位和块索引同时转交 LogTask，生产者不能继续改写块。 */
}

static BaseType_t WriteLogLine(const char *text)
{
    uint32_t polls;
    uint32_t started;
    while (*text) {
        polls = 0U;
        started = GetTick();
        while (USART_GetFlagStatus(DEBUG_USARTx, USART_FLAG_TXE) == RESET) {
            if ((uint32_t)(GetTick() - started) >= 2U || ++polls >= 100000U) return pdFAIL;
        }
        USART_SendData(DEBUG_USARTx, (uint8_t)*text++);
    }
    return pdPASS;
}

void AppLogTask(void *argument)
{
    uint8_t index;
    uint32_t delay;
    char line[96];
    BaseType_t result;
    LogBlock message;
    (void)argument;
    for (;;) {
        if (xQueueReceive(log_ready_indices, &index, portMAX_DELAY) != pdPASS) continue;
        message = log_pool[index];
        /* 运行期间只有 LogTask 格式化/发送日志，不并发使用 C 库状态。 */
        snprintf(line, sizeof(line), "rtos code=%lu a=%lu b=%lu c=%lu\r\n",
                 (unsigned long)message.code, (unsigned long)message.a,
                 (unsigned long)message.b, (unsigned long)message.c);
        if (xSemaphoreTake(g_uart_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            if (WriteLogLine(line) != pdPASS) ++g_log_uart_errors;
            xSemaphoreGive(g_uart_mutex); /* 锁覆盖整条记录，不能由别的任务代释放。 */
        } else CountLogDrop();
        delay = g_log_test_delay_ms;
        if (delay > 500U) delay = 500U;
        if (delay) vTaskDelay(pdMS_TO_TICKS(delay)); /* 仅实验占住池名额，不持有 UART 锁。 */
        result = xQueueSend(log_free_indices, &index, 0);
        configASSERT(result == pdPASS);
        result = xSemaphoreGive(log_slots);
        configASSERT(result == pdPASS);
    }
}

void AppBoundedWork(uint32_t milliseconds)
{
    uint32_t start = GetTick(), iteration;
    volatile uint32_t value = 1U;
    if (milliseconds > 20U) milliseconds = 20U;
    for (iteration = 0U; iteration < 200000U; ++iteration) {
        if ((uint32_t)(GetTick() - start) >= milliseconds) break;
        value = value * 1664525U + 1013904223U;
    }
    (void)value; /* tick 异常时还有有限循环上限，绝不永久忙等。 */
}

static uint16_t UsagePermille(uint32_t delta, uint32_t total)
{
    uint64_t value;
    if (total == 0U) return 0U;
    value = (uint64_t)delta * 1000U / total;
    return (uint16_t)(value > 1000U ? 1000U : value);
}

static void CollectMetrics(void)
{
    UBaseType_t count, i, j;
    uint32_t total, delta_total;
    uint16_t idle_usage = 0U;
    uint8_t idle_found = 0U, valid;
    TaskHandle_t idle;
    ++g_monitor_sequence;
    /* 嵌套暂停调度：内核采样返回后继续复制名字，避免 SlowTask 被删除时悬空。
     * 不关中断，不做串口/显示/计算负载，只以低频采集固定容量数据。 */
    vTaskSuspendAll();
    count = uxTaskGetSystemState(raw_status, APP_STATS_CAPACITY, &total);
    if (count == 0U) {
        ++g_monitor_stats_overflow;
        g_monitor_task_count = 0U;
        g_monitor_cpu_valid = 0U;
        have_baseline = 0U;
    } else {
        idle = xTaskGetIdleTaskHandle();
        valid = have_baseline && total > previous_total; /* 总时钟回绕后重建基线。 */
        delta_total = total - previous_total;
        for (i = 0U; i < count; ++i) {
            AppTaskMetric *metric = &g_task_metrics[i];
            TaskStatus_t *status = &raw_status[i];
            for (j = 0U; j < configMAX_TASK_NAME_LEN - 1U; ++j) {
                metric->name[j] = status->pcTaskName[j];
                if (!metric->name[j]) break;
            }
            metric->name[configMAX_TASK_NAME_LEN - 1U] = '\0';
            metric->handle = status->xHandle;
            metric->number = status->xTaskNumber;
            metric->run_count = status->ulRunTimeCounter;
            metric->stack_words = status->usStackHighWaterMark;
            metric->priority = status->uxCurrentPriority;
            metric->permille = 0U;
            if (valid) {
                for (j = 0U; j < previous_count; ++j) {
                    if (previous[j].handle == status->xHandle && previous[j].number == status->xTaskNumber) {
                        metric->permille = UsagePermille(status->ulRunTimeCounter - previous[j].counter, delta_total);
                        break;
                    }
                }
            }
            if (status->xHandle == idle) {
                idle_usage = metric->permille;
                idle_found = 1U;
            }
        }
        for (i = 0U; i < count; ++i) {
            previous[i].handle = raw_status[i].xHandle;
            previous[i].number = raw_status[i].xTaskNumber;
            previous[i].counter = raw_status[i].ulRunTimeCounter;
        }
        previous_count = count;
        previous_total = total;
        have_baseline = 1U;
        g_monitor_task_count = count;
        g_monitor_cpu_valid = valid && idle_found;
        g_monitor_cpu_permille = g_monitor_cpu_valid ? 1000U - idle_usage : 0U;
    }
    g_monitor_free_heap = xPortGetFreeHeapSize();
    g_monitor_min_heap = xPortGetMinimumEverFreeHeapSize();
    __DMB();
    ++g_monitor_sequence;
    xTaskResumeAll();
}

static void MemoryExperiment(void)
{
    void *blocks[3];
    if (!g_memory_test_command) return;
    g_memory_test_command = 0U;
    g_memory_test_before = xPortGetFreeHeapSize();
    g_memory_test_after = g_memory_test_before;
    if (g_memory_test_before < 1024U) {
        g_memory_test_result = 2U;
        return;
    }
    blocks[0] = pvPortMalloc(128U);
    blocks[1] = pvPortMalloc(192U);
    blocks[2] = pvPortMalloc(256U);
    configASSERT(blocks[0] && blocks[1] && blocks[2]);
    memset(blocks[0], 0xA5, 128U);
    memset(blocks[1], 0x5A, 192U);
    memset(blocks[2], 0x3C, 256U);
    vPortFree(blocks[1]);
    vPortFree(blocks[0]);
    vPortFree(blocks[2]);
    g_memory_test_after = xPortGetFreeHeapSize();
    g_memory_test_result = 1U;
    AppLogSubmit(LOG_MEMORY_TEST, g_memory_test_before, g_memory_test_after, xPortGetMinimumEverFreeHeapSize());
}

void AppMonitorTask(void *argument)
{
    EventBits_t bits;
    uint32_t burst, i, reported_runs = 0U;
    (void)argument;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        /* 先报告上一轮结果，再接受新一轮命令，避免新实验清零旧结果。 */
        if (reported_runs != g_sync_test_runs) {
            reported_runs = g_sync_test_runs;
            AppLogSubmit(LOG_SYNC_TEST, reported_runs, g_sync_test_wait_ticks, g_sync_test_inherited_priority);
        }
        AppExperimentsPoll();
        MemoryExperiment();
        burst = g_log_test_burst_count;
        g_log_test_burst_count = 0U;
        if (burst > 32U) burst = 32U;
        for (i = 0U; i < burst; ++i) AppLogSubmit(LOG_MONITOR, i, burst, 0U);
        bits = xEventGroupWaitBits(g_system_events, EVT_RADIO_READY | EVT_PAIRED,
                                  pdFALSE, pdTRUE, pdMS_TO_TICKS(20));
        g_monitor_events = bits & EVT_SYSTEM_MASK;
        if ((bits & (EVT_RADIO_READY | EVT_PAIRED)) != (EVT_RADIO_READY | EVT_PAIRED)) ++g_monitor_ready_timeouts;
        CollectMetrics();
        AppLogSubmit(LOG_MONITOR, g_monitor_free_heap, g_monitor_cpu_permille, g_adc_dropped_count);
    }
}
