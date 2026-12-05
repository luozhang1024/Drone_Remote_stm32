# FreeRTOS 最终版本：实验操作与上板验收

适用：`Project/remote.uvprojx`，FreeRTOS V9.0.0，STM32F103C8（64 KiB Flash / 20 KiB RAM）。更新于 2026-12-05。迁移指南第 0～11 关均已完成源码与本机软件验证，**实机测试尚未进行**。完整教学步骤见 [FreeRTOS实战迁移指南.md](FreeRTOS实战迁移指南.md)。

## 先看哪些文件

| 入口 | 查看内容 |
| --- | --- |
| `User/System/main.c` | 外设启动、单次启动任务、调度器入口 |
| `User/RTOS/app_rtos.c` | 队列和任务创建；静态 KeyTask / KeyState 队列 |
| `User/RTOS/app_tasks.c` | ADC 消费、配对、按键/UI/慢任务、事件与 UI 快照 |
| `User/RTOS/app_radio.c` | IRQ、信号量/通知对照、总超时、故障恢复 |
| `User/BSP/nrf24l01/nrf24l01.c` | Prepare/Start/Finish/Abort，配置写入与读回验证 |
| `User/RTOS/app_services.c` | 日志池、软件定时器、监控、内存实验 |
| `User/RTOS/app_experiments.c` | mutex 与二值信号量的低/中/高优先级实验 |
| `User/RTOS/app_runtime.c` | TIM2 10 kHz 统计时基，不调用 RTOS 的 ISR |
| `User/RTOS/app_hooks.c` | malloc/栈溢出诊断，Idle/Timer 静态内存回调 |

## 构建和本机检查

Keil 中打开工程，对 `remote` 目标执行 Rebuild。当前 ARMCC 5.06 update 6 结果：**0 错误、0 警告**。

| 项目 | 最终数据 |
| --- | --- |
| Code / RO-data | 28732 / 4308 字节 |
| RW-data / ZI-data | 576 / 17056 字节 |
| 链接 RAM | 17632 / 20480 字节，余 2848 字节 |
| map 压缩 ROM | 33092 / 65536 字节 |
| heap_4 容量 | 11 KiB；静态任务内存不计入这个堆 |
| 真实分配器仿真的启动最低余量 | 792 字节 |
| 启动任务回收后的仿真余量 | 2952 字节 |
| 三个实验任务创建后的仿真余量 | 1080 字节 |

以上堆数字只验证对象分配预算，不代表实机栈水位和长时间运行结论。开机没有运行优先级反转或 CPU 压力实验；首次触发同步实验才创建三个实验任务，之后保留并阻塞等待下一次通知，不循环创建/删除。

依赖只放在被忽略的构建目录，不提交缓存和产物：

```powershell
python -m pip install --target Project/Objects/stage5-testdeps unicorn==1.0.3 pyelftools==0.33
python -m unittest discover -s tests -p "test_*.py" -v
```

共 24 项 ARM 检查通过：按键/UI/任务管理、无线不同 IRQ 路径和配置读回、真实信号量/通知/优先级继承、日志池回收、内存创建释放与不足 hook、静态回调、TIM2、事件与区间 CPU 基线。每次源码修改后先 Rebuild；检查读取当前 `Project/Objects/remote.axf`。

## 正常运行时观察

固件调度后业务数据通过副本队列传递：ADC ISR → RadioTask；KeyTask → RadioTask；RadioTask → UiTask。无线等待用通知阻塞；LogTask 独占日志格式化/发送；Monitor 每秒由维护定时器唤醒。

