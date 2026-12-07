# Remote：一步步引入 FreeRTOS 的实战迁移指南

适用工程：`Project/remote.uvprojx`；初始源码核对日期：2026-10-29，最近更新：2026-12-05。第 0～11 关已完成源码接入与本机软件验证；当前固件包含 ADC/DMA、无线 IRQ 阻塞等待、按键、UI、日志、监控、定时器及可触发的学习实验，各关尚未上板验收。第 6 关信号量与第 9 关通知保留可切换对照，默认使用任务通知。文中路径均相对于 `Remote/`。

**查看最终版本：** 先阅读 [FreeRTOS实验与验收.md](FreeRTOS实验与验收.md)，里面集中列出当前文件入口、Watch 变量、实验触发命令和待上板记录。本指南仍保留各阶段原始步骤，历史编译数字不能作为最终固件预算。

目标是用现有遥控器练习任务、调度、队列、信号量、互斥量、事件组、软件定时器、任务通知、内存、中断和 CPU 统计。每次只迁移一条链路，编译、下载、观察结果，再进入下一阶段。建议每个通过验收的阶段保存一次 Git 提交。

## 1. 当前工程到底处于什么状态

### 1.1 已经具备的条件

| 项目       | 从当前源码确认的事实                                                               |
| ---------- | ---------------------------------------------------------------------------------- |
| MCU        | Keil 目标为 STM32F103C8，Cortex-M3                                                 |
| 链接空间   | Flash 64 KiB，RAM 20 KiB，以工程配置为准                                           |
| 编译器     | ARMCC 5.06 update 6，`uAC6=0`                                                    |
| 时钟       | `Libraries/CMSIS/system_stm32f10x.c` 选择 72 MHz；实物晶振、实际时钟仍需上板确认 |
| 内核       | `FreeRTOS/include/task.h` 标明 V9.0.0                                            |
| 移植层     | 已加入 `FreeRTOS/port/RVDS/ARM_CM3/port.c`                                       |
| 内存管理   | 已加入 `FreeRTOS/port/MemMang/heap_4.c`                                          |
| 内核源文件 | Keil 中已经加入 tasks、queue、list、timers、event_groups、croutine                 |
| 配置       | 定时器、原生 trace、运行时间统计及静态/动态混合分配已启用；格式化统计关闭 |
| 主程序     | 启动 Radio/Key/UI/Slow/Monitor/Log；实验低中高任务首次触发时创建 |

因此，第一步是把已有内核真正接入启动和中断链路，不必重新下载一份不同版本内核。先保持 V9.0.0 跑通，后续升级另开阶段。V9 没有通知数组、Stream Buffer、Message Buffer 等新版接口，不要直接套用新版教程。

当前真实路径为 `User/System`、`User/BSP`、`User/App`。原 `README.md` 中部分 `user/driver` 路径和函数名称已经过时；操作时以当前源码及本文路径为准。

### 1.2 第 0 关裸机执行链路（第 3 关实验中暂停）

```text
main 初始化
  ├─ 主循环：WaitPairing → key_info → OledDisplayPairStatus
  └─ TIM4_CC4 每 20 ms 触发 ADC1 四通道扫描
       → DMA1_Channel1 搬运 ADC_value[4]
       → DMA1_Channel1_IRQHandler（在 User/App/sendpacket.c）
       → analyze_packet → data_exchange → NRF24L01_TxPacket
       → 等待 IRQ → 读取 ACK → 更新 LED
```

这里的实时问题不只是“没有任务”：DMA 中断里执行浮点换算、SPI、无线等待，配对主循环还会同时修改无线寄存器。迁移后要把中断缩短，并明确每份数据和每个外设由谁管理。

### 1.3 在迁移前建立裸机基线

1. 用当前 Keil 工程 Rebuild，保存错误、警告和 map 文件；若当前版本已不能运行，先修复下面的阻塞问题。
2. 下载后确认串口、LED、四路摇杆数值、配对和 OLED 的实际表现。
3. 测量或用 GPIO 标记记录 DMA 周期和中断执行时间。
4. 记录断开飞机、断开 NRF 模块后程序是否卡住。
5. 保存工程和配置快照，后续每阶段都与这份基线对照。

涉及无线联调时，拆除飞机桨叶或断开动力输出，尤其原有配对操作需要推高油门。

## 2. 第 0 关：先清理会掩盖 RTOS 问题的故障

以下表格保留第 0 关的原始问题和修复要求。2026-10-30 已完成对应源码修改及 Keil 编译检查；实施细节和上板验收见本节末尾。第 1～3 关实施情况见第 6 节，第 4 关见第 7 节，第 5 关见第 8 节；第 6～11 关记录见第 14 节末尾。

| 文件/位置                                                   | 当前问题                                                                | 操作与预期                                                                                                                                       |
| ----------------------------------------------------------- | ----------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------ |
| `User/BSP/nrf24l01/nrf24l01.c` 的 `NRF24L01_Read_Buf()` | `while(datalen>0)` 内没有递减 datalen，成功读取时会越界写入并无限循环 | 每成功处理一字节推进指针并递减剩余长度；检查空指针、错误出口和 CSN 释放；读 5 字节应准确结束                                                     |
| 同文件 `NRF24L01_TxPacket()`                              | `while(READ_NRF24L01_IRQ()!=0);` 无限等待                             | 改为有截止时间的等待；超时释放 CE/CSN，清理状态/FIFO，返回明确错误                                                                               |
| 同文件 `NRF24L01_Write_Buf()`                             | 空指针判断使用位与 `&`                                                | 改成 `(pBuf == NULL) && (datalen != 0U)`；避免混用位运算和逻辑运算                                                                             |
| `User/BSP/usart1/usart1.c`                                | 打开 RXNE 中断，但该文件没有接收 ISR 实现，当前系统中也未找到实现       | 最小启动阶段先关闭 RXNE 中断；需要命令行时再补接收 ISR                                                                                           |
| `User/BSP/adc/adc.c`                                      | ADC 使能在校准之后，复位校准后等待的也是校准状态                        | 按 STM32F1 标准库流程：使能 ADC、满足稳定时间、复位校准并等待 `ADC_GetResetCalibrationStatus()`、启动校准并等待 `ADC_GetCalibrationStatus()` |
| `User/App/sendpacket.c`                                   | `data_exchange()` 在 NOT 状态没有生成新帧                             | 明确未配对阶段使用的发现包策略，与飞机端确认；不要发送未初始化帧或残留帧                                                                         |
| 同文件 ACK 接收                                             | 固定读取 11 字节，没有先确认有效 RX 载荷，失败时状态可能过期            | 检查 RX_DR/FIFO、动态载荷宽度和读取返回值，再校验帧头尾；只有合法 ACK 刷新在线时间                                                               |

无线超时先给一个可配置的实验值，例如 15 ms，再结合 SETUP_RETR、空中时间及实测调整；它不是可靠性保证。驱动底层 SPI 的每个等待循环也必须有超时，否则外层超时无法生效。

**过关条件：** 无线模块不存在或飞机掉电时程序能返回错误，LED/串口仍可运行；读取函数不会超出调用者提供的缓冲区。未通过先排查驱动，不要把所有卡死归因于 RTOS。

### 第 0 关实施记录（2026-10-30）

已修改 Remote 固件，尚未启动 FreeRTOS 调度器：

- `NRF24L01_Read_Buf()` 按指定长度读取，每成功一字节推进指针和递减长度；读写接口拒绝非零长度的空指针，SPI 失败后释放 CSN。
- 发包前清理旧中断和收发 FIFO，检查 SPI 操作结果。等待 IRQ 默认限时 15 ms，超时返回 `NRF24L01_TIMEOUT (0xFE)`，通信错误返回 `NRF24L01_ERR (0xFF)`，达到硬件最大重试次数返回 `MAX_TX (0x10)`。成功发送返回 `TX_OK (0x20)`。
- 超时使用 DWT CYCCNT，避免当前 DMA ISR 阻塞 SysTick 导致截止时间不前进。NRF 初始化开启计数但不清零；无符号减法支持周期计数回绕。额外的一百万次轮询上限仅在计数器停用等异常时兜底，不代表这种异常下仍精确限时 15 ms。15 ms 指 IRQ 等待阶段，不含之前的 SPI 操作和之后的恢复开销；底层 SPI 的 TXE/RXNE 等待已有独立有界重试。
- 错误恢复时 CE 拉低、CSN 拉高，尝试清模块状态和收发 FIFO；模块物理断开时清理命令也可能失败，但每个 SPI 操作有界，不无限等待。修正 TX_Mode 写 SETUP_AW 缺少 W_REGISTER 命令位的问题。
- 启动时 NRF 自检最多尝试三次，失败打印诊断后继续初始化，不再永久停留在检测循环。模块缺失时仍会周期性发送并报告错误；**重新接入模块后建议复位**，目前未加入热插拔自动重配置。
- USART1 不启用未实现的 RXNE ISR，同时关闭对应 NVIC，保留现有轮询发送/读取接口；串口初始化不再修改系统中断分组。
- ADC 改成先使能、等待 1 ms 稳定、复位校准并检查复位状态、启动校准并检查校准状态。校准状态仍按硬件正常完成等待；本关未新增 ADC 故障恢复状态机。
- 每次组包先清零。NOT 状态发送固定全零的 11 字节探测载荷，故意不使用配对帧尾 `0x8B`。这是依据 `Drone/OBJ/pair_freq.c` 中仅检查帧尾的现有解析方式确定的：探测载荷可获得硬件 ACK，但不会触发飞机切地址。STEP1/DONE 的原有协议保持；硬件 ACK 不等于存在合法 ACK 载荷。
- 接收 ACK 前检查 RX_DR、RX FIFO 非空、动态载荷宽度必须为 11，以及每次 SPI 读取结果；长度错误或 SPI 读取失败丢弃 FIFO。通过帧头 `0xAA` 和帧尾 `0xAC` 检查后才发布数据并更新 `lastValidAckTick`。每次新事务/失败会清除旧在线标志，UI 另外在合法 ACK 超过 200 ms 未更新时清除在线状态；因此单次无合法 ACK 也会显示离线，这里尚未实现连续丢包容忍策略。
- 根据 `Drone/OBJ/parse_packet.c::NrfACKPacket()`，纠正 OLED 状态字段为 byte[1]（锁定）和 byte[2]（电量）；byte[3]/byte[4] 实际是电压值。飞机端源码无需更改。
- 新增可在调试器观察的 `g_radio_tx_ok`、`g_radio_tx_fail`、`g_radio_tx_timeout`、`g_radio_last_result`，不在 ISR 内打印日志。TX_OK 计数只表示硬件发送成功，不代表 ACK 应用载荷通过校验。

**软件验证：** 使用本机 Keil ARMCC 5.06 update 6 对 `Project/remote.uvprojx` 执行完整 Rebuild，结果为 0 错误、49 警告。警告来自未修改的 `FreeRTOSConfig.h` 打印式断言宏：内核源文件展开宏时未见 printf 声明；第 1 关将替换该断言实现。本关修改的业务/驱动文件没有编译警告。程序大小 Code=8960、RO-data=4292、RW-data=172、ZI-data=1804 字节；尚未链接进实际使用中的 RTOS 任务，不能据此推断最终 RTOS 内存预算。构建日志位于被忽略的 `Project/Objects/stage0-rebuild.log`。未连接硬件，编译通过不能替代下表验收。

