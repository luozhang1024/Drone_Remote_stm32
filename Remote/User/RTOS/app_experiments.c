#include "app_experiments.h"
#include "app_services.h"

volatile uint32_t g_sync_test_command;
volatile uint32_t g_sync_test_busy;
volatile uint32_t g_sync_test_wait_ticks;
volatile uint32_t g_sync_test_inherited_priority;
volatile uint32_t g_sync_test_runs;
static SemaphoreHandle_t demo_mutex, demo_binary, selected_lock;
static TaskHandle_t low_task, middle_task, high_task;
static uint8_t completed;

static void Complete(uint8_t mask)
{
    taskENTER_CRITICAL();
    completed |= mask;
    if (completed == 7U) {
        ++g_sync_test_runs;
        g_sync_test_busy = 0U;
    }
    taskEXIT_CRITICAL();
}

static void LowTask(void *argument)
{
    (void)argument;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (xSemaphoreTake(selected_lock, pdMS_TO_TICKS(100)) == pdTRUE) {
            xTaskNotifyGive(high_task); /* 高优先级请求锁后阻塞；mutex 将低任务提到 3。 */
            g_sync_test_inherited_priority = uxTaskPriorityGet(NULL);
            xTaskNotifyGive(middle_task);
            AppBoundedWork(2U);
            xSemaphoreGive(selected_lock);
        } else {
            /* 异常时也唤醒另外两位，让本轮实验有限结束。 */
            xTaskNotifyGive(high_task);
            xTaskNotifyGive(middle_task);
        }
        Complete(1U);
    }
}

static void MiddleTask(void *argument)
{
    (void)argument;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        AppBoundedWork(8U); /* 有限负载；RadioTask(4) 始终可以抢占。 */
        Complete(2U);
    }
}

static void HighTask(void *argument)
{
    TickType_t started;
    (void)argument;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        started = xTaskGetTickCount();
        if (xSemaphoreTake(selected_lock, pdMS_TO_TICKS(100)) == pdTRUE) {
            g_sync_test_wait_ticks = xTaskGetTickCount() - started;
            xSemaphoreGive(selected_lock);
        } else g_sync_test_wait_ticks = 0xFFFFFFFFUL;
        Complete(4U);
    }
}

void AppExperimentsInit(void)
{
    BaseType_t result;
    demo_mutex = xSemaphoreCreateMutex();
    demo_binary = xSemaphoreCreateBinary();
    configASSERT(demo_mutex && demo_binary);
    result = xSemaphoreGive(demo_binary);
    configASSERT(result == pdPASS);
}

void AppExperimentsPoll(void)
{
    BaseType_t result;
    uint32_t command = g_sync_test_command;
    if (!command) return;
    g_sync_test_command = 0U;
    if (g_sync_test_busy || command > 2U) return;
    if (low_task == NULL) {
        /* 首次显式请求时才创建。启动任务早已回收，减少开机堆峰值。 */
        taskENTER_CRITICAL();
        result = xTaskCreate(LowTask, "demo_low", 128, NULL, 1, &low_task);
        configASSERT(result == pdPASS);
        result = xTaskCreate(MiddleTask, "demo_mid", 128, NULL, 2, &middle_task);
        configASSERT(result == pdPASS);
        result = xTaskCreate(HighTask, "demo_high", 128, NULL, 3, &high_task);
        configASSERT(result == pdPASS);
        taskEXIT_CRITICAL();
    }
    selected_lock = command == 1U ? demo_mutex : demo_binary;
    completed = 0U;
    g_sync_test_busy = 1U;
    g_sync_test_wait_ticks = 0U;
    g_sync_test_inherited_priority = 0U;
    xTaskNotifyGive(low_task);
    /* 结果可在 Watch 查看；日志在下一次维护时读取，避免打印影响本轮时序。 */
}
