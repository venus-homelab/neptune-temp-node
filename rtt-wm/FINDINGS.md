# RT-Thread Nano @ WM_IoT_SDK 排查笔记（2026-12-09 全天）

## 🎉 终局：Nano 在 W800 上跑通
- LED 1Hz 闪烁 + 串口 `[led] tick N` 连续递增，rst=6/save=4/led=3 全绿
- led↔idle 双向切换（含 SAVE 路径 stm r15-r31）均正常
- 方案：**wm_start 劫持** —— FreeRTOS 调度器不启动，main() 直接在
  reset 上下文跑 Nano 初始化，Nano 独占 CPU

## 根因链（按发现顺序）
1. **昨天"静默挂起"其实是烧写损坏**：404KB@2Mbaud xmodem 不稳（NAK 中止），
   今天用 1Mbaud 后 5 连发全过。flasher 已固化 1M + xmodem 超时 3s
2. **启动链插桩**（bt_mark 裸 UART 打点，R v d b c S s W 1-5 J Z M U F P N D C m Z）
   发现：WM 的 bin 开头本来就是向量表（__Vectors@0x0800F400 + reset_handler@+0x118），
   与 v25 同构 —— 昨天对 standalone 版"bin 头必须是可执行入口"的结论不适用 WM 原生构建
3. **UART0 时钟被 wm_soc_basic_init 关闭**（mask 含 UART0_GATE_EN，SDK 注释
   "except uart0" 是写反的误导）→ bt_putc 里强制 `RCC_CLK_EN(0x40000E00) |= BIT1`，
   打印黑洞消失。上午"3/4/5/T/G/M 消失"也是它，不是 FIFO 冲刷
4. **Nano 必须手动建 idle**：`rt_thread_idle_init()` 不调（Nano 无 components_system_init
   自动调用）→ mdelay 后 ready 队列空 → 越界挑线程 → 崩
5. **tick NULL 守卫**：调度器启动前 rt_thread_self()==NULL，
   rt_tick_increase 的 `--thread->remaining_tick` 会踩 NULL+offset（clock.c 已修，
   上游同款守卫）
6. **PSR 初始值对齐 FreeRTOS**：0x80000140 → 0x80000340（bit9=MM 位，
   core_804.h: Unsymmetrical masking bit）
7. **🎯 最终根因：RT_THREAD_PRIORITY_MAX=8 而 led 线程用优先级 25**
   - priority_table[25] 越界写踩 bss 其他全局（stat/flag/打印黑洞全是次生灾害）
   - ready_group = 1<<25 | 1<<7 → __rt_ffs 永远先命中 bit7(idle) → led 永远不被调度
   - 修复：led 优先级 25 → 3（Nano 配置只给 8 个优先级）
8. 教训：**创建线程前先看内核配置的优先级上限**；多个"怪象"共用一个根因时，
   先修配置类错误再追查表象

## 劫持方案要点（temp_rtt 现状）
- wm_system.c wm_start：wm_libc_init 后直接 `main()`，不 create task 不启调度器
- context_x804.s：tspend_handler 强符号（Nano 版）；FreeRTOS 的同名 handler
  已改名 freertos_tspend_handler_unused 让位
- isr.c：user_tick_mode=1（isr.c 不调 xPortSysTickHandler）+ user_tick_hook
  → SysTick_Handler，nano_tick_ready 守卫（Nano init 完才喂 tick）
- main.c：CORET 由 wm_sys_clk_set(SysTick_Config) 配好，**不要再手动写
  CORET_RELOAD**（DT 配置 CPU=80MHz，159999 是按 160MHz 算错的）
- GPIO：led 线程裸写 GPIOB 寄存器（data=0x40011400, data_en=+0x04, PB8=bit8）。
  wm_drv_gpio 的 mutex_acquire(WAIT_TIME_MAX) 在劫持态会永久阻塞，线程里勿用
- 编译期发现：context_x804.s 的 `ldm/stm r15-r31`（17 reg）编码合法且实测能跑

## 诊断方法论（可复用）
- 启动链打点：裸 UART bt_mark + 每步一字节，一次烧录定位死点
- 串口在线程上下文失效时：**纯汇编直写内存 flag**（禁 jbsr 调 C——曾疑似
  毒死 rte，后证实是优先级越界的次生灾害，但 handler 内调 C 仍是坏实践）+
  tick ISR 上下文（已证明能打印）定期 dump
- tick ISR 里 `mfcr epc` 读到的是被中断主流程的 PC —— 主循环卡哪一条指令
  一目了然（本次靠它发现 idle_entry 在空转）
- LED 作为观测点不可靠：GPIO 配成输出时输出寄存器默认 0（低电平亮），
  "亮/灭"可能只是配置副作用

## 命令速查
- 构建: `PATH=~/homelab/tmp/csky-tools/bin:$PATH` + `python3 ~/homelab/tmp/wm_iot_sdk/tools/wm/wm.py build`（在 examples/temp_rtt/）
  - 依赖：pip3 install --user --break-system-packages colorama pyprind + tools/wm/requirements.txt