| 上板实验       | 操作                                                       | 预期结果                                                                                              |
| -------------- | ---------------------------------------------------------- | ----------------------------------------------------------------------------------------------------- |
| 5 字节读取边界 | 读回地址到带前后哨兵字节的 5 字节数组，观察哨兵与 CSN      | 只写入 5 字节，哨兵不变，函数返回后 CSN 为高                                                          |
| 开机无 NRF     | 断电状态拆下模块再启动遥控器                               | 自检三次后打印缺失诊断；主循环继续，失败计数增加，无无限等待                                          |
| 飞机断电       | 模块正常、飞机掉电                                         | 常见返回 MAX_TX，失败计数增加；UI 显示离线，LED/主循环继续                                            |
| IRQ 永不拉低   | 使用测试固件/隔离连接令 MCU 始终读到 IRQ 高，保持 SPI 可用 | 返回 0xFE，超时计数增加；示波器测 IRQ 等待约 15 ms，CE 最终低、CSN 高；不要把外部电源直接短接模块输出 |
| 无效 ACK       | 测试端发送错误长度/错误头尾 ACK                            | 不更新 lastValidAckTick、不发布错误状态，不发生数组越界                                               |
| 默认发现与配对 | 上电先保持低油门，再执行高/低油门配对动作                  | NOT 阶段不因发现帧触发飞机配对；STEP1/DONE 按原流程切换；无新配对确认保证                             |
| 串口输入       | 向 USART1 发送字符                                         | 不进入未实现 ISR；诊断输出和主循环继续                                                                |
| 正常摇杆/状态  | 观察四路 ADC、合法 ACK 与显示                              | ADC 持续更新，锁定/低电状态对应飞机 ACK 的第 1/2 字节                                                 |

无线等待仍在 DMA ISR 中，配对主循环仍可能与它共享无线寄存器和状态；第 0 关没有解决完整并发架构。下一步按第 1～4 关启动内核并下放 ISR 业务，最终落实 RadioTask 的单一拥有者原则。

## 3. 先画出最终任务分工

以下频率、优先级和栈大小是练习起点，需要根据实测调整。任务优先级数字越大越高，和 NVIC 中断优先级的数字含义相反。

| 任务            | 起始优先级 | 触发方式                           | 起始栈深度（32 位 word） | 职责                                    |
| --------------- | ---------- | ---------------------------------- | ------------------------ | --------------------------------------- |
| RadioTask       | 4          | 等待 ADC 帧；无线阶段等待 IRQ 通知 | 384                      | 摇杆换算、配对状态机、组包、无线收发    |
| KeyTask         | 3          | `vTaskDelayUntil()`，10 ms       | 192                      | 按键消抖，发送稳定按键状态              |
| UiTask          | 2          | 100 ms 或状态变化                  | 384                      | 消费状态快照，独占 OLED 和 LED          |
| MonitorTask     | 1          | 维护定时器每秒通知，或实验请求唤醒 | 384                      | 堆、栈、丢帧、运行时间统计              |
| LogTask         | 1          | 等待日志块索引队列                 | 384                      | 独占格式化与串口发送，归还日志池名额   |
| SlowTask        | 1          | 100 ms 延时                        | 128                      | 调度、任务管理和可选有限 CPU 负载实验 |
| demo_low/mid/high | 1/2/3    | 各自等待通知，首次实验时创建       | 各 128                   | mutex 与二值信号量的优先级继承对照   |
| Idle            | 0          | 内核自动运行                       | 128                      | 回收自删任务资源，后续观察 CPU 空闲     |
| Timer Service   | 2          | 软件定时器/命令队列                | 256                      | 仅执行短回调，启用定时器后自动创建      |

当前配置下，固定业务任务与 Idle/Timer 的栈合计 8960 字节；三个实验任务增加 1536 字节，启动任务短暂占用 2048 字节。Key/Idle/Timer 的栈与 TCB 是静态对象；其余任务、同步对象与日志队列使用 heap_4 的 **11 KiB** 动态堆。最坏启动与实验创建预算已通过真实分配器仿真检查，详细数字见第 14 节末尾，实际栈水位和堆长期变化仍需上板。

```mermaid
flowchart LR
    T[TIM4 20 ms] --> A[ADC + DMA]
    A --> I[DMA ISR: 复制四路样本]
    I --> Q[长度 1 的采样队列]
    Q --> R[RadioTask: 输入/配对/无线]
    K[KeyTask] --> KQ[按键状态队列]
    KQ --> R
    N[NRF PB0 EXTI ISR] -->|任务通知| R
    R --> S[UI 状态快照队列]
    S --> U[UiTask: OLED/LED]
    R --> E[事件组: 就绪/配对/在线]
    M[MonitorTask] --> L[日志队列 / LogTask]
```

核心规则：RadioTask 独占 NRF/SPI、`tx`、`pair`、ACK 解析；UiTask 独占 OLED/LED；KeyTask 生产按键状态。其他任务通过副本通信。`volatile` 不能保证一个结构体整体读写一致。

## 4. 第 1 关：检查工程接入并配置最小内核

### 4.1 Keil 检查步骤

1. 打开 `Project/remote.uvprojx`，先保持 ARM Compiler 5；RVDS 的汇编移植代码不能直接假定兼容 Compiler 6。
2. 确认编译 `tasks.c`、`queue.c`、`list.c`、`port.c` 和唯一一份 `heap_4.c`；后续使用事件组/定时器时编译对应源文件。`croutine.c` 可以保留，但本指南不使用协程。
3. 确认 Include Paths 包含 `../FreeRTOS/include`、`../FreeRTOS/port/RVDS/ARM_CM3`、`../User/System`。
4. 检查现有包含目录 `../User/BSP/iusart3` 的拼写；需要 usart3 时改成实际的 `../User/BSP/usart3`。
5. 确认启动文件为 `Libraries/CMSIS/startup/startup_stm32f10x_md.s`，目标 RAM/Flash 与实物相符。
6. 新建建议目录 `User/RTOS`，添加后续的 `app_rtos.c/.h`、`app_tasks.c/.h`、`app_hooks.c`，将源文件加入 Keil 分组，并加头文件搜索路径。

不要同时编译多个 heap 文件，也不要同时加入 ARM_CM0/CM4 等其他 port。

### 4.2 修改已有 FreeRTOSConfig.h

下面是需要替换或确认的宏，不是让你在文件尾重复追加同名定义。未列出的现有配置先保留。

```c
#define configCPU_CLOCK_HZ                       (SystemCoreClock)
#define configTICK_RATE_HZ                       ((TickType_t)1000)
#define configMAX_PRIORITIES                     8
#define configUSE_PREEMPTION                     1
#define configUSE_TIME_SLICING                   1
#define configMINIMAL_STACK_SIZE                ((unsigned short)128)
#define configTOTAL_HEAP_SIZE                    ((size_t)(12 * 1024))
#define configSUPPORT_DYNAMIC_ALLOCATION        1
#define configSUPPORT_STATIC_ALLOCATION         0
#define configUSE_16_BIT_TICKS                   0
#define configUSE_TASK_NOTIFICATIONS             1
#define configUSE_MUTEXES                       1
#define configUSE_RECURSIVE_MUTEXES              0
#define configUSE_COUNTING_SEMAPHORES            1
#define configUSE_TIMERS                        0 /* 第 8 关再开启 */
#define configUSE_MALLOC_FAILED_HOOK             1
#define configCHECK_FOR_STACK_OVERFLOW           2
#define configUSE_TRACE_FACILITY                 0 /* 第 11 关再开启 */
#define configUSE_STATS_FORMATTING_FUNCTIONS     0
#define configGENERATE_RUN_TIME_STATS            0
#define INCLUDE_uxTaskGetStackHighWaterMark       1
#define INCLUDE_xTaskGetSchedulerState           1
#define INCLUDE_vTaskDelay                       1
#define INCLUDE_vTaskDelayUntil                  1
#define INCLUDE_vTaskDelete                      1
#define INCLUDE_vTaskSuspend                     1
#define INCLUDE_vTaskPrioritySet                 1
#define INCLUDE_uxTaskPriorityGet                1
#define INCLUDE_eTaskGetState                    1
#define configPRIO_BITS                          4
#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY  15
#define configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY 5
#define configKERNEL_INTERRUPT_PRIORITY \
    (configLIBRARY_LOWEST_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))
#define configMAX_SYSCALL_INTERRUPT_PRIORITY \
    (configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))
#define xPortPendSVHandler                       PendSV_Handler
#define vPortSVCHandler                          SVC_Handler
```

保留 `configUSE_TICKLESS_IDLE=0`、`configUSE_CO_ROUTINES=0`。先建立正常调度，再考虑低功耗。若减少 MAX_PRIORITIES，后面也要把 Timer Service 优先级改成有效范围内的数值。

现有 `configASSERT()` 只打印后继续执行，而且错误路径可能发生在中断或临界区。替换为停止并保留现场的实现。在配置头内声明普通类型接口，避免从配置头反向包含 task.h：

```c
void AppAssertFailed(const char *file, int line);
#define configASSERT(x) do { \
    if (!(x)) AppAssertFailed(__FILE__, __LINE__); \
} while (0)
```

在 `app_hooks.c` 中实现（可在调试器观察 file/line；不要在这里申请内存、拿互斥量或 printf）：

```c
#include "stm32f10x.h"
#include "FreeRTOS.h"
#include "task.h"

const char * volatile g_assert_file;
volatile int g_assert_line;

void AppAssertFailed(const char *file, int line)
{
    __disable_irq();
    g_assert_file = file;
    g_assert_line = line;
    for (;;) { }
}

void vApplicationMallocFailedHook(void)
{
    AppAssertFailed("malloc", 0);
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{
    (void)task;
    (void)name;
    AppAssertFailed("stack overflow", 0);
}
```

栈溢出检测不是内存保护，发现问题时数据可能已经损坏。预防仍靠正确栈预算和水位测量。

## 5. 第 2 关：交接 SysTick、中断分组和延时

### 5.1 给 NVIC 一个统一配置入口

1. 系统早期调用一次 `NVIC_PriorityGroupConfig(NVIC_PriorityGroup_4)`，将四位有效优先级都用于抢占优先级。
2. 删除或替换 `User/System/nvic.c` 和 `User/BSP/usart1/usart1.c` 中的 Group_2 配置，避免串口初始化覆盖分组。
3. DMA1_Channel1 设抢占优先级 6、子优先级 0。
4. 后续 NRF 使用 EXTI0 时设优先级 6，USART1 接收 ISR 若调用 RTOS 设优先级 7，子优先级均为 0。
5. 在调试器确认实际分组和 NVIC 寄存器，不只检查源代码。

| NVIC 逻辑优先级 | 是否可调用 FreeRTOS FromISR API  |
| --------------- | -------------------------------- |
| 0～4            | 不可以；即便任务再紧急也不能破例 |
| 5～15           | 可以，但只能用 FromISR 版本      |
| SysTick/PendSV  | 由移植层设为最低优先级           |