| Watch 变量 | 正常含义 |
| --- | --- |
| `g_slow_count` | 无实验负载时约每秒增加 10，模块掉线也应继续 |
| `g_key_scan_count` | 正常节拍约每秒增加 100 |
| `g_adc_sample_count` / `g_adc_received_count` | 采样与处理进度，20 ms 采样目标需实测 |
| `g_adc_dropped_count` / `g_adc_stale_count` | 队列覆盖和过期样本，不等同于无线丢包 |
| `g_adc_timeout_count` | 超过 100 ms 没有 ADC 帧的次数 |
| `g_adc_max_age_ticks` | RadioTask 取出样本时最大年龄 |
| `g_radio_max_frame_latency_ticks` | 样本产生至无线事务结束的最大 tick 差，含等待和恢复 |
| `g_radio_tx_ok/fail/timeout` | 无线事务结果计数；TX_OK 不等同于合法应用 ACK |
| `g_radio_irq_count/timeouts/spurious_irqs` | IRQ、超时及未确认 TX 完成的唤醒 |
| `g_radio_hardware_ready` | 模块配置与事务清理状态，不代表飞机在线 |
| `g_ui_draw_count` / `g_ui_max_draw_cycles` | 实际重画次数及含抢占的最大绘制周期数 |
| `g_maintenance_callbacks` / `g_pair_hint_callbacks` | 自动维护/一次性提示回调次数 |
| `g_timer_command_failures` | 非阻塞定时器命令入队失败次数 |
| `g_log_dropped` / `g_log_uart_errors` | 池满/锁超时丢弃及有界串口输出失败 |

默认绿灯表示采样正常、应用在线且最近一次 TX 成功；采样/模块故障常亮黄灯，其他未在线情况约每 500 ms 黄灯亮灭。OLED 的 `ADC TIMEOUT` 也可能表示 UI 200 ms 没收到新快照；`RADIO ERROR` 表示模块状态异常；`PAIR TIMEOUT` 只提示超过 5 s，绝不擅自改变控制或配对地址。

`g_monitor_events` 是 Monitor 上次 WaitBits 返回的状态副本：bit0 READY，bit1 PAIRED，bit2 ONLINE，bit3 ADC_FAULT。Monitor 等待 READY+PAIRED 最多 20 ms，超时计入 `g_monitor_ready_timeouts`，不清除状态位。PAIRED 只表示本地 DONE，飞机是否接受必须联调验证。

## 可触发的实验

在 Keil Watch 改写下表变量。命令通常由 KeyTask 在下一次扫描，或 Monitor 被唤醒后处理并清零。一次运行一组实验，先看结果再进入下一组。涉及飞机时移除桨叶或断开动力，尤其配对需要推高油门。

| 操作 | 写入值与预期 |
| --- | --- |
| 第 6/9 关等待方式对照 | `g_radio_wait_mode=0` 用二值信号量，`=1` 用任务通知（默认）。当前事务方式不变，下次事务边界生效 |
| 挂起/恢复慢任务 | `g_slow_test_command=1/2`；观察计数停止/恢复和状态 |
| 调整/恢复慢任务优先级 | `g_slow_test_command=3/4` 改为 3/1，低于 RadioTask |
| 查询慢任务 | `g_slow_test_command=5`；查看 `g_slow_test_state/priority` |
| 删除慢任务 | `g_slow_test_command=6`；句柄置 NULL，后续命令不会误操作当前任务；复位后恢复 |
| mutex 继承实验 | `g_sync_test_command=1`；查看 `g_sync_test_busy` 归零，`g_sync_test_runs` 增加，`g_sync_test_inherited_priority` 应为 3 |
| 二值信号量对照 | `g_sync_test_command=2`；持锁者优先级应保持 1；对比 `g_sync_test_wait_ticks`，实际时间差待实测 |
| 日志池耗尽 | 设 `g_log_test_delay_ms=200`、`g_log_test_burst_count=16`；4 个槽位被占用后丢弃计数增加，控制链路继续；结束设 delay=0 |
| 停止/启动/重置维护定时器 | `g_timer_test_command=1/2/3`；停止后周期维护不再回调，KeyTask 的实验命令处理仍工作 |
| 更改维护周期 | 先写 `g_timer_test_period_ms`，再写 `g_timer_test_command=4`；夹紧在 100～60000 ms |
| 单次配对提示 | 按原配对流程进入 STEP1 后等待 5 s；只产生提示，进入其他阶段后停止提示定时器 |
| 分配释放 | `g_memory_test_command=1`；查看 before/after、result；申请 128/192/256 字节并交错释放，正常归还后应一致 |
| 内存实验余量不足 | `g_memory_test_result=2` 表示自由堆少于 1024 字节，跳过实验。不能把申请不足与碎片保证混为一谈 |
| 有限 CPU 负载 | `g_cpu_test_load_ms=10`；SlowTask 每轮做最多 20 ms 的有限计算，观察自身占比/Idle；恢复为 0。慢任务已删除时无效 |
| 无线消费者过慢 | `g_radio_test_delay_ms=50`；观察采样队列覆盖和最新帧年龄，恢复为 0 |

