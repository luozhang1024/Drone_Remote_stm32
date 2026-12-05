#include "stm32f10x.h"
#include "app_rtos.h"

const char * volatile g_assert_file;
volatile int g_assert_line;
TaskHandle_t volatile g_overflow_task;
const char * volatile g_overflow_task_name;

void AppAssertFailed(const char *file, int line)
{
    __disable_irq();
    g_assert_file = file;
    g_assert_line = line;
    for (;;) { }
}

void vApplicationMallocFailedHook(void)
{
    /* RTOS 堆不足时内核会调用这里。 */
    AppAssertFailed("malloc", 0);
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{
    __disable_irq();
    /* 记录哪个任务的栈溢出了；name 指向现场，不在错误路径里复制或分配。 */
    g_overflow_task = task;
    g_overflow_task_name = name;
    AppAssertFailed("stack overflow", 0);
}

/* 开启静态分配后，Idle / Timer Service 也必须有独立的固定存储。 */
void vApplicationGetIdleTaskMemory(StaticTask_t **tcb, StackType_t **stack, uint32_t *depth)
{
    static StaticTask_t idle_tcb;
    static StackType_t idle_stack[configMINIMAL_STACK_SIZE];
    *tcb = &idle_tcb;
    *stack = idle_stack;
    *depth = configMINIMAL_STACK_SIZE;
}

void vApplicationGetTimerTaskMemory(StaticTask_t **tcb, StackType_t **stack, uint32_t *depth)
{
    static StaticTask_t timer_tcb;
    static StackType_t timer_stack[configTIMER_TASK_STACK_DEPTH];
    *tcb = &timer_tcb;
    *stack = timer_stack;
    *depth = configTIMER_TASK_STACK_DEPTH;
}
