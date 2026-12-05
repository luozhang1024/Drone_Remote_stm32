#ifndef APP_SERVICES_H
#define APP_SERVICES_H
#include "app_rtos.h"
#include "semphr.h"
#include "event_groups.h"
#include "timers.h"

#define EVT_RADIO_READY (1UL << 0)
#define EVT_PAIRED      (1UL << 1)
#define EVT_LINK_ONLINE (1UL << 2)
#define EVT_ADC_FAULT   (1UL << 3)
#define EVT_SYSTEM_MASK (EVT_RADIO_READY | EVT_PAIRED | EVT_LINK_ONLINE | EVT_ADC_FAULT)
#define APP_STATS_CAPACITY 16U
#define APP_PAIR_HINT_MS 5000U

typedef enum { LOG_MONITOR = 1, LOG_RADIO_ERROR, LOG_SYNC_TEST, LOG_MEMORY_TEST } AppLogCode;
typedef struct {
    char name[configMAX_TASK_NAME_LEN];
    TaskHandle_t handle;
    UBaseType_t number;
    uint32_t run_count;
    UBaseType_t stack_words;
    UBaseType_t priority;
    uint16_t permille;
} AppTaskMetric;
extern SemaphoreHandle_t g_radio_done;
extern SemaphoreHandle_t g_uart_mutex;
extern EventGroupHandle_t g_system_events;
extern QueueHandle_t g_pair_hint_queue;
extern TaskHandle_t g_monitor_task;
extern TaskHandle_t g_log_task;
extern TimerHandle_t g_maintenance_timer;
extern TimerHandle_t g_pair_hint_timer;
extern volatile uint32_t g_timer_test_command; /* 1 stop, 2 start, 3 reset, 4 change period */
extern volatile uint32_t g_timer_test_period_ms;
extern volatile uint32_t g_timer_command_failures;
extern volatile uint32_t g_maintenance_callbacks;
extern volatile uint32_t g_pair_hint_callbacks;
extern volatile uint32_t g_log_dropped;
extern volatile uint32_t g_log_uart_errors;
extern volatile uint32_t g_log_test_delay_ms;
extern volatile uint32_t g_log_test_burst_count;
extern volatile uint32_t g_memory_test_command;
extern volatile uint32_t g_memory_test_before;
extern volatile uint32_t g_memory_test_after;
extern volatile uint32_t g_memory_test_result; /* 0 idle, 1 complete, 2 insufficient free heap */
extern volatile uint32_t g_cpu_test_load_ms;
extern volatile uint32_t g_monitor_sequence; /* 奇数：写入中；偶数：完整快照 */
extern volatile uint32_t g_monitor_task_count;
extern volatile uint32_t g_monitor_free_heap;
extern volatile uint32_t g_monitor_min_heap;
extern volatile uint32_t g_monitor_cpu_permille;
extern volatile uint32_t g_monitor_cpu_valid;
extern volatile uint32_t g_monitor_stats_overflow;
extern volatile uint32_t g_monitor_ready_timeouts;
extern volatile uint32_t g_monitor_events;
extern AppTaskMetric g_task_metrics[APP_STATS_CAPACITY];

void AppServicesInit(void);
void AppServicesPoll(void);
void AppPairHintUpdate(uint8_t pairing);
void AppMonitorTask(void *argument);
void AppLogTask(void *argument);
BaseType_t AppLogSubmit(AppLogCode code, uint32_t a, uint32_t b, uint32_t c);
void AppBoundedWork(uint32_t milliseconds);
#endif
