# neptune-temp-node

Neptune (HH-SLNPT100 / WinnerMicro W800) 温度传感节点。

## 分支结构

| 分支 | 定位 | 内核 | 功能 |
|------|------|------|------|
| **main** | 现役主分支 | RT-Thread Nano（wm_start 劫持，独占 CPU） | LED 1Hz + 片内温度 `[node] tick=N temp=xx.xxx` + 串口命令（temp/ver/upd）+ **串口自升级** |
| **v25-freertos** | 历史主线（归档） | FreeRTOS | WiFi + MQTT/HA 上报 + WiFi OTA + OLED（屏 pad 失效废弃） |

**为什么分家**：RT-Thread Nano 劫持 `wm_start` 后 FreeRTOS 调度器不启动，
WiFi/lwip 栈（任务驱动）无法运行——两套内核一个 CPU 只能选一个。
v25 作为生产/参考实现归档；Nano 分支做轻量实验平台。

## main 分支（RT-Thread Nano）

- 构建产物 **70.9KB**（prj.config.min 最小配置，网络全家桶已砍）
- 串口命令（115200）：`temp` 读温度 / `ver` 版本 / `upd:<size>` 串口自升级
- **升级固件不用按 RESET**：
参考:
[W806-Uarts: 基于W806的串口收发数据框架 (gitee.com)](https://gitee.com/awesomeoy/w806-uarts)

```bash
python3 ~/homelab/tmp/neptune-ota-serial.py    # 默认用最新构建的 temp_rtt_ota.img
```

- 构建要求：cmake-3.25.1 或 ≥4.x（project.cmake 已做版本兼容）；
  详见 `rtt-wm/FINDINGS.md`（根因链/方法论/全部坑）

## v25-freertos 分支

- `./sync-and-build.sh` 构建，OTA 镜像 + `mosquitto_pub` 触发升级
- 配置（SSID/密码）在 gitignored 的 `prj.config`，模板见 `prj.config.example`
- 完整战报：`docs/`（含 oled-final.md 的 OLED pad 失效终局报告）

## 私密值（不入库）

WiFi SSID/密码、MQTT broker 等具体值见本地 gitignored 配置文件。
