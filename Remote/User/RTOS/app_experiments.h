#ifndef APP_EXPERIMENTS_H
#define APP_EXPERIMENTS_H
#include "app_rtos.h"
extern volatile uint32_t g_sync_test_command; /* 1 mutex, 2 binary semaphore */
extern volatile uint32_t g_sync_test_busy;
extern volatile uint32_t g_sync_test_wait_ticks;
extern volatile uint32_t g_sync_test_inherited_priority;
extern volatile uint32_t g_sync_test_runs;
void AppExperimentsInit(void);
void AppExperimentsPoll(void);
#endif
