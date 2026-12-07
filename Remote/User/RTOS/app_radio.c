#include "app_radio.h"
#include "app_services.h"
#include "nrf24l01.h"
#include "sendpacket.h"
#include "systick.h"

volatile uint32_t g_radio_wait_mode = 1U;
volatile uint32_t g_radio_irq_count;
volatile uint32_t g_radio_irq_timeouts;
volatile uint32_t g_radio_spurious_irqs;
volatile uint8_t g_radio_hardware_ready;
static volatile uint8_t active_wait_mode = 1U;

void AppRadioIrqInit(void)
{
    EXTI_InitTypeDef exti;
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_AFIO, ENABLE);
    GPIO_EXTILineConfig(GPIO_PortSourceGPIOB, GPIO_PinSource0);
    exti.EXTI_Line = EXTI_Line0;
    exti.EXTI_Mode = EXTI_Mode_Interrupt;
    exti.EXTI_Trigger = EXTI_Trigger_Falling;
    exti.EXTI_LineCmd = ENABLE;
    EXTI_Init(&exti);
    EXTI_ClearITPendingBit(EXTI_Line0);
    NVIC_ClearPendingIRQ(EXTI0_IRQn);
    g_radio_hardware_ready = (NRF24L01_Read_Reg(CONFIG) == 0x0EU && NRF24L01_AbortTx() != NRF24L01_ERR);
    NVIC_EnableIRQ(EXTI0_IRQn); /* 句柄、信号量已由启动任务创建。 */
}

void AppRadioIrqHandler(void)
{
    BaseType_t higher = pdFALSE;
    if (EXTI_GetITStatus(EXTI_Line0) != RESET) {
        EXTI_ClearITPendingBit(EXTI_Line0);
        ++g_radio_irq_count;
        if (active_wait_mode) vTaskNotifyGiveFromISR(g_radio_task, &higher);
        else xSemaphoreGiveFromISR(g_radio_done, &higher);
        portYIELD_FROM_ISR(higher);
    }
}

uint8_t AppRadioTransfer(const uint8_t *packet)
{
    TickType_t started, elapsed, remaining;
    uint32_t signaled;
    uint8_t result;
    if (!g_radio_hardware_ready) {
        /* 模块断电/总线故障后恢复当前配对地址与工作配置，等待 PWR_UP 稳定。
         * 不调用会覆盖 TX_ADDR 的开机自检，也不发送缓存中的旧载荷。 */
        if (NRF24L01_TX_Mode() == NRF24L01_ERR) {
            NrfInvalidateRx();
            return NRF24L01_ERR;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    /* 仅屏蔽无线 EXTI，ADC/tick 仍可运行；此处绝不长时间全局关中断。 */
    EXTI->IMR &= ~EXTI_Line0;
    result = NRF24L01_PrepareTx(packet);
    EXTI_ClearITPendingBit(EXTI_Line0);
    NVIC_ClearPendingIRQ(EXTI0_IRQn);
    (void)xSemaphoreTake(g_radio_done, 0);
    (void)ulTaskNotifyTake(pdTRUE, 0); /* 必须在 Start 之前清旧通知。 */
    active_wait_mode = (g_radio_wait_mode != 0U);
    EXTI->IMR |= EXTI_Line0;
    if (result == NRF24L01_ERR) {
        g_radio_hardware_ready = 0U;
        NrfInvalidateRx();
        return result;
    }
    started = xTaskGetTickCount();
    NRF24L01_StartTx(); /* IRQ 可能在这里先到，计数/信号量会保存它。 */
    remaining = pdMS_TO_TICKS(NRF24L01_TX_TIMEOUT_MS);
    for (;;) {
        signaled = active_wait_mode ? ulTaskNotifyTake(pdTRUE, remaining) :
                   (uint32_t)xSemaphoreTake(g_radio_done, remaining);
        result = NRF24L01_FinishTx(); /* 通知本身不是成功证明，含超时边界竞态检查。 */
        if (result != NRF24L01_PENDING) break;
        if (signaled) ++g_radio_spurious_irqs;
        elapsed = xTaskGetTickCount() - started;
        if (!signaled || elapsed >= pdMS_TO_TICKS(NRF24L01_TX_TIMEOUT_MS)) {
            ++g_radio_irq_timeouts;
            result = NRF24L01_AbortTx() == NRF24L01_ERR ? NRF24L01_ERR : NRF24L01_TIMEOUT;
            break;
        }
        remaining = pdMS_TO_TICKS(NRF24L01_TX_TIMEOUT_MS) - elapsed;
    }
    if (result == NRF24L01_ERR) {
        NRF24L01_AbortTx();
        NrfInvalidateRx();
    }
    g_radio_hardware_ready = (result != NRF24L01_ERR);
    return result;
}
