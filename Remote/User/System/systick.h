#ifndef _systick_h_
#define _systick_h_
#include "stm32f10x.h"
void SysTick_init(void);
void Delay_us(uint32_t us);
uint32_t GetTick(void);
/* 只读取已由 SysTick_init 开启的 DWT 自由运行计数，不复位。 */
uint32_t GetCycleCount(void);
void Delay_ms(uint32_t ms);
#endif
