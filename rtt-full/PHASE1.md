# RT-Thread full @ W800 —— Phase 1 交接笔记（2026-12-09）

## 目标（大哥批示）
纯 RT-Thread 全功能版：RT-Thread full 内核 + WiFi + MQTT + 温度上报。
v25（FreeRTOS）归档于 v25-freertos 分支；Nano 版（main）保持可用。

## 资产清单
- 分支 `rtt-full`（从 main 分出）
- RT-Thread master 源码：~/homelab/tmp/rtt-master（master 浅克隆）
- BSP：~/homelab/tmp/rtt-master/bsp/w800（从 bsp/ck802 改造）
- 产物：bsp/w800/rtthread.bin 28.7KB（full 内核+设备框架，构建全通）
- OTA 镜像：rtthread_ota.img 15.8KB（0xA0FFFF9F 压缩，bin2img 打包）
- libcpu/c-sky/ck804ef：context_x804.S（Nano 验证版）+ cpuport.c（stack_init）

## 已完成
1. BSP 骨架（SConstruct/SConscript/rtconfig.py——csky-elfabiv2 工具链、-mhard-float）
2. 内核源码全编过（src/*.c + components finsh/ms——**注意开了 RT_USING_NANO
   宏以跳过 components/libc（csky minilibc 缺 sys/errno.h、wchar.h 等完整
   libc 头，补头是无底洞；NANO 宏只影响 libc 组件裁剪和横幅文字，内核
   src/*.c 行为不变）+ rtconfig.h include <errno.h>（EBUSY 等））
3. ld 脚本改 W800 布局（REGION_TEXT/RODATA=XIP 0x0800f400，DATA/BSS=SRAM
   0x20000000-0x48000，.vdata 段放 RAM 向量表）
4. 启动/上下文/tick/console/board/cpu_init/isr 全套移植文件
   （CPU 初始化用内联汇编：VBR=mtcr vbr、Int_SP=cr<15,1>、CHR.ISE=bit14）
5. src/SConscript 删了 gcc6.3 不支持的警告 flag（-Wimplicit-fallthrough/
   -Wduplicated-branches——if 'mips' 分支加 pass 保结构）

## ⚠️ 未解问题（下次开工第一件事）
**ota 线程死活**：全功能版烧录后（自升级部署成功、boot 打点正常、[uart]
寄存器现场 line=0xC3（rx_en=1 开着）/fifo=0x20/baud 正常），ota 线程疑似
不跑——[rxdiag]（每秒一次 FIFO 快照）零出现。且**串口 RX 命令通道死**
（ver/ledon 无回显；上一版 upd 工作过）。

### 下次排查顺序（建议）
1. ota 线程第一圈挂点定位：ota_entry 里 smoke 前加 bt_mark（字符打点）
2. RX 数据是否进 FIFO：PC 发字节 + 设备端只读 fifo_status 快照
   （已做但 rxdiag 未出现——先解决 ota 线程死活）
3. 读空 RX FIFO 的陷阱：上一版诊断（bt_getc_raw 无条件读 RX window）后
   ota 线程死亡——**空 FIFO 读 RX window 在这芯片可能挂总线/异常**，
   读前必须判 count（但 count 位段 [11:6] 读出恒 0 的假设也要复核）
4. 对比 Nano 版（upd 工作过）与 full 版的 ota 线程差异（栈大小/优先级/
   启动时序）

## 注意事项
- **LED 亮度**：v25 常亮 vs Nano 1Hz 闪的视觉差（A/B 已实锤不是驱动问题），
  main 分支已加 ledon/ledoff/ledblink 串口命令
- 自升级依赖设备内旧固件的 upd 监听；full 版移植完 Phase 6（自升级移植）
  前，刷 full 版要用 BootROM（按 RESET）
- 构建命令：cd bsp/w800 && scons（需 PATH 加 csky-tools/bin）
- 串口：/dev/ttyUSB0 115200（CH340，偶发掉线，重新插拔即回）
- BootROM 烧录：~/homelab/tmp/neptune-flash-rtt.py（IMAGE 变量切固件路径）；
  配合姿势：**按住 RESET → 启动脚本 → 提示 synced 后松手**；设备常残留
  BootROM C 流态可免按 RESET
- 救砖备份：~/homelab/tmp/ota-firmware/temp_node_v25_backup.fls（全片恢复，
  用 BootROM 烧）
- PC 端自升级脚本：~/homelab/tmp/neptune-ota-serial.py（只对 main 分支
  Nano 版有效，full 版无 upd 监听）
- WM_IoT_SDK 参考构建环境（Phase 2 起扫 WiFi 库 API 面用）：
  PATH 加 ~/homelab/tmp/cmake-3.25.1/bin、~/homelab/tmp/wm-venv/bin、
  ~/homelab/tmp/csky-tools/bin
- 经验教训正本：rtt-wm/FINDINGS.md（Nano 移植全程踩坑记录，Phase 2+
  会再用到——FPU ABI、cmake 3.25.1、librf.a/libcsi_math 瘦身等）
