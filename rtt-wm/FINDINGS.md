# RT-Thread Nano @ WM_IoT_SDK 排查笔记（2026-12-08 晚）

## 关键认知（已实证）
1. W800 镜像启动约定：bootloader 跳 run_addr 执行——**bin 开头必须是可执行入口**
   （WM 官方 bin[0] 的 4 字节 0x0800F518 本身就是一条合法跳转指令，即"自启动向量"）
2. RT-Thread 向量表[0] 放 .long 数据 = bootloader 执行数据 → [E] to rom 1038 → BootROM C 循环
3. isr.c 的 CORET 中断默认走 FreeRTOS 分支（xPortSysTickHandler 在未初始化状态=崩溃），
   已加 user_tick_mode/user_tick_hook weak 钩子（isr.c，SDK 层唯一改动）
4. LED 常亮实证：调度器和 led 线程跑到了 data_reset，卡在 mdelay（tick 未接通）

## 待查（下次开工清单）
- [ ] WM 原生构建版（temp_rtt.img 404KB，串口烧录成功但静默）：
      在 WM 启动链 main 之前插裸 UART 打点定位
- [ ] tick 对接验证：user_tick_mode=1 + CORET CSR=0x7 已配置，LED 闪烁/led tick 日志待确认
- [ ] 404KB 瘦身：关 LWIP/MBEDTLS 无效，WM 组件自动初始化引用链所致（w60x BSP 的
      SConscript 精简思路可参考）
- [ ] 中断模型确认：CK804 的 VBR+offset 是"地址表"还是"指令表"（决定 nano 的
      .long 表结构对不对）

## 命令速查
- 构建: python3 $WM_IOT_SDK_PATH/tools/wm/wm.py build （在 examples/temp_rtt/）
- 串口烧: ~/homelab/tmp/neptune-flash-rtt.py（IMAGE 指向对应 .img）
- 恢复温度节点: 烧 ~/homelab/tmp/ota-firmware/temp_node_v25_backup.fls