标准库 `NVIC_Init()` 接收未移位的 6/7；不要把已移位的 `0x60/0x70` 填入抢占优先级字段。

### 5.2 第一阶段保留启动前的毫秒时基

当前 `SysTick_Handler()` 只递增 `g_system_tick_ms`，内核不会获得 tick。为了继续支持调度前的 `OLED_Init()` 等毫秒延时，可以暂时保留裸机 1 kHz SysTick，并在调度开始后转交内核。

在 `User/System/stm32f10x_it.c` 的唯一一个 SysTick_Handler 中使用：

```c
#include "FreeRTOS.h"
#include "task.h"
extern __IO uint32_t g_system_tick_ms;
extern void xPortSysTickHandler(void);

void SysTick_Handler(void)
{
    ++g_system_tick_ms;
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        xPortSysTickHandler();
    }
}
```

这份兼容方案要求裸机和 RTOS tick 都是 1000 Hz，并且先不启用 tickless。调度器挂起时仍要向内核提交 tick，不能把条件写成只在 `taskSCHEDULER_RUNNING` 时调用。

保留现有 `xPortPendSVHandler → PendSV_Handler`、`vPortSVCHandler → SVC_Handler` 映射；当前 it.c 中这两个空函数已注释，继续保持。上面采用包装函数，所以**不要再定义** `xPortSysTickHandler → SysTick_Handler` 宏。否则会递归或产生重复符号。

启动前继续调用 `SysTick_init()`；调度器启动时由 port 设置 SysTick，之后禁止再次调用 `SysTick_init()` 或修改 LOAD。正式整理时可以把启动延时换成独立硬件时基，让 SysTick 完全由内核独占。

### 5.3 明确不同环境的延时方式

| 场景               | 方式                                       |
| ------------------ | ------------------------------------------ |
| 调度器启动前初始化 | 暂时保留 `Delay_ms()`                    |
| 普通任务等待毫秒   | `vTaskDelay(pdMS_TO_TICKS(ms))`          |
| 固定周期任务       | `vTaskDelayUntil()`                      |
| 微秒硬件时序       | DWT 或独立定时器计数；不使用任务延时       |
| ISR                | 只做短操作，禁止毫秒忙等，禁止任何阻塞调用 |

`key.c` 中的 5 ms 消抖忙等要改为按周期采样。`iic.c` 的初始化有 10 ms 延时，先放到调度器启动前；以后若移入任务，改为任务等待。

当前 `Delay_us()` 用 24 位掩码处理 SysTick 差值，但 SysTick 实际按 LOAD 重载，不等于按 2^24 回绕；跨重载时计算有问题，也硬编码了 72 MHz。迁移时换成 DWT 的 CYCCNT 无符号差值计时，或经确认空闲的硬件定时器；设定时钟后按 `SystemCoreClock` 换算，并测试跨回绕。微秒忙等会被高优先级任务/中断延长，要实测 CE 脉冲和软件 I2C。

**过关条件：** 头文件和 hooks 链接通过，没有多个 SVC/PendSV/SysTick 定义。若调度后延时不返回，先检查 SysTick 包装、优先级和中断是否被长期关闭。

## 6. 第 3 关：只启动两个任务，亲眼看调度

先不要启动 ADC、TIM4 和 DMA 中断，也不要运行旧主循环。main 先只保留系统时钟、分组、SysTick、LED 初始化。为了排除外设干扰，第一轮甚至不需要串口。

下面是可独立放进 `app_rtos.c` 的最小实验；`AppRtosStart()` 的声明放进 `app_rtos.h`，从 main 调用。main 中完成初始化后调用它，再留一个错误停机循环。

```c
#include "FreeRTOS.h"
#include "task.h"

volatile uint32_t g_fast_count;
volatile uint32_t g_slow_count;

static void FastTask(void *argument)
{
    TickType_t last = xTaskGetTickCount();
    (void)argument;
    for (;;) {
        ++g_fast_count;
        vTaskDelayUntil(&last, pdMS_TO_TICKS(10));
    }
}

static void SlowTask(void *argument)
{
    (void)argument;
    for (;;) {
        ++g_slow_count;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void AppRtosStart(void)
{
    BaseType_t result;
    result = xTaskCreate(FastTask, "fast", 128, NULL, 2, NULL);
    configASSERT(result == pdPASS);
    result = xTaskCreate(SlowTask, "slow", 128, NULL, 1, NULL);
    configASSERT(result == pdPASS);
    vTaskStartScheduler();
    /* 正常情况下不返回；常见原因是 Idle/Timer 任务内存不足。 */
    AppAssertFailed("scheduler returned", 0);
}
```

1. 在调试器观察两个计数，运行约 10 秒后停止，fast 与 slow 增量应接近 10:1。
2. 用 GPIO 在任务执行点打脉冲，观察 tick 量化和调度抖动。
3. 临时去掉高优先级 FastTask 的等待，观察 SlowTask 和 Idle 被饿死，再立即恢复。
4. 创建两个同优先级、会执行一段计算的实验任务，切换 `configUSE_TIME_SLICING`，观察时间片作用；相同优先级的永久忙循环不应进入正式业务。
5. 比较 `vTaskDelay()` 的“执行时间 + 延时”与 `vTaskDelayUntil()` 的固定基准周期；若工作超过周期，后者也无法凭空补足 CPU。

任务入口不能直接 return；一次性任务要 `vTaskDelete(NULL)`。本例栈深度 128 指 128 个 32 位 word，即 512 字节，并非 128 字节。

### 调度启动流程应该能讲清楚

```text
复位向量 → SystemInit/运行库 → main
→ 硬件初始化 → 创建通信对象 → 创建任务（进入 Ready）
→ vTaskStartScheduler → 创建 Idle（及启用后的 Timer Service）
→ port 配置优先级/SysTick → SVC 恢复第一个任务
→ SysTick 推进时钟，事件唤醒任务，PendSV 执行上下文切换
```

Cortex-M3 通常用 PSP 承载任务栈、MSP 承载异常处理栈。任务调用 Delay/队列等待后进入 Blocked，让出 CPU；Ready 代表可以运行，Suspended 代表被显式挂起。提高优先级不能让等待硬件的任务更快完成。

### 第 1～3 关实施记录（2026-11-16）

第 1～3 关提交 `88f6040` 完成源码和 Keil 编译接入，**尚未上板验收**。该提交停在双任务实验阶段，不启动 ADC/TIM4/DMA、无线、按键、OLED、串口和原主循环；当前源码已继续至第 11 关。

- 第 1 关：保持 ARMCC5、64 KiB Flash / 20 KiB RAM、唯一 CM3 port 和 heap_4。增加 `User/RTOS` 分组与搜索路径，修正 usart3 路径。优先级数改为 8、堆保留 12 KiB；启用互斥量、计数信号量、malloc 失败钩子、模式 2 栈溢出检测和栈水位 API。定时器、trace、格式化统计、运行时间统计及 tickless 保持关闭。
- 第 1 关：`app_hooks.c` 的断言禁用中断并停机，保留 `g_assert_file/g_assert_line`；栈溢出另保留 `g_overflow_task/g_overflow_task_name`。错误路径不打印、不申请内存。
- 第 2 关：main 更新 `SystemCoreClock`，早期统一配置 Group_4；DMA1_Channel1 预置抢占优先级 6、子优先级 0，**本实验保持通道禁用**。第 4 关须先创建队列/任务，再清 pending、启用 DMA NVIC 并启动采样。
- 第 2 关：唯一 SysTick 包装继续递增 1 kHz 毫秒计数，调度器启动后（包括挂起状态）调用内核 tick；SVC/PendSV 由 port 提供。启动后不得再次调用 `SysTick_init()`。`Delay_ms()` 只供调度前初始化，任务使用 RTOS 等待；`Delay_us()` 使用按 `SystemCoreClock` 换算的 DWT 无符号差值，分段限制乘法及等待区间，不清零与无线驱动共用的 CYCCNT。按键改为非阻塞的 10 ms 稳定时间消抖，后续由 KeyTask 周期调用。
- 第 3 关：`app_rtos.c` 创建任务、检查返回值并启动调度器，异常返回进入断言。`app_tasks.c` 的 fast（优先级 2）每 10 ms 用 `vTaskDelayUntil()` 计数，slow（优先级 1）每 100 ms 用 `vTaskDelay()` 计数。每个栈深度均为 128 word（512 字节），句柄为 `g_fast_task/g_slow_task`。

**软件验证：** 本机 ARMCC 5.06 update 6 完整 Rebuild：0 错误、1 警告。唯一警告为原有 `nrf24l01.c:130` 字符串的 `#870-D invalid multibyte character sequence`，本轮未修改该驱动。Code=7700、RO-data=340、RW-data=224、ZI-data=13600 字节。链接 RAM 合计 13824 字节（含 12 KiB RTOS 堆），距离 20 KiB 边界余 6656 字节；这不是动态堆或任务栈水位实测。map 确认唯一 SVC/PendSV 来自 port、SysTick 来自 it.c 并引用内核 tick，两个任务均已链接。日志及 map 位于被忽略的 `Project/Objects/stage1-3-rebuild.log`、`Project/Listings/remote.map`，不提交构建产物。

| 待执行硬件验收 | 操作和预期 |
| --- | --- |
| 双任务调度 | 下载后运行约 10 秒，查看 `g_fast_count/g_slow_count` 区间增量，预期约 1000/100、比例约 10:1；未实测 |
| tick 交接 | 调度前 `Delay_ms()` 正常返回；调度后内核 tick 和毫秒计数递增，两个任务持续唤醒；未实测 |
| NVIC | AIRCR 的 PRIGROUP=3（标准库 Group_4），DMA 优先级为 0x60 且通道禁用，SysTick/PendSV 为 0xF0；未实测 |
| 微秒延时 | GPIO 包围 `Delay_us()` 测常规及 CYCCNT 跨回绕延时；恢复无线/I2C 时复测 CE 和总线时序；未实测 |
| 内存及异常 | 检查任务栈水位和最小空闲堆，在独立实验中缩小堆触发 malloc 停机并查看断言现场；未实测 |
| 调度原理 | 临时移除 fast 等待观察饥饿；临时以同优先级计算任务比较时间片开关，结束后恢复本轮等待及配置；未实测 |

## 7. 第 4 关：DMA 中断下放业务，练习消息队列

**前置条件：** 两任务实验稳定，前置驱动问题修复，DMA 优先级已改为 6。

第一版直接让 RadioTask 等待 ADC 队列，在该任务中连续完成换算、配对、组包、发送。先不拆成多个高频任务，避免为了学习引入不必要的切换。

### 7.1 定义值类型消息

建议放入 `app_rtos.h`；各消息显式包含输入或状态，不让消费者直接读生产者全局变量。

```c
#include "FreeRTOS.h"
#include "queue.h"

typedef struct {
    uint16_t adc[4];
    TickType_t tick;
} AdcFrame;

typedef struct {
    uint8_t left;
    uint8_t right;
} KeyState;

typedef struct {
    uint8_t pair_step;
    uint8_t online;
    uint8_t unlocked;
    uint8_t low_battery;
    uint32_t tx_ok;
    uint32_t tx_fail;
} UiSnapshot;

extern QueueHandle_t g_adc_queue;
```

