#include "stm32f10x.h"
#include "app_rtos.h"

static volatile uint32_t runtime_ticks;

/* TIM2 当前无其他调用者；从 RCC 读取 APB1 时钟，处理 APB 分频后的定时器倍频。 */
void AppRunTimeTimerInit(void)
{
    RCC_ClocksTypeDef clocks;
    TIM_TimeBaseInitTypeDef timer;
    NVIC_InitTypeDef irq;
    uint32_t timer_hz;
    RCC_GetClocksFreq(&clocks);
    timer_hz = clocks.PCLK1_Frequency;
    if ((RCC->CFGR & RCC_CFGR_PPRE1) >= RCC_CFGR_PPRE1_DIV2) timer_hz *= 2U;
    configASSERT(timer_hz >= 1000000U && timer_hz % 1000000U == 0U);
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_TIM2, ENABLE);
    TIM_TimeBaseStructInit(&timer);
    timer.TIM_Prescaler = (uint16_t)(timer_hz / 1000000U - 1U);
    timer.TIM_Period = 99U; /* 1 MHz / 100 = 10 kHz。 */
    TIM_TimeBaseInit(TIM2, &timer);
    TIM_SetCounter(TIM2, 0U);
    TIM_ClearITPendingBit(TIM2, TIM_IT_Update);
    runtime_ticks = 0U; /* 只在启动调度器时初始化一次。 */
    irq.NVIC_IRQChannel = TIM2_IRQn;
    irq.NVIC_IRQChannelPreemptionPriority = 4U; /* 高于 syscall 边界，ISR 不调用 RTOS。 */
    irq.NVIC_IRQChannelSubPriority = 0U;
    irq.NVIC_IRQChannelCmd = ENABLE;
    NVIC_Init(&irq);
    TIM_ITConfig(TIM2, TIM_IT_Update, ENABLE);
    TIM_Cmd(TIM2, ENABLE);
}

unsigned long AppRunTimeCounter(void)
{
    return runtime_ticks;
}

void TIM2_IRQHandler(void)
{
    if (TIM_GetITStatus(TIM2, TIM_IT_Update) != RESET) {
        TIM_ClearITPendingBit(TIM2, TIM_IT_Update);
        ++runtime_ticks;
    }
}
