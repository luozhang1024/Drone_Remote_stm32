#include "nvic.h"

void NVIC_config(void)
{
    NVIC_InitTypeDef irq;
    /* 四位都用于抢占优先级；整个程序只在这里配置一次分组。 */
    NVIC_PriorityGroupConfig(NVIC_PriorityGroup_4);
    irq.NVIC_IRQChannel = DMA1_Channel1_IRQn;
    irq.NVIC_IRQChannelPreemptionPriority = 6;
    irq.NVIC_IRQChannelSubPriority = 0;
    /* 这里只配置优先级；RadioTask 就绪后再打开 DMA 中断。 */
    irq.NVIC_IRQChannelCmd = DISABLE;
    NVIC_Init(&irq);
    irq.NVIC_IRQChannel = EXTI0_IRQn;
    /* 无线 IRQ 同样使用 FromISR API，只能处于 syscall 边界 5 或更低紧迫度。 */
    NVIC_Init(&irq);
}