在采样启动前创建 `g_adc_queue = xQueueCreate(1, sizeof(AdcFrame))` 并检查非 NULL。当前源码按野火教程在启动任务 `AppTaskCreate` 中创建队列和业务任务，创建期间用临界区防止业务任务提前执行。按键、UI 也各自创建长度为 1 的值拷贝队列。队列复制结构体本身；如果消息是指针，它只复制地址，不接管对象生命期。

### 7.2 替换原 DMA ISR，而不是再写一份

从 `User/App/sendpacket.c` 的 ISR 中移走换算、组包、无线和 LED 业务。可以将唯一 ISR 移到 it.c，但旧定义必须删除。

```c
#include "adc.h"
#include "app_rtos.h"

void DMA1_Channel1_IRQHandler(void)
{
    BaseType_t higher = pdFALSE;
    AdcFrame frame;
    unsigned int i;
    if (DMA_GetITStatus(DMA1_IT_TC1) != RESET) {
        DMA_ClearITPendingBit(DMA1_IT_TC1);
        for (i = 0; i < 4; ++i) {
            frame.adc[i] = ADC_value[i];
        }
        frame.tick = xTaskGetTickCountFromISR();
        xQueueOverwriteFromISR(g_adc_queue, &frame, &higher);
        portYIELD_FROM_ISR(higher);
    }
}
```

`xQueueOverwriteFromISR()` 只用于长度为 1 的队列。四通道在 DMA 完成后复制，不把 DMA 缓冲区地址传给任务，防止消费者读到后来覆盖的数据。此方案依赖 ISR 在下一轮 20 ms 采样开始前完成；RTOS 临界区不能停止 DMA。若长时间屏蔽中断仍可能产生混合帧，进阶时用更大循环缓冲区的半传输/全传输分区，并验证处理期限。

采样队列保留最新帧，过载时会覆盖旧帧，这是遥控输入的显式策略。若实验目标是“每帧都处理”，改用多元素队列和 `xQueueSendFromISR()`，并统计 pdFAIL；不能让 ISR 等待空间。使用序号或采样计数记录漏帧，不用队列长度推断总丢帧。

### 7.3 RadioTask 的每轮处理顺序

以下为迁移算法，`PublishUiSnapshot()` 等名称是待实现接口，不是仓库已有函数：

```text
阻塞接收 AdcFrame，超时阈值先设为 100 ms
  收到：检查样本年龄；消费最新按键状态
      → analyze_packet(frame.adc)
      → WaitPairing()
      → 按当前 pair 状态初始化并组包
      → 调用已有无线发送（必须先加超时）
      → 校验 ACK，更新最近合法 ACK 时间
      → 发布 UiSnapshot
  超时：记录采样故障并发布错误状态，不重复无限发送旧油门值
```

`sendpacket.h` 当前没有声明 `analyze_packet()` 和 `data_exchange()`，从新任务文件调用时要补充正确函数原型。主循环中的 `WaitPairing()`、`key_info()`、OLED 更新全部从原入口移除，防止多处并发执行。

启动顺序改成：初始化外设但不启动 TIM4 → 创建队列/任务 → 启动调度器 → RadioTask 首次执行时清 DMA 标志、打开 DMA NVIC、启动 TIM4。当前 `timing_trigger_init()` 内部就会 ENABLE TIM4，故应移到 RadioTask 启动段，或拆为 Init/Start 两个函数。不要让 ISR 在队列/句柄创建前调用 RTOS。

**过关条件：** DMA ISR 只做清标志、复制、唤醒；无线慢/掉线时系统仍可调度；正常采样约 50 Hz，RadioTask 等待时为 Blocked。故意让 RadioTask 延时 50 ms，能观察丢帧计数增加而不是积压过期控制帧。

### 第 4 关实施记录（2026-11-16）

本关完成源码实现和编译，**第 3 关双任务比例及本关采样、无线行为均未上板实测**。继续采用原有协议、ADC 四通道和 TIM4 20 ms 定时配置，不把预期频率当作实测结果。新增或修改的关键流程增加通俗中文注释。

当前执行链路：

```text
main：初始化基础硬件、无线、按键、ADC/DMA，配置但不启动 TIM4
  → main 创建 AppTaskCreate 启动任务，启动调度器
  → AppTaskCreate：进入临界区，创建三个长度 1 的队列、RadioTask、慢计数任务
  → 退出临界区，允许业务任务运行；启动任务删除自己
  → RadioTask：清 DMA 标志和 NVIC pending，启用 DMA IRQ，启动 TIM4
  → TIM4 触发 ADC → DMA 搬到 ADC_value[4]
  → DMA ISR：清完成标志，复制四路值/时间戳/序号，覆盖采样队列，唤醒任务
  → RadioTask：阻塞取帧 → 检查年龄 → 按键 → 换算 → 配对 → 组包/收发 → 发布 UI 快照
```

- 唯一 DMA ISR 移至 `User/System/stm32f10x_it.c`，原 `sendpacket.c` 的中断业务及全局发送数组删除。发送数组改为 RadioTask 的局部变量，队列复制完整 `AdcFrame`，不传 DMA 缓冲区指针。
- `timing_trigger_init()` 只配置；`timing_trigger_start()` 在任务中装载定时参数、清标志并启动。DMA 优先级仍为 6/0，队列和调度器就绪前保持 NVIC 通道关闭。
- RadioTask 优先级 4、栈深度 384 word（1536 字节）；保留 SlowTask 优先级 1、栈深度 128 word，每 100 ms 增加 `g_slow_count`。第 3 关 FastTask 被真实采样链路替代。
- 采样队列覆盖旧帧；序号差统计被覆盖的帧数。100 ms 未收到消息时只记录故障，不发送旧油门；收到的样本年龄达到 100 ms 也丢弃。`g_adc_max_age_ticks` 测的是 ISR 入队到任务取帧的最大年龄，不包含无线发送耗时，也不是硬件采样瞬间到发包的端到端测量。
- 第 4 关时临时由 RadioTask 调用非阻塞 `key_info()` 并操作 LED；当前第 5 关已分离 KeyTask/UiTask。按键队列已创建并预留接收入口，当前没有独立生产者；UI 队列每轮发布完整快照，当前没有 OLED 消费任务，因此本关不初始化或刷新 OLED。无线寄存器、配对状态、协议组包、ACK 解析在调度后均只由 RadioTask 使用。
- IRQ 等待继续使用第 0 关有界轮询；移出中断后不会长期阻挡 tick，但轮询期间仍占用 RadioTask 的 CPU。EXTI 阻塞等待和任务通知分别留到第 6/9 关，不能据此声称已经实现异步无线收发。
- 合入当前远程分支的学习注释；按键冲突采用非阻塞消抖并保留单击/连续报告语义，没有恢复任务中的毫秒忙等。

**软件验证：** ARMCC 5.06 update 6 全量 Rebuild：**0 错误、1 警告**。Code=14372、RO-data=340、RW-data=280、ZI-data=13616 字节；链接 RAM 共 13896 / 20480 字节，余 6584 字节（不是 RTOS 堆或任务栈水位实测）。唯一既有警告为 `nrf24l01.c:130` 字符串编码。map 核对 DMA 向量只引用 it.c 的 ISR，该 ISR 仅依赖 DMA 标志、内核 tick、队列和采样数据，不调用组包/无线驱动。构建日志为被忽略的 `Project/Objects/stage4-rebuild.log`，map 为 `Project/Listings/remote.map`。

| 调试器变量或操作 | 预期与用途（全部待上板） |
| --- | --- |
| `g_adc_sample_count` | 正常每秒约增加 50，代表 DMA ISR 发布的帧数；不等同于中断长期屏蔽时的真实硬件采样总数 |
| `g_adc_received_count`、`g_last_adc_frame` | 查看任务收到多少帧，以及最近一帧四路原始 ADC、tick 和序号 |
| `g_adc_dropped_count` | 正常轻载应较少；将 `g_radio_test_delay_ms` 暂设 50 时应增加，队列不积压旧输入；实验后恢复 0 |
| `g_adc_stale_count`、`g_adc_max_age_ticks` | 查看过期样本次数与最大取帧年龄，当前 1 tick = 1 ms |
| 暂停 TIM4 | 约 100 ms 后 `g_adc_timeout_count` 增长，停止发送旧控制帧，`g_slow_count` 仍增长；恢复 TIM4 后应重新取新帧 |
| 断开飞机/开机无 NRF | 失败或超时计数增加，慢计数任务继续；模块缺失仍沿用三次自检后继续、重新接入建议复位的策略 |
| `g_radio_task` / `g_slow_task` | 检查任务状态与栈水位：RadioTask 等队列时应为 Blocked；记录压力场景最小栈/堆，不能用链接 RAM 余量代替 |
| GPIO 包围 DMA ISR | 实测 ISR 用时、20 ms 节拍和最坏延迟；该复制方案依赖 ISR 在下一轮 DMA 改写前完成，未实测不能保证无混合帧 |

### 与野火教程对齐的启动写法（2026-11-16）

当前源码改为 `main → BSP_Init → 创建 AppTaskCreate → 启动调度器`。启动任务统一创建队列和业务任务，先退出临界区，再调用 `vTaskDelete(NULL)` 删除自己。任务入口正确声明为 `void AppTaskCreate(void *pvParameters)`，不使用类型转换掩盖无参数函数与任务入口类型不一致的问题。创建 API 按教程使用逐项参数和中文注释，最后一个参数解释为“接收任务句柄的地址”。第 3 关的 `AppRtosStart()` 代码保留为历史最小实验，当前入口以 `User/System/main.c`、`User/RTOS/app_rtos.c` 为准。

启动任务优先级为 1、栈深度为 512 word（2048 字节），只执行一次，删除后由 Idle 回收栈与 TCB；开机创建期间会暂时占用额外 RTOS 堆。临界区内只创建少量内核对象，不做打印、延时或硬件等待。RadioTask 仍在所有队列就绪后才启用 DMA 中断并启动 TIM4。

本次 ARMCC 5.06 update 6 完整 Rebuild：0 错误、1 个原有 NRF 字符串编码警告。Code=14744、RO-data=340、RW-data=284、ZI-data=13612 字节，链接 RAM 合计仍为 13896 字节；动态任务堆占用须上板测量。日志为被忽略的 `Project/Objects/tutorial-style-rebuild.log`。尚未上板检查启动任务退出、Idle 回收和采样行为。

## 8. 第 5 关：按键和 UI 任务，练习任务管理

本关源码已于 2026-12-05 实施并完成编译和 ARM 函数仿真检查；实机验收待完成。以下步骤保留为学习顺序，具体入口及验证记录见本节末尾。

### 8.1 KeyTask

1. 每 10 ms 用 `vTaskDelayUntil()` 读两路 GPIO。
2. 每个按键独立记录候选电平和连续稳定次数，例如连续 3 次相同才更新稳定值，形成约 30 ms 的实验消抖时间。
3. 将稳定按下状态映射成原协议的左 `0xE1`、右 `0xC8`；两个按键同时按下时分别保留状态。
4. 变化时覆写 KeyState 队列。RadioTask 在每帧处理前非阻塞接收最新值；没收到时保留上次稳定值。