- 烧录: `~/homelab/tmp/neptune-flash-rtt.py`（1Mbaud 版，按住 RESET→启动脚本→synced 后松手；
  失败可连试——设备常残留 BootROM C 流态免按 RESET）
- 监听: pyserial 115200 8N1 读 /dev/ttyUSB0
- SDK 改动备份: ~/homelab/tmp/sdk-boottrace-backup/（startup.S cpu_init.c
  wm_soc_init.c wm_system.c cpu_task_sw.S libcsi_math.a.orig librf.a.orig）
- 恢复温度节点: 烧 ~/homelab/tmp/ota-firmware/temp_node_v25_backup.fls

## 瘦身 + cmake 版本兼容（2026-12-09 下午）
- **397KB → 70.9KB（-82%）**，LED/tick/调度零回归：
  1. prj.config 砍网络全家桶（prj.config.min 入库，无敏感信息）
  2. xt804/CMakeLists.txt 移除 libcsi_math/dsp2_nn：whole-archive 强拉
     soft-float f64 成员（FPU ABI 冲突）+ 库内悬空引用
     （csi_radix4_butterfly_q15 在任何库都无定义）
  3. librf.a 删 rx_iq_mismatch.o（拉 sqrt/sin/cos double 数学，死代码，
     库内/源码零引用）
- **cmake 版本兼容（不再强制 3.25.1）**：
  - 现象：系统 cmake 4.2.3 configure 的链接命令丢失全部 LINK_FLAGS
    （-mhard-float 没了）→ soft-float libgcc DF 成员拉入 → "different
    FPU ABI" + crt0（引用 ld 脚本未定义的 __stack）级联假错误
  - 根因：链接模板 `<CMAKE_C_LINK_FLAGS>` 占位符在 cmake 4.x 生成 ninja
    时被丢（3.25.1 还展开）；SDK 把 -mhard-float 等设在 LINK_FLAGS 变量里
    却无人传给 target
  - 修复：project.cmake 的 elf macro 里
    `target_link_libraries(${project_elf} ${LINK_FLAGS})` 显式注入——
    4.2.3/3.25.1 双向验证通过（3.25.1 下 flags 双份幂等无害）
  - 教训：**"必须用配套 cmake"的锁死，多半是模板占位符/私有变量链的
    版本脆弱性，找到注入点做显式传递即可解开**

## 下一步（可选）
- [ ] 清理诊断打点（保留 bt_mark 骨架），把 dbg/flag 输出精简
- [ ] 瘦身：397KB 里 LWIP/mbedtls/wifi 等未用组件整包链接，砍掉后 <100KB 可期
- [ ] standalone rtt/（非 SDK 构建）同样检查 PRIORITY_MAX 配置——昨天的
      "tick 未接通"结论需要用今天的认知重审
- [ ] temp_node v25 生产固件不受影响（独立 example 目录）

## 串口自升级 + v25 移植（同日下午，分支重整前）
- **免 RESET 固件迭代**：app 内置 ota 线程（裸 UART RX 轮询）监听
  `upd:<size>\n` → xmodem-1k 接收器（CRC16/重发/重复块/size 截断 padding）
  → wm_ota_ops begin/write/end → reboot → bootloader unxz 切区（日志实证）
- **数据格式 = temp_rtt_ota.img**（0xA0FFFF9F 压缩镜像，ops_write 首块校验
  magic）；末块 0x1A padding 靠 PC 通告 size 截断，否则 ops_end 的 CRC 崩
- **SDK 日志污染 xmodem ACK 通道**（"I (0) [ota] ops:..." 混进 ACK 位）：
  LOG_DEFAULT_LEVEL 是 choice 组，须选成员（CONFIG_LOG_DEFAULT_LEVEL_WARN=y）
  而非数字赋值；降到 WARN 后通道干净
- **Nano 线程上下文的驱动 API 可用性**：ota 线程 smoke 测试通过
  （get_ota_partition/ops_write 全链 OK）——GPIO 当时的 mutex 挂死未复现，
  怀疑是越界踩内存的次生灾害；但"无 prompt 的 kconfig 符号用户设不了"、
  "驱动内部 wm_log 走 soc_init 的早期通道"两条认知保留
- **v25 移植**：片内温度（wm_drv_adc_init("adc") +
  wm_drv_thermal_sensor_read_temperature，毫度）→ [node] tick=N temp=xx.xxx；
  命令行缓冲框架（temp/ver/upd）。实测 30.1~30.9°C
- **部署方式革新**：移植版烧录用串口自升级完成（零 RESET）——自升级
  首战即验收
- 分支重整：main=Nano 现役，v25-freertos=FreeRTOS 归档；WiFi/MQTT 在
  Nano 架构下不可用（FreeRTOS 栈冲突），v25 分支保留该能力
