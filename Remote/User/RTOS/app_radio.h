#ifndef APP_RADIO_H
#define APP_RADIO_H
#include "app_rtos.h"
/* 默认 1：任务通知；调试器改为 0：二值信号量。仅在下一次事务边界生效。 */
extern volatile uint32_t g_radio_wait_mode;
extern volatile uint32_t g_radio_irq_count;
extern volatile uint32_t g_radio_irq_timeouts;
extern volatile uint32_t g_radio_spurious_irqs;
extern volatile uint8_t g_radio_hardware_ready;
void AppRadioIrqInit(void);
void AppRadioIrqHandler(void);
uint8_t AppRadioTransfer(const uint8_t *packet);
#endif