这避免了原 `key_info()` 单键优先和某些切换情况下另一键字段未及时清理的问题。状态队列适合持续按下；若扩展“每次按下都触发一次动作”，另用事件队列保存边沿，队列满时必须计数并定义策略。

### 8.2 UiTask

1. 从状态队列接收完整 UiSnapshot，在本地保存最近状态。
2. 最多每 100 ms 刷新，只有内容变化时清屏/重画。
3. 改写 `OledDisplayPairStatus()`、`DisplayPlaneInfo()`，让它们消费快照，不再直接读取 RadioTask 正在更新的 `pair`、静态 `rxPacket`。
4. LED 也统一在 UiTask 设置；移除 RadioTask 和 ISR 中的 LED 操作。
5. 实测一次整屏软件 I2C 刷新耗时。允许 RadioTask 抢占 UI，不要为了屏幕“流畅”全程关中断。

### 8.3 用可丢弃的实验任务练管理接口

创建一个额外计数任务，保存 TaskHandle_t，练习 `vTaskSuspend()`、`vTaskResume()`、`vTaskPrioritySet()`、`uxTaskPriorityGet()`、`eTaskGetState()`，结束时删除。观察 Running/Ready/Blocked/Suspended 的区别。

不要挂起持有互斥量的任务，不用 suspend/resume 当可靠事件通信：resume 发生得早会丢失唤醒。正式 RadioTask 用队列或通知等待。删除任务前要自行归还应用资源，内核不会自动释放它持有的互斥量或应用缓冲区；自删任务的 TCB/栈由 Idle 回收。

**过关条件：** OLED 刷新、长按/双键、无线丢包同时发生时采样链路仍按期运行；调试器能看到等待中的任务，而不是所有任务一直 Ready。

### 第 5 关实施记录（2026-12-05）

**当前执行链路：** `BSP_Init` 完成按键和 OLED 初始化（OLED 含毫秒启动延时，在调度前执行）；启动任务创建全部队列及 RadioTask、KeyTask、UiTask、SlowTask 后退出。运行期间 KeyTask 独占按键 GPIO 扫描，RadioTask 独占协议、配对、ACK 和无线外设，UiTask 独占 OLED/LED。原 `KeyScan()` / `key_info()` 保留为旧接口，当前任务链路不再调用。

- KeyTask：优先级 3，栈深度 192 word；用 `vTaskDelayUntil()` 每 10 ms 扫描，两键分别连续三次相同采样才更新稳定值（正常节拍下从首次采到新电平到确认约 20 ms，实际按下到确认约 20～30 ms，受调度延迟影响）。首次发布零状态，之后仅在稳定状态变化时覆写长度 1 的队列；双键同时按住可同时保留 `0xE1` 和 `0xC8`。RadioTask 不再扫描按键，只读取最新副本，无新消息时保留旧的稳定键值。
- UiTask：优先级 2，栈深度 384 word；每轮非阻塞读取最新完整快照，绘制结束后至少等待 100 ms，避免慢绘制后追赶节拍、连续刷屏。只比较配对、在线、锁定、低电量和采样故障字段；收发累计数和 LED 状态变化不触发整屏重画。首次或显示字段变化时由 UiTask 清屏，`OledDisplayPairStatus(const UiSnapshot *)` 和私有 `DisplayPlaneInfo()` 仅画快照内容，恢复/清除低电量时不会残留旧文字。ACK 超时失效仍由 RadioTask 的 `NrfGetAckState()` 处理。
- LED：采样故障时常亮黄色；有效在线且最近一次发送成功时为绿色；其他情况约每 500 ms 黄灯亮/灭。RadioTask 已移除全部 LED 调用。UiSnapshot 新增 `tx_success`，因此 LED 可以识别最近一次发送结果，不从累计计数推测。若 UI 连续 200 ms 没收到新快照，本地显示 `ADC TIMEOUT` 并亮黄灯；这个提示也覆盖无线任务停止发布的情况，不单独证明 ADC 硬件故障。
- 诊断：`g_key_scan_count` 正常约每秒增加 100；`g_ui_draw_count` 在屏幕状态稳定时不再增长；`g_ui_max_draw_cycles` 记录清屏加绘制的最大 DWT 周期差。周期计数由启动时的 `SysTick_init()` 开启，新增 `GetCycleCount()` 只读计数，不清零。换算毫秒为 `cycles * 1000 / SystemCoreClock`，结果包含中断和高优先级任务抢占时间，不能当作 OLED 独占 CPU 用时。

**任务管理实验：** 复用只计数和延时的 SlowTask，不对无线任务做挂起/删除实验。在 Keil Watch 中修改 `g_slow_test_command`，KeyTask 通常在下一轮扫描执行一次并清零；查看 `g_slow_count`、`g_slow_test_state`、`g_slow_test_priority`。后两个值是命令执行后的观察值，不会自动实时刷新。

| 写入值 | 命令 | 预期观察 |
| --- | --- | --- |
| 1 | `SLOW_TEST_SUSPEND` | 慢计数停止，状态为 `eSuspended`；按键和采样继续 |
| 2 | `SLOW_TEST_RESUME` | 慢计数恢复，命令后状态可能为 Ready 或 Blocked |
| 3 | `SLOW_TEST_PRIORITY_HIGH` | 慢任务优先级改为 3，仍低于 RadioTask，计数任务仍定期阻塞 |
| 4 | `SLOW_TEST_PRIORITY_NORMAL` | 慢任务优先级恢复 1 |
| 5 | `SLOW_TEST_QUERY` | 调用 `eTaskGetState()` 和 `uxTaskPriorityGet()` 更新诊断值 |
| 6 | `SLOW_TEST_DELETE` | 删除慢任务，句柄置 NULL，诊断状态记为 `eDeleted`；再次发命令不调用任务 API，复位后恢复任务 |

不要通过试验把正式任务的阻塞通信换成 suspend/resume。此慢任务不持有应用资源，允许删除；本实验的删除目标不是当前任务。启动任务仍为自删任务，其栈和 TCB 需由 Idle 回收。

**软件验证：** ARMCC 5.06 update 6 全量 Rebuild：**0 错误、2 个既有警告**（`stm32f10x_it.c` 末尾无换行、`nrf24l01.c:130` 字符串编码），修改文件无新增警告。Code=18036、RO-data=4364、RW-data=312、ZI-data=13616 字节；链接 RAM 为 13928 / 20480 字节，余 6552 字节，含 12 KiB RTOS 堆；Flash 中代码及只读数据增加主要包括接回 OLED 字库。动态堆余量与栈水位尚未实测。构建日志：被忽略的 `Project/Objects/stage5-rebuild.log`，map：`Project/Listings/remote.map`。

新增 `tests/test_stage5_emulation.py`，通过 Unicorn 运行当前 `remote.axf` 中的实际 ARM 函数，替换硬件访问和内核调用，4 项用例全部通过：按键抖动/双键/独立松开及长时间稳定状态、显示字段与计数的刷新判定、UI 快照超时及恢复、任务管理命令和删除后禁止再调用 API。它不运行完整调度器，也不模拟 I2C/NRF 电气时序，不能替代上板验收。

复现时先 Rebuild，再在 `Remote/` 下执行（依赖放入已忽略的构建目录）：

```powershell
python -m pip install --target Project/Objects/stage5-testdeps unicorn==1.0.3 pyelftools==0.33
python tests/test_stage5_emulation.py
```

**待上板验收：**

1. 下载后观察断开飞机时慢计数、按键扫描计数持续增长；`g_key_task` / `g_ui_task` 有效，未触发 malloc/栈溢出钩子。记录 Radio/Key/UI/Slow 栈水位、`xPortGetFreeHeapSize()` 和最低空闲堆，不能用链接 RAM 余量替代。
2. 分别短按、长按、双键同按及逐个松开，检查实际发包第 6、7 字节匹配稳定键值；原始抖动不应导致瞬时残留另一个键。
3. 覆盖未配对、配对中、配对完成、锁定/解锁、低电量出现/解除、断联/恢复；屏幕状态不变时绘制计数应停止增加，RadioTask 和 ADC 计数继续前进。
4. 在无动力的台架环境暂停 TIM4，确认 RadioTask 采样超时计数增加、OLED 提示和黄灯出现，恢复 TIM4 后能够恢复；再用慢任务管理命令验证挂起、恢复、改优先级、查询和删除。
5. 记录 `g_ui_max_draw_cycles` 的换算时间；同时观察 ADC 最大样本年龄、覆盖计数和四任务栈水位。需要独立的 I2C 刷新耗时和采样节拍时用 GPIO/逻辑分析仪测量，不全程关中断。未完成这些验收前不宣称第 5 关已经上板通过。

## 9. 第 6 关：信号量、互斥量，亲手观察优先级继承

本关已完成源码实现和本机检查。以下为学习步骤；最终实现与验证边界见第 14 节末尾，调试操作集中在 [FreeRTOS实验与验收.md](FreeRTOS实验与验收.md)。

### 9.1 二值信号量：先完成一次无线 IRQ 实验

在改用任务通知前，用二值信号量练习“中断完成 → 任务继续”：

1. 创建 `g_radio_done = xSemaphoreCreateBinary()` 并检查句柄；新创建时为空。
2. NRF IRQ 是 PB0，当前仅配为上拉输入。开启 AFIO 时钟，将 PB0 映射到 EXTI_Line0，配置下降沿并清 pending；在 NVIC 中启用 EXTI0、优先级 6。
3. 把 `NRF24L01_TxPacket()` 拆成“启动发送”和“读取结果/ACK/清硬件状态”。移除内部无限轮询。
4. EXTI0 ISR 只清 EXTI pending，调用 `xSemaphoreGiveFromISR()`，并根据 higher 执行 `portYIELD_FROM_ISR()`；不要在 ISR 读 SPI。
5. RadioTask 启动发送后 `xSemaphoreTake(g_radio_done, timeout)`。成功后读 STATUS 和 FIFO；超时后清硬件状态并恢复无线链路。

NRF IRQ 为低有效，清 EXTI pending 不会解除模块 IRQ。任务必须正确处理 TX_DS/MAX_RT/RX_DR 并清模块状态，确保 IRQ 回高。启动新发送前清旧状态、排空旧信号；发送完成可能早于 Take，这时信号量仍能保存这一次完成。二值信号量会合并多次 Give，不会累计每个边沿。

### 9.2 计数信号量：把“可用名额”做成实验

用 `xSemaphoreCreateCounting(4, 4)` 表示 4 个可用日志缓冲块。生产者 Take 一个名额后取空闲块，填数据并排队；LogTask 发完后把块索引放回空闲索引队列，再 Give。信号量只表示数量，具体块索引必须由队列/池管理，不能只减计数就假定知道是哪块。

故意让串口消费变慢，观察名额耗尽；生产者选择短超时或丢弃并计数，不拖住 RadioTask。完成练习后，若一个空闲队列已足够管理名额，可以移除重复的计数机制。

### 9.3 互斥量：保护完整日志输出

先用互斥量保护一整条 printf，而非保护单个字符：

