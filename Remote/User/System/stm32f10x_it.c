/**
  ******************************************************************************
  * @file    Project/STM32F10x_StdPeriph_Template/stm32f10x_it.c 
  * @author  MCD Application Team
  * @version V3.5.0
  * @date    08-April-2011
  * @brief   Main Interrupt Service Routines.
  *          This file provides template for all exceptions handler and 
  *          peripherals interrupt service routine.
  ******************************************************************************
  * @attention
  *
  * THE PRESENT FIRMWARE WHICH IS FOR GUIDANCE ONLY AIMS AT PROVIDING CUSTOMERS
  * WITH CODING INFORMATION REGARDING THEIR PRODUCTS IN ORDER FOR THEM TO SAVE
  * TIME. AS A RESULT, STMICROELECTRONICS SHALL NOT BE HELD LIABLE FOR ANY
  * DIRECT, INDIRECT OR CONSEQUENTIAL DAMAGES WITH RESPECT TO ANY CLAIMS ARISING
  * FROM THE CONTENT OF SUCH FIRMWARE AND/OR THE USE MADE BY CUSTOMERS OF THE
  * CODING INFORMATION CONTAINED HEREIN IN CONNECTION WITH THEIR PRODUCTS.
  *
  * <h2><center>&copy; COPYRIGHT 2011 STMicroelectronics</center></h2>
  ******************************************************************************
  */

/* Includes ------------------------------------------------------------------*/
#include "stm32f10x_it.h"
#include "FreeRTOS.h"
#include "task.h"
#include "adc.h"
#include "app_rtos.h"
#include "app_radio.h"
extern void xPortSysTickHandler(void);
extern __IO uint32_t g_system_tick_ms;
/** @addtogroup STM32F10x_StdPeriph_Template
  * @{
  */

/* Private typedef -----------------------------------------------------------*/
/* Private define ------------------------------------------------------------*/
/* Private macro -------------------------------------------------------------*/
/* Private variables ---------------------------------------------------------*/
/* Private function prototypes -----------------------------------------------*/
/* Private functions ---------------------------------------------------------*/

/******************************************************************************/
/*            Cortex-M3 Processor Exceptions Handlers                         */
/******************************************************************************/

/**
  * @brief  This function handles NMI exception.
  * @param  None
  * @retval None
  */
void NMI_Handler(void)
{
}

/**
  * @brief  This function handles Hard Fault exception.
  * @param  None
  * @retval None
  */
void HardFault_Handler(void)
{
  /* Go to infinite loop when Hard Fault exception occurs */
  while (1)
  {
  }
}

/**
  * @brief  This function handles Memory Manage exception.
  * @param  None
  * @retval None
  */
void MemManage_Handler(void)
{
  /* Go to infinite loop when Memory Manage exception occurs */
  while (1)
  {
  }
}

/**
  * @brief  This function handles Bus Fault exception.
  * @param  None
  * @retval None
  */
void BusFault_Handler(void)
{
  /* Go to infinite loop when Bus Fault exception occurs */
  while (1)
  {
  }
}

/**
  * @brief  This function handles Usage Fault exception.
  * @param  None
  * @retval None
  */
void UsageFault_Handler(void)
{
  /* Go to infinite loop when Usage Fault exception occurs */
  while (1)
  {
  }
}

/**
  * @brief  This function handles SVCall exception.
  * @param  None
  * @retval None
  */
//void SVC_Handler(void)
//{
//}

/**
  * @brief  This function handles Debug Monitor exception.
  * @param  None
  * @retval None
  */
void DebugMon_Handler(void)
{
}

/**
  * @brief  This function handles PendSVC exception.
  * @param  None
  * @retval None
  */
//void PendSV_Handler(void)
//{
//}

/**
  * @brief  This function handles SysTick Handler.
  * @param  None
  * @retval None
  */
void SysTick_Handler(void)
{
    ++g_system_tick_ms;
    /* 调度开始后就把节拍交给内核；调度器挂起时也要交，内核会暂存。 */
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        xPortSysTickHandler();
    }
}

/**
  * @brief  This function handles SysTick Handler.
  * @param  None
  * @retval None
  */
//void SysTick_Handler(void)
//{
//}

/******************************************************************************/
/*                 STM32F10x Peripherals Interrupt Handlers                   */
/*  Add here the Interrupt Handler for the used peripheral(s) (PPP), for the  */
/*  available peripheral interrupt handler's name please refer to the startup */
/*  file (startup_stm32f10x_xx.s).                                            */
/******************************************************************************/

/**
  * @brief  This function handles PPP interrupt request.
  * @param  None
  * @retval None
  */
/*void PPP_IRQHandler(void)
{
}*/

/**
  * @}
  */ 


/******************* (C) COPYRIGHT 2011 STMicroelectronics *****END OF FILE****/

/* DMA 已把四路 ADC 值搬进 ADC_value[]，中断只负责把这一帧交给任务。
 * 不在中断里做浮点换算、SPI 收发或等待无线 IRQ。 */
void DMA1_Channel1_IRQHandler(void)
{
    BaseType_t higher = pdFALSE;
    AdcFrame frame;
    unsigned int i;
    if (DMA_GetITStatus(DMA1_IT_TC1) != RESET) {
        DMA_ClearITPendingBit(DMA1_IT_TC1);
        for (i = 0U; i < 4U; ++i) frame.adc[i] = ADC_value[i];
        //为啥要记时间？app_task.c里面用这个判断数据是否过期
        frame.tick = xTaskGetTickCountFromISR(); //相当于给这份ADC数据贴一个时间标签，FromISR表示供中断使用的版本
        frame.sequence = ++g_adc_sample_count;
        /* 长度为 1 的队列保留最新帧；这里复制内容，不传数组地址。 */
        xQueueOverwriteFromISR(g_adc_queue, &frame, &higher); //把frame的内容复制到队列中去，谁来取？xQueueReceive(g_adc_queue, &frame, pdMS_TO_TICKS(100));
        /*为啥higher会从pdFALSE变成pdTRUE
        情况1：有一个任务正在阻塞等待这个队列的数据。
        情况2：这次写入把它唤醒了，而且它的任务优先级高于中断发生前正在运行的任务。
        */
        /* 如果唤醒了更高优先级任务，退出中断后立即切换过去处理。 */
        portYIELD_FROM_ISR(higher); //根据higher是否为pdTRUE来判断是否请求任务切换
    }
}

/*
① 无线任务调用 xQueueReceive()  队列为空，无线任务阻塞等待数据。
② CPU 去运行慢任务，优先级为 1。
③ DMA 完成，CPU 暂停慢任务，进入 DMA 中断。
④ 中断调用 xQueueOverwriteFromISR()：
   放入新数据。
   无线任务等到了数据，从阻塞变为就绪。
   FreeRTOS 比较任务优先级：
       无线任务 4 > 被中断的慢任务 1
   所以通过指针把 higher 改成 pdTRUE。
⑤ portYIELD_FROM_ISR(higher) 请求切换任务。
   退出中断后，无线任务可以优先运行。
*/

/* ISR 仅清 EXTI 和发送唤醒；SPI 状态、ACK 与超时恢复均留给 RadioTask。 */
void EXTI0_IRQHandler(void)
{
    AppRadioIrqHandler();
}