同步实验三个任务固定为 1/2/3，低任务持锁后高任务请求锁，中任务执行 8 ms 有限计算，低任务执行 2 ms 有限计算。mutex 继承应缩短高任务受中任务干扰的等待；所有实验任务均低于 RadioTask(4)，完成后阻塞等待各自通知。不要挂起实验持锁者，也不要修改正式业务句柄做删除实验。

## 内存与 CPU 统计

`g_monitor_free_heap/min_heap` 由 Monitor 采集；最低堆不是最大连续可分配块。`g_monitor_task_count` 表示 `g_task_metrics[]` 当前有效项数，每项带任务名、句柄、编号、历史最小剩余栈 word、优先级、累计运行计数和区间 `permille`。栈剩余字节 = `stack_words * 4`。

读取快照时确认 `g_monitor_sequence` 为偶数且读取前后相同；奇数表示写入未完成。`g_monitor_cpu_valid=1` 才解释 `g_monitor_cpu_permille`，例如 375 表示约 37.5% 忙碌。首个窗口、总计数回绕、数组不足时无有效 CPU 结果；后续重新建基线。`g_monitor_stats_overflow` 非零时应检查任务数量和数组容量，不能读取旧项当作当前结果。

TIM2 的 10 kHz 更新 ISR 使用抢占优先级 4，不调用 RTOS；DMA1_Channel1 和 EXTI0 为 6，可用 FromISR API。系统使用 Group_4。10 kHz 32 位计数约 4.97 天回绕，回绕窗口重建基线；不能用 DWT 的约 59.7 s 周期直接充当长期运行统计。CPU 估计通常包含 ISR 对被打断任务的记账误差，需要 GPIO 测量交叉验证。

## 上板记录表

下载前确认 PB0 连接 nRF IRQ，TIM2 未被硬件扩展占用，实际晶振/时钟与目标一致。下面结果尚未测量，应在实机完成后填写，不把本机仿真当作通过。

| 场景 | 必须记录 | 实机结果 |
| --- | --- | --- |
| 上电与无线模块缺失 | 启动是否完成，慢/按键计数是否增长，配置失败后的提示 | 待测 |
| IRQ 提前/正常/不来 | EXTI 次数、最大事务时延、15 ms 超时与恢复，示波器确认 IRQ 回高 | 待测 |
| 配对/合法 ACK/关飞机/恢复 | PAIRED 和 ONLINE 的独立变化，飞机端实际协议和失联保护 | 待测 |
| 采样暂停与消费者过慢 | TIM4 暂停/恢复后的故障与恢复，样本年龄、覆盖数、ISR 用时 | 待测 |
| 双键、长按、逐个松开 | 发包第 6/7 字节稳定且无残留 | 待测 |
| OLED 整刷和低电量清除 | 实际画面、I2C 波形、最大含抢占刷新时间 | 待测 |
| 同步和日志压力 | mutex/二值对照等待时间，日志丢弃不阻塞控制 | 待测 |
| 定时器停止/恢复与单次提示 | 回调次数、命令队列失败计数、UI 显示 | 待测 |
| 堆/栈最坏路径 | Radio/Key/UI/Slow/Monitor/Log/Idle/Timer/实验任务最低栈余量和最低堆 | 待测 |
| 统计时基与负载 | TIM2/TIM4 实际频率、CPU 与 GPIO 对照、ISR 开销 | 待测 |
| 长稳与反复掉线恢复 | 无持续堆下降、计数持续增长、无错误 hook，记录运行时长 | 待测 |

断言可查看 `g_assert_file/line`，栈溢出可查看 `g_overflow_task/name`。记录异常发生时的任务、堆、事件和样本序号后再复位；不要把 hook 路径改为阻塞打印。