```c
/* g_uart_mutex 在调度前由 xSemaphoreCreateMutex() 创建并检查。 */
if (xSemaphoreTake(g_uart_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
    printf("radio timeout\r\n");
    xSemaphoreGive(g_uart_mutex);
} else {
    /* 日志丢弃计数 +1，不影响实时控制。 */
}
```

这只串行化输出，还要避免不同任务同时使用不具备线程安全保证的 C 库状态。最终改成任务提交定长日志消息，由 LogTask 独占格式化/发送，更容易控制时延。不要在 ISR 或断言 hooks 中使用此互斥量。

在独立实验中：低优先级任务持锁后做有限计算，中优先级任务持续计算，高优先级任务请求该锁；比较用二值信号量作锁与真正 mutex 的差异。mutex 支持优先级继承，可缓解优先级反转，二值信号量不提供。实验结束恢复所有阻塞点，避免中优先级永久忙循环。

不要把整次无线等待或一整屏 OLED 刷新包进全局临界区。只有同一任务拥有的 mutex 才由它释放；mutex 不能在 ISR 使用。递归 mutex 仅在明确存在同任务嵌套获取需求时启用，并配套使用 Recursive API、成对释放；本项目初期重构调用层次即可。

**过关条件：** IRQ 先到、后到、不到三种情况均可结束一次发送；日志压力不会卡住控制链路；能说明信号量和互斥量用途差异。

## 10. 第 7 关：事件组表达系统状态

本关已完成源码实现和本机检查。以下为学习步骤；最终实现与验证边界见第 14 节末尾，调试操作集中在 [FreeRTOS实验与验收.md](FreeRTOS实验与验收.md)。

创建 `g_system_events = xEventGroupCreate()`，并检查创建结果。使用低位，例如：

```c
#define EVT_RADIO_READY  (1UL << 0)
#define EVT_PAIRED       (1UL << 1)
#define EVT_LINK_ONLINE  (1UL << 2)
#define EVT_ADC_FAULT    (1UL << 3)
```

1. RadioTask 初始化无线成功后 Set READY，恢复失败时 Clear READY。
2. 完成原有配对流程时 Set PAIRED；重新配对时 Clear。原代码 DONE 只说明本地切换完成，不等于收到了飞机确认，不要给它额外保证。
3. 收到合法 ACK 时更新最近 ACK 时刻并 Set ONLINE；超过实验阈值后 Clear。
4. MonitorTask 用 `xEventGroupWaitBits()` 等待 `READY | PAIRED`，`clearOnExit=pdFALSE`、`waitForAll=pdTRUE`；用返回值与掩码比较，区分成功与超时。

事件组适合“状态是否成立”，不适合保存每一个按键边沿，也不适合传输 ADC 数据。V9、32 位 tick 下用户可用位为低 24 位，最高 8 位保留；本例只用四位。

`xEventGroupSetBitsFromISR()` 会把处理延后到 Timer Service，依赖软件定时器和 `INCLUDE_xTimerPendFunctionCall=1`，并可能因为命令队列满而失败。这里直接让 ISR 唤醒 RadioTask，由任务更新事件组，降低中断复杂度。

**过关条件：** 关飞机后 ONLINE 清除，重新收到合法 ACK 才恢复；PAIRED 与 ONLINE 的生命周期能分别解释。状态事件不要设置成读取后自动清除，避免多个观察者互相干扰。

## 11. 第 8 关：软件定时器做维护动作

本关已完成源码实现和本机检查。以下为学习步骤；最终实现与验证边界见第 14 节末尾，调试操作集中在 [FreeRTOS实验与验收.md](FreeRTOS实验与验收.md)。

先保证前面的任务稳定，再替换配置：

```c
#define configUSE_TIMERS               1
#define configTIMER_TASK_PRIORITY      2
#define configTIMER_QUEUE_LENGTH       10
#define configTIMER_TASK_STACK_DEPTH   256
```

1. 用 `xTimerCreate()` 创建 1000 ms 自动重装定时器，检查非 NULL。
2. 回调只给 MonitorTask 发通知或向维护队列投递轻量消息，发送等待时间为 0。
3. 调用 `xTimerStart()` 并检查 pdPASS。pdPASS 表示命令成功入队，不表示回调已经执行。
4. 再创建一次性“配对提示超时”定时器；触发后只发送提示事件，RadioTask 决定是否转状态，避免回调直接改无线寄存器。
5. 练习 Stop、Reset、ChangePeriod，分别观察一次性和自动重装的行为。

所有回调在同一个 Timer Service 任务中执行，不能 Delay、长时间 printf、刷 OLED 或阻塞等待队列/锁。回调太慢会拖延其他定时器和内核延后事件处理。

连接超时建议由 RadioTask 根据 `now - last_valid_ack` 的无符号 tick 差判断，例如先实验 200 ms。不要每个包都 Reset 一个软件定时器造成大量命令；20 ms ADC 触发继续由 TIM4 完成，软件定时器不替代精确硬件采样。

**过关条件：** 定时事件可停止/恢复；故意放慢维护处理后，定时器回调仍短小；Timer Service 的内存分配和栈水位也纳入检查。

## 12. 第 9 关：任务通知替换单接收者的信号量

本关已完成源码实现和本机检查。以下为学习步骤；最终实现与验证边界见第 14 节末尾，调试操作集中在 [FreeRTOS实验与验收.md](FreeRTOS实验与验收.md)。

现在把第 6 关 NRF 完成信号量替换为任务通知，比较 RAM 和代码复杂度。保留 ADC 队列：队列携带样本，通知只负责唤醒。

```c
/* EXTI0_IRQHandler 片段；需包含 FreeRTOS.h、task.h 和外设头文件。
 * g_radio_task 必须在启用中断前已创建成功。 */
BaseType_t higher = pdFALSE;
if (EXTI_GetITStatus(EXTI_Line0) != RESET) {
    EXTI_ClearITPendingBit(EXTI_Line0);
    vTaskNotifyGiveFromISR(g_radio_task, &higher);
    portYIELD_FROM_ISR(higher);
}
```

RadioTask 的发送过程如下：

```text
结束上一事务并清硬件旧状态，确保 IRQ 回高
→ 非阻塞清除旧通知计数 ulTaskNotifyTake(pdTRUE, 0)
→ 启动新事务
→ ulTaskNotifyTake(pdTRUE, timeout)
→ 若为 0，执行超时恢复；否则读取 STATUS 验证真实结果
```

“清旧通知”必须发生在启动发送之前；启动后再清可能吃掉本次已经到达的完成事件。完成通知不是 TX 成功证明：MAX_RT、RX_DR 等也能使 IRQ 变低，必须读硬件状态。

`pdTRUE` 返回后清整个通知计数；`pdFALSE` 每次减 1，可用于计数事件。通知不传递大结构体，只携带一个 32 位值/计数；V9 每任务只有一个通知槽，不要把 ADC 完成、无线 IRQ、维护命令都混用同一计数。如果使用 `eSetBits` 多事件，需要统一采用 `xTaskNotifyWait()` 的位协议，不与计数式 Take 混用。

若以后改成异步状态机、允许多个未完成无线事务，还要引入事务序号和明确的迟到 IRQ 处理，不能靠一个通知数区分所有事务。

**过关条件：** 抢在任务开始等待前发生 IRQ 也能被接收；连续超时和恢复后没有旧通知让下一次发送“瞬间成功”。

## 13. 第 10 关：内存管理和静态对象

本关已完成源码实现和本机检查。以下为学习步骤；最终实现与验证边界见第 14 节末尾，调试操作集中在 [FreeRTOS实验与验收.md](FreeRTOS实验与验收.md)。

### 13.1 先测量，再调整

在 MonitorTask 每秒记录：

```c
size_t free_now = xPortGetFreeHeapSize();
size_t free_min = xPortGetMinimumEverFreeHeapSize();
UBaseType_t radio_words = uxTaskGetStackHighWaterMark(g_radio_task);
```

水位是历史最小剩余栈，单位为 word，乘 `sizeof(StackType_t)` 转字节。分别覆盖配对、正常发送、断线、屏幕整刷、日志突发和错误恢复；只测空闲页面没有意义。

RAM 预算按下面关系核算 map：

```text
20 KiB = 全局/静态数据（其中含 heap_4 的 12 KiB 数组）
       + 启动文件中的 MSP 栈/运行库堆 + 其他链接区 + 余量

12 KiB RTOS 堆内部 = 动态任务栈 + TCB + 队列/信号量/事件/定时器
                 + 分配开销 + 空闲余量
```

不要把动态任务栈在 20 KiB 总账中重复计算；也不要把静态任务栈误算进 RTOS 动态堆。用 map 分别确认启动文件的 Stack_Size、Heap_Size；C 库 malloc 堆与 `pvPortMalloc()` 的 heap_4 并不是同一个分配器。

heap_4 支持释放和相邻空闲块合并，但仍可能有碎片；总空闲不等于最大可分配连续块。V9 本地接口已有 GetFreeHeapSize 和 GetMinimumEverFreeHeapSize，不要直接使用新版 `vPortGetHeapStats()`。

### 13.2 动态转静态练习

1. 开启 `configSUPPORT_STATIC_ALLOCATION=1`，先保留动态分配用于对照。
2. 用 `StaticTask_t` 和 `StackType_t[]` 为 KeyTask 提供固定存储，改用 `xTaskCreateStatic()`。
3. 用 `StaticQueue_t` 和消息存储数组改造一个长度 1 的队列，调用 `xQueueCreateStatic()`；缓冲区大小为队列长度乘消息大小。
4. 所有这些存储使用文件作用域 static，不能放在创建函数的局部自动数组里。
5. 实现内核必需的 `vApplicationGetIdleTaskMemory()`；已开启 timers 时还要实现 `vApplicationGetTimerTaskMemory()`，具体签名与本地 `tasks.c`、`timers.c` 声明一致。
6. 观察自由堆变化，同时查看 map：静态化使内存归属更清晰，但不意味着总 RAM 自动减少。

Idle 静态内存回调示例；Timer 回调同样返回独立 TCB、栈数组和 `configTIMER_TASK_STACK_DEPTH`：

```c
void vApplicationGetIdleTaskMemory(StaticTask_t **tcb,
                                   StackType_t **stack,
                                   uint32_t *depth)
{
    static StaticTask_t idle_tcb;
    static StackType_t idle_stack[configMINIMAL_STACK_SIZE];
    *tcb = &idle_tcb;
    *stack = idle_stack;
    *depth = configMINIMAL_STACK_SIZE;
}
```

每个创建 API 都要检查失败；不要把带副作用的创建调用直接塞进将来可能被关闭的断言宏。练习在单独任务中申请、释放不同大小块，观察最低空闲记录；不在 ISR 分配，也不每 20 ms 创建/删除任务。若使用池，明确分配、排队、消费和归还的所有权。

**过关条件：** 所有任务都有压力场景水位记录，所有对象有失败处理，长时间循环运行没有持续内存减少。栈安全余量应根据最坏路径测量决定，而非套固定百分比。

## 14. 第 11 关：中断、临界区和 CPU 使用率

本关已完成源码实现和本机检查。以下为学习步骤；最终实现与验证边界见第 14 节末尾，调试操作集中在 [FreeRTOS实验与验收.md](FreeRTOS实验与验收.md)。

