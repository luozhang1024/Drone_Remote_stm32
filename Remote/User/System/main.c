#include "stm32f10x.h"
#include "systick.h"
#include "nvic.h"
#include "led.h"
#include "spi.h"
#include "nrf24l01.h"
#include "usart1.h"
#include "key.h"
#include "adc.h"
#include "pair_freq.h"
#include "timing_trigger.h"
#include "app_rtos.h"
#include "oled.h"

/* main 只创建启动任务，业务任务由它统一创建。 */
static TaskHandle_t AppTaskCreate_Handle = NULL;
static void BSP_Init(void);

int main(void)
{
    BaseType_t xReturn = pdPASS;
    /* 第一步：初始化外设，但先不启动 TIM4，避免 DMA 中断来得太早。 */
    BSP_Init();
    /* 第二步：创建“负责创建业务任务”的启动任务。
     * 此时调度器还没有启动，创建成功也不会马上执行 AppTaskCreate。 */
    xReturn = xTaskCreate((TaskFunction_t) AppTaskCreate,       /* 任务入口函数 */
                         (const char *)   "AppTaskCreate",   /* 调试时显示的任务名 */
                         (uint16_t)       512,               /* 栈深度：512 word = 2048 字节 */
                         (void *)         NULL,              /* 不传入额外参数 */
                         (UBaseType_t)    1,                 /* 启动任务优先级 */
                         (TaskHandle_t *) &AppTaskCreate_Handle); /* 接收任务句柄的地址 */
    configASSERT(xReturn == pdPASS);
    /* 第三步：启动调度器，AppTaskCreate 从这里之后才有机会运行。 */
    if (pdPASS == xReturn)
    {
        vTaskStartScheduler();
    }
    /* 正常不会返回；创建失败或调度器启动失败时保留错误现场。 */
    AppAssertFailed("scheduler start failed", 0);
    for (;;) {}
}

/* 和教程的 BSP_Init 一样，集中放置启动前的硬件初始化。 */
static void BSP_Init(void)
{
    uint8_t attempt;
    /* 时钟初始化。注意 SystemInit() 其实在启动文件 Reset_Handler 里已经调用过一次，
     * 这里再调一次是保险（它幂等，重复调用结果一致），调试时也方便下断点。 */
    /* SystemInit() = 配硬件，处理流程如下：
     *   ① 上电复位：CFGR.SW 复位值为 00，SYSCLK 默认就是 HSI 8MHz 内部RC。
     *      先用 HSI 是因为它不需要外部器件、必然可用，是"保底时钟"。
     *   ② SystemInit() 内部依次：
     *      ├─ RCC->CR |= HSION      保险，确保 HSI 开着（此刻系统正跑在 HSI 上）
     *      ├─ RCC->CR |= HSEON      打开外部 8MHz 晶振，等 HSERDY 置位
     *      │     晶振起振约 1~2ms；这段等待期间 CPU 仍由 HSI 提供时钟，
     *      │     所以晶振没起振芯片也不会死机，只是停在 8MHz。
     *      ├─ FLASH->ACR            开预取 + 设 2 个等待周期(72MHz 必需，且必须在切频前设)
     *      ├─ CFGR 的 HPRE/PPRE1/PPRE2  设分频：HCLK=72M，PCLK1=36M，PCLK2=72M
     *      │     这三步只是写"分频比参数"，此时 SYSCLK 还是 HSI，改了也不生效。
     *      ├─ CFGR 的 PLLSRC=HSE + PLLMUL=×9   配 PLL 输入源和倍频
     *      ├─ RCC->CR |= PLLON      启动 PLL，等 PLLRDY
     *      ├─ CFGR.SW = PLL         ★总开关★：这一刻 SYSCLK 才从 HSI 切到 PLL
     *      └─ 等 CFGR.SWS == 0x08   确认切换真正完成
     *   ③ 此后 SYSCLK = 72MHz，源头是外部晶振 HSE。HSI 仍开着但不再被使用。
     *   结果：SPI1 在 PCLK2=72MHz 上分频 8 → 9MHz（nRF24L01 上限 10MHz，合适）。 */
    SystemInit();
    /* SystemCoreClockUpdate() 与上面相反：它【不改任何硬件】，只是去读 RCC 寄存器
     * 反推当前真实主频，写进全局变量 SystemCoreClock。该变量初值是编译期按宏写死的
     * 72MHz，如果晶振没起振（实际跑在 HSI 8MHz）或改了 PLL 倍频却没同步改宏，
     * 变量就会与事实不符，进而让下面这些依赖它的计算全错：
     *   - DWT 微秒延时及 OLED 绘制周期数的换算
     *   - FreeRTOS 的 SysTick 重装值：SystemCoreClock/configTICK_RATE_HZ
     *   - 串口波特率计算
     * 所以启动时同步一次，让变量反映"硬件真实状态"而不是"编译期假设"。 */
    SystemCoreClockUpdate();
    NVIC_config(); /* 统一 Group_4；DMA 中断先禁用。 */
    SysTick_init();
    LedInit();
    USART_Config();
    get_chip_id();
    SPI1_Init();
    NRF24L01_Init();
    /* 模块缺失最多检查三次，不让系统永远卡在开机自检。 */
    for (attempt = 0U; attempt < 3U; ++attempt)
    {
        if (NRF24L01_Check() == 0U) break;
        Delay_ms(10);
    }
    if (attempt == 3U) printf("NRF24L01 unavailable; continuing with bounded TX errors\r\n");
    if (NRF24L01_TX_Mode() == NRF24L01_ERR) printf("NRF24L01 configuration failed; tasks will retry\r\n");
    KeyInit();
    OLED_Init(); /* 含启动延时，在调度前完成；运行后的显示只归 UiTask。 */
    ADC_Config();            /* ADC/DMA 已准备好，但还没有定时触发。 */
    timing_trigger_init();   /* 这里只配置 TIM4，真正启动放在 RadioTask。 */
    /* 此处不能启动采样：队列要等 AppTaskCreate 运行时才创建。 */
}
