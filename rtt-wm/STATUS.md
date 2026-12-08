# WM 原生构建 RT-Thread Nano — 当前状态（2026-12-08 晚）

## 已达成
- ✅ RT-Thread Nano 源码作为组件集成进 WM_IoT_SDK（examples/temp_rtt）
- ✅ 编译链接全部通过（去 wm_hal 老依赖、tspend_handler weak、RT_HEAP 40KB）
- ✅ 镜像 temp_rtt.img 按 WM 格式打包，串口烧录成功
- ✅ 温度节点多次恢复验证（.fls 全片刷 = 状态重置可靠）

## 待查
- ❌ 刷入后串口静默：main() 第一行 wm_log_info 未出现
- 卡点在 WM 启动链（bootloader→组件自动初始化→main）的某处
- 下次：main 前插裸 UART 打点（参考 main/src/main.c 已有结构），或先开
  BOOTLOADER_LOG_LEVEL=DEBUG 看 bootloader 日志

## 恢复温度节点
串口刷 ~/homelab/tmp/ota-firmware/temp_node_v25_backup.fls（neptune-flash.py + 按 RESET）