### 14.1 区分三种保护方式

| 方式                                         | 保护范围与限制                                                                               |
| -------------------------------------------- | -------------------------------------------------------------------------------------------- |
| mutex                                        | 任务间共享资源，可阻塞并提供优先级继承；ISR 不可用                                           |
| `taskENTER_CRITICAL()` / EXIT              | CM3 port 使用 BASEPRI 屏蔽一部分中断；极短、不阻塞，不会停止 DMA，也不屏蔽 0～4 高紧急度 ISR |
| `vTaskSuspendAll()` / `xTaskResumeAll()` | 暂停任务调度，中断仍可运行；不是保护任务与 ISR 共享变量的锁                                  |

ISR 内如确实需要保护，使用本移植层的 ISR 中断屏蔽/恢复接口，保存并恢复原屏蔽状态；不要从 ISR 调用普通任务临界区和等待函数。

给 DMA ISR 入口/出口各翻转一次空闲 GPIO，用逻辑分析仪同时测 ADC 节拍和无线发送时间。检查最坏路径，不只看平均值；临时关闭日志/OLED 对比，定位干扰来源。

### 14.2 开启任务运行时间统计

现有 FreeRTOSConfig.h 把 `configUSE_TRACE_FACILITY==1` 与 `trcRecorder.h` 绑定。仓库未见完整 recorder 依赖，开启内核统计前先移除这段强制包含，或改成独立的 `APP_USE_TRACEALYZER` 开关。内核 trace facility 本身不要求安装 Tracealyzer。

```c
#define configUSE_TRACE_FACILITY             1
#define configGENERATE_RUN_TIME_STATS        1
#define configUSE_STATS_FORMATTING_FUNCTIONS 0

void AppRunTimeTimerInit(void);
unsigned long AppRunTimeCounter(void);
#define portCONFIGURE_TIMER_FOR_RUN_TIME_STATS() AppRunTimeTimerInit()
#define portGET_RUN_TIME_COUNTER_VALUE()         AppRunTimeCounter()
```

`AppRunTimeTimerInit/Counter` 是需要新增的接口，不是现有函数。推荐第一版选一个确认未被占用的 TIM2，以 10 kHz 更新中断递增 32 位计数器：

1. 核对实际 APB1 定时器时钟。若为 72 MHz，可用 PSC=71、ARR=99 形成 10 kHz；APB 分频和定时器倍频规则必须与实测一致。
2. TIM2 ISR 清更新标志并递增计数，不调用 RTOS；根据中断预算选优先级并实测开销。普通 16 位 TIM2 CNT 不能直接当长期 32 位统计时钟。
3. 10 kHz 比 1 kHz tick 快 10 倍；32 位计数约 119.3 小时（约 4.97 天）回绕。先在不跨总计数回绕的短时实验里验证，长时间测量要设计回绕/扩展处理。
4. 统计时基不能在任务切换时清零。DWT 虽方便，但 72 MHz 的 32 位周期计数约 59.7 秒回绕，直接使用会让长时间统计出错。

MonitorTask 用 `uxTaskGetSystemState()` 把状态写入预分配的 `TaskStatus_t[]`，容量包含所有用户任务、Idle 和 Timer Service，并预留扩展。返回 0 时检查容量，不能输出旧数据。采集会短暂暂停调度，限制频率，不在 ISR 调用。

对相邻两次采样计算：

```text
任务占比 = 100 × Δ任务运行计数 / Δ总运行计数
CPU 忙碌率近似 = 100% - Idle 的区间占比
```

用至少 64 位中间值计算 `100 × 差值`，避免乘法溢出；任务句柄变化、任务删除重建时重建基线。总计数差为 0 时跳过计算。

该统计通常会把 ISR 时间记到当时被打断的任务，Idle 占比只是近似负载，不等于精确业务 CPU 时间。10 kHz 统计 ISR 自身也有成本，需要与 GPIO 测量交叉验证。少打印日志、固定采样窗口，避免测量动作显著改变结果。

`vTaskList()`、`vTaskGetRunTimeStats()` 可作短期演示，但依赖格式化并由调用者保证输出缓冲区足够大；本项目优先用原始结构体统计后输出有界结果。

**过关条件：** 增加有限计算负载时对应任务占比上升，Idle 下降；无线失联后任务阻塞而非永久忙等；能同时报告周期、最坏延迟、丢帧和负载。

### 第 6～11 关统一实施记录（2026-12-05）

这些阶段有替换关系：最终 RadioTask 默认使用任务通知等待 IRQ，同时保留二值信号量模式供对照；ADC 队列仍携带完整样本，MonitorTask 的维护通知使用它自己的通知槽。不会把 ADC、无线和维护命令混在同一槽中。

| 阶段 | 当前实现与入口 | 本机验证 |
| --- | --- | --- |
| 第 6 关：信号量、互斥量 | `app_radio.c` 中 `g_radio_wait_mode=0` 为二值信号量；日志池用 4 个计数信号量名额和独立空闲/就绪索引队列；LogTask 持 UART mutex 输出完整记录；`app_experiments.c` 提供低/中/高任务对照 | 提前到达的信号被保留；池满即丢弃计数，消费后名额可再用；真实内核阻塞路径验证 mutex 将持锁者从 1 提升至 3，释放后恢复 1，二值信号量无继承 |
| 第 7 关：事件组 | RadioTask 在发布 UI 快照时更新 READY/PAIRED/ONLINE/ADC_FAULT；MonitorTask 用 WaitAll、不清除、20 ms 超时检查 READY+PAIRED | 掉线清 ONLINE，保留本地 PAIRED；ADC 故障独立置位，合法 ACK 在线状态由无线任务决定 |
| 第 8 关：软件定时器 | 1 s 自动重装维护定时器仅通知 Monitor；5 s 单次配对提示定时器仅覆写提示队列；RadioTask 处理提示，不改配对地址或直接转状态；KeyTask 接收 Stop/Start/Reset/ChangePeriod 调试请求 | 回调只发通知/零等待队列消息；命令入队失败计数；周期限制 100～60000 ms；停止维护时 KeyTask 仍可唤醒 Monitor 处理实验命令 |
| 第 9 关：任务通知 | 默认 `g_radio_wait_mode=1`；事务边界锁定模式，先清硬件旧状态，再清 EXTI pending 和两类旧唤醒，最后开始 CE 脉冲并等待；EXTI0 ISR 只清 pending、发唤醒 | 提前 IRQ、后到 IRQ、无 IRQ、伪唤醒、剩余总期限、超时后下一次清旧通知、MAX_RT 和状态校验均覆盖 |
| 第 10 关：内存 | 静态 KeyTask/按键队列、Idle 和 Timer 存储回调；其他对象动态分配；Monitor 固定数组采集堆和栈；显式申请/交错释放实验 | 真实启动对象创建、heap_4 最低余量、静态回调深度/地址、多轮释放合并、不足时 malloc hook 均已检查 |
| 第 11 关：统计/中断 | TIM2 从实际 RCC 配置计算 10 kHz 更新中断，优先级 4 且不调用 RTOS；DMA1/EXTI0 为 6，使用 FromISR；Monitor 采集原始任务状态并计算区间千分比 | APB1 /2 和 DIV1 倍频规则、ISR 清 pending 和计数回绕、64 位乘法、零窗口、任务身份变化、数组不足、统计基线重建均已检查 |

**无线驱动最终顺序：** `NRF24L01_PrepareTx()` 清 RX_DR/TX_DS/MAX_RT 与 FIFO，并确认 IRQ 回高；完成后清两类旧唤醒；`NRF24L01_StartTx()` 给出 15 us CE 脉冲；任务最多阻塞 15 ms，`NRF24L01_FinishTx()` 核实真实状态、接收 ACK 并清标志。RX_DR 或无状态唤醒不直接算成功；每次伪唤醒后按原始起始 tick 重新算剩余时间，不能反复延长总期限。超时边界再读一次硬件，真实 TX_DS 可被识别。硬件错误会清 READY、作废 ACK；后续新帧在发送前重新配置当前地址/频道并等待 2 ms 上电稳定，不调用会覆盖 TX_ADDR 的开机自检。配置回读至少检查 CONFIG、地址宽度、频道和发送地址，MISO 常低不能通过。正常 MAX_RT 不等同于模块不存在。

**状态与显示：** `PAIRED` 表示本地 `pair.step==DONE`，不保证飞机接受了新地址；`ONLINE` 需要合法 ACK 载荷且未过原有 200 ms 阈值。普通发送未收到 ACK 时先保留最近有效状态至超时，硬件故障或采样故障则立即作废。配对等待 5 s 仅显示 `PAIR TIMEOUT` 提示；模块配置失败显示 `RADIO ERROR`。慢任务实验、日志池压力、定时器控制均不改变飞行协议字段。

**并发和日志：** 日志消息由一个固定池块保存，生产者必须同时取得名额及索引；入队后转交 LogTask，发送后先归还索引再 Give 名额。生产者全部零等待，池满记丢弃；串口 TXE 也有时间与次数上限，故障不会无限循环。运行期间仅 LogTask 调用 `snprintf` 和串口发送，开机日志保留在调度前。跨任务更新的丢弃/定时器失败计数用短临界区保护。没有在 UART 锁内延时，也没有在 ISR、timer callback 或断言 hook 打印。

**统计约束：** Monitor 的 16 槽数组覆盖启动期、常驻任务和全部实验任务，名字复制到应用自有数组，避免删除 SlowTask 后名字指针失效。采集/复制期间短暂暂停调度，中断仍能运行。`g_monitor_sequence` 为奇数表示正在写，偶数表示完整快照。CPU、任务占比单位均为千分比；`g_monitor_cpu_valid=0` 时不解释占比。按句柄加任务编号匹配基线，删除/重建不沿用旧身份，数组不足时清有效标志和任务数量。10 kHz 总计数约 4.97 天回绕时重建基线并跳过跨回绕窗口；V9 内核在切换边界也不跨总时钟回绕累加该小段，因此该窗口不提供精确负载。ISR 时间通常记到被打断的任务，Idle 法是近似负载；统计中断成本和长时间屏蔽中断造成的漏计仍需实测。

**最终编译与预算：** ARMCC 5.06 update 6 全量 Rebuild，**0 错误、0 警告**。移除无线驱动内不适合任务路径的诊断 printf，并补齐 it.c 末尾换行，旧的两个警告已消除。Code=28732、RO-data=4308、RW-data=576、ZI-data=17056 字节；链接 RAM=17632 / 20480 字节，余 2848 字节；map 的压缩 ROM 合计 33092 / 65536 字节。RAM 已包含 11 KiB heap_4、静态任务/队列、统计数组、启动 MSP 1024 字节和 C 库堆 512 字节。构建日志是被忽略的 `Project/Objects/stage6-11-rebuild.log`，map 为 `Project/Listings/remote.map`。

在 Unicorn 中实际执行最终 ARM 编译产物、FreeRTOS 创建 API 与 heap_4：开机最低余量 792 字节，启动任务内存回收后 2952 字节，首次创建三个实验任务后 1080 字节。这里核对的是对象分配预算；不运行完整抢占调度器，不能把这些数值当成实机长稳、栈水位或分配器碎片压力测试。保留 malloc/栈溢出钩子，实机仍需记录压力路径水位。

**回归检查：** 共 24 项通过（第 5 关 4 项、后续 20 项）。其中实际执行了内核的队列、二值/计数信号量、mutex 继承、任务通知、对象创建、删除和 heap_4；硬件访问、任务切换和部分计时边界用桩控制。没有模拟 I2C/NRF 射频、完整 NVIC 调度和飞机协议联调。复现：

```powershell
python -m pip install --target Project/Objects/stage5-testdeps unicorn==1.0.3 pyelftools==0.33
python -m unittest discover -s tests -p "test_*.py" -v
```

**未完成的硬件验收：** PB0 的 IRQ 实际连线和恢复电平、晶振与 TIM4/TIM2 真实频率、CE/SPI/软件 I2C 波形、ACK 内容、飞机端失联保护、各任务最坏栈水位、最低自由堆、优先级继承等待时间差、CPU 负载与 GPIO 测量交叉核对及长稳运行。这些不能由编译或上述仿真代替，记录表见 [FreeRTOS实验与验收.md](FreeRTOS实验与验收.md)。

## 15. 最终文件改动地图

第 0～11 关已完成本机实现与软件验证；下表按最终源码说明职责，上板验收仍单独进行。

| 文件                                      | 迁移后职责/改动                                    |
| ----------------------------------------- | -------------------------------------------------- |
| `User/System/main.c`                    | 初始化基础硬件、创建对象/任务、启动调度器          |
| `User/System/FreeRTOSConfig.h`          | 分阶段开启功能、断言、内存和中断约束               |
| `User/System/stm32f10x_it.c`            | 唯一 SysTick 包装；可集中 DMA/EXTI ISR             |
| `User/System/systick.c`                 | 启动前延时；移除任务中的毫秒忙等依赖，修复微秒时基 |
| `User/System/nvic.c`                    | Group_4，统一 ISR 优先级规划                       |
| `User/BSP/usart1/usart1.c`              | 移除 Group_2，关闭未实现的 RXNE 或补接收 ISR       |
| `User/BSP/adc/adc.c`                    | 校准顺序检查，DMA 只负责采样搬运                   |
| `User/BSP/tim/timing_trigger.c`         | 把 TIM4 配置和启动分开，避免过早触发               |
| `User/BSP/nrf24l01/nrf24l01.c`          | 修读取循环，所有等待有界，拆分发送/完成处理        |
| `User/App/sendpacket.c/.h`              | 拆 ISR 与业务，明确组包/ACK接口，UI 使用快照       |
| `User/App/pair_freq.c`                  | RadioTask 单一调用者，配对状态和无线修改顺序明确   |
| `User/BSP/key/key.c`                    | 初始化 GPIO，保留旧扫描接口；当前消抖在 KeyTask 中 |
| `User/RTOS/app_rtos.c/.h`（新增）       | 通信对象和句柄创建、任务启动、消息类型             |
| `User/RTOS/app_tasks.c/.h`（新增）      | 各任务实现，可在稳定后分文件                       |
| `User/RTOS/app_hooks.c`（新增）         | 断言、malloc失败、栈溢出、可选静态内存回调         |
| `User/RTOS/app_runtime.c`              | TIM2 10 kHz 时基和计数 ISR；不调用 RTOS             |
| `User/RTOS/app_radio.c/.h`             | EXTI0 分发、通知/信号量切换、事务期限与恢复          |
| `User/RTOS/app_services.c/.h`          | 日志池、事件对象、定时器、Monitor/Log、堆/栈/CPU 采集 |
| `User/RTOS/app_experiments.c/.h`       | 有限低/中/高优先级继承对照实验                      |
| `tests/test_*emulation.py`             | 当前编译 ARM 产物与内核路径的仿真检查               |
| `Project/remote.uvprojx`                | 新文件、搜索路径、工具链和内存边界                 |

## 16. 和你教材目录逐项对应

| 教材主题          | 本项目练习                      | 完成时应能解释                          |
| ----------------- | ------------------------------- | --------------------------------------- |
| 创建任务          | 第 3 关两个计数任务、最终任务表 | 入口、栈单位、参数生命期、创建失败      |
| FreeRTOS 启动流程 | 第 2～3 关 SysTick/SVC/PendSV   | 从 main 到第一个任务，tick 如何驱动等待 |
| 任务管理          | 第 5 关临时任务                 | 状态、优先级、挂起/恢复、删除和 Idle    |
| 消息队列          | ADC/Key/UI 值消息               | 值拷贝、阻塞、满队列、最新帧策略        |
| 信号量            | NRF IRQ、日志缓冲池实验         | 同步、计数、事件合并、资源索引          |
| 互斥量            | 日志输出和三任务反转实验        | 所有权、继承、锁粒度、死锁              |
| 事件              | 系统事件组                      | 状态位、AND/OR等待、超时和清位          |
| 软件定时器        | 心跳与配对提示                  | 命令队列、服务任务、短回调              |
| 任务通知          | NRF 信号量替换                  | 单接收者、计数/位模式、早到通知         |
| 内存管理          | heap_4、水位、静态化            | 堆和栈、RAM总账、碎片和生命周期         |
| 中断管理          | DMA/EXTI 下放、Group_4          | FromISR、优先级阈值、临界区边界         |
| CPU 使用率统计    | 第 11 关                        | 独立时基、区间差值、回绕和测量成本      |

“尽可能用到”可以通过前后替换和专项实验做到。最终工程按真实需求保留机制：同一个 IRQ 不需要同时 Give 信号量和发通知，同一个缓冲池也不必同时用两套名额管理。保留实验分支和记录，比把所有 API 塞进生产链路更方便复习。

## 17. 常见故障排查

| 现象                          | 优先检查                          | 下一步                                    |
| ----------------------------- | --------------------------------- | ----------------------------------------- |
| 找不到 FreeRTOS.h/portmacro.h | Include Paths                     | 检查路径相对于 Project 的层级及 ARM_CM3   |
| SVC/PendSV/SysTick 重复符号   | it.c 空实现和配置宏               | 一个向量只保留一个有效入口                |
| 编译 port.c 的汇编失败        | 编译器是否切到 AC6                | 恢复 ARMCC5，或另行规划匹配工具链的移植层 |
| 无法链接 trcRecorder.h        | trace facility 附带的强制 include | 分离内核 trace 与外部录制器开关           |
| 一调度就 HardFault            | 栈、向量、port、时钟              | 用最小两任务复现，查看 PC/LR 和 CFSR/HFSR |
| Delay 后不再运行              | SysTick 没交给内核、IRQ被屏蔽     | 检查 tick 是否递增、BASEPRI/PRIMASK       |
| FromISR 命中断言              | 中断分组或优先级错误              | 查串口初始化是否又设 Group_2              |
| 调度器返回或后续创建失败      | 堆不足、内核任务分配失败          | 看 hooks、map 和最低空闲堆                |
| 收到串口字符后卡死            | RXNE 开启但 ISR 未实现            | 关闭 RXNE 或补正确 ISR 读取 DR            |
| NRF 检测/ACK 读卡死           | Read_Buf 缺少 datalen--           | 修长度控制并验证缓冲区边界                |
| RadioTask 永久 Ready          | 轮询 IRQ/SPI 没有阻塞或超时       | 拆异步等待，检查驱动底层等待              |
| 偶发错误油门或配对寄存器混乱  | 多写者、DMA覆盖、消息指针过期     | 值拷贝、单一外设拥有者、检查处理期限      |
| IRQ 只来一次                  | NRF 状态没有清到 IRQ 回高         | 同时检查 EXTI pending 和模块 STATUS       |
| 发送刚开始就被判完成          | 旧信号/通知、IRQ 仍为低           | 在事务边界清理并读 STATUS 验证            |
| OLED 卡顿伴随丢帧             | UI 优先级过高或长时间关中断       | 降刷新率，按状态变化更新，测 GPIO 时延    |
| CPU 长时间 100%               | 忙等、统计时钟回绕、Idle 无机会   | 先看任务状态，再检查计数器和日志压力      |

## 18. 每关记录表与最终验收

每次实验记录：代码提交、启用的宏、任务优先级/栈、正常现象、故障注入、测量结果、结论。建议复制下表填写真实数据，不把目标值写成已测值。

| 实验       | 方法                        | 应观察到的行为                       | 实测结果 |
| ---------- | --------------------------- | ------------------------------------ | -------- |
| 最小调度   | 两任务运行约 10 秒          | 计数增量约 10:1，无断言              | 待填写   |
| 正常通信   | 连接飞机、操作四通道        | 约 50 Hz 采样，协议语义保持一致      | 待填写   |
| 快照一致性 | 配对/按键/UI 同时变化       | 无结构体半更新、无无线多写者         | 待填写   |
| 无线掉线   | 关闭飞机或拔模块            | 有界失败，UI/按键/统计继续           | 待填写   |
| 采样停止   | 暂停 TIM4                   | ADC 超时有记录，不无限使用旧输入     | 待填写   |
| 过载       | 临时让 RadioTask 延时 50 ms | 丢帧可计数，最新帧策略符合设计       | 待填写   |
| 日志洪峰   | 提交超过消费速率的日志      | 丢弃可计数，控制链路不等待长串口输出 | 待填写   |
| 内存不足   | 实验分支减小堆/申请大块     | 创建失败被捕获，能定位具体原因       | 待填写   |
| 长稳运行   | 覆盖配对、掉线、恢复循环    | 无持续堆下降，水位和最坏时延有记录   | 待填写   |

最终至少提交一份实际测量记录：各任务栈水位、最低空闲堆、ADC 到发包延迟分布或最大值、丢帧/超时计数、区间 CPU 近似使用率。具体可接受期限要依据通信协议、飞控失联处理和上板结果确定；本文不预设飞行安全保证。

待上板确认：实际晶振/系统及定时器时钟、NRF IRQ 电气连接、可用统计定时器、编译后 RAM/Flash 余量、NOT 状态发现包约定、飞机端 ACK 和失联保护行为。

## 19. 参考入口

- 本地 V9 API：`FreeRTOS/include/task.h`、`queue.h`、`semphr.h`、`event_groups.h`、`timers.h`，示例优先核对这些头文件。
- 本地上下文切换：`FreeRTOS/port/RVDS/ARM_CM3/port.c`、`portmacro.h`。
- 本地分配器：`FreeRTOS/port/MemMang/heap_4.c`。
- [FreeRTOS 官方文档](https://www.freertos.org/Documentation/00-Overview)：查概念和移植约束时注意与 V9 API 的版本差异。
- [Cortex-M 中断优先级说明](https://www.freertos.org/Documentation/02-Kernel/03-Supported-devices/04-Demos/Cortex-M/RTOS-Cortex-M3-M4)：配合本地 port 断言理解中断优先级限制。

文档版本：2.0，2026-12-05；第 0～11 关已完成源码实施和本机软件验证，补齐第 6～11 关最终行为、实验入口、内存预算、24 项 ARM 检查和实机验收边界。文中代码分为最小实验、配置片段和迁移算法，按对应阶段补齐接口后编译验证，不应把所有片段一次性拼入工程。
