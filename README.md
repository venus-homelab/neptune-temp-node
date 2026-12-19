# neptune-temp-node

Neptune (HH-SLNPT100 / WinnerMicro W800) 温度传感节点——WM_IoT_SDK + FreeRTOS。

## 构建 & 烧录（v26，2026-12-19 重写）
```bash
./sync-and-build.sh                 # 构建,产物 <SDK>/.../build/temp_node.fls
./sync-and-build.sh --flash         # 构建+烧录(ESC弹幕自动逮捕,按一次RESET长按3秒松手)
./sync-and-build.sh --flash-erase   # 全片擦除后烧录(⚠️会抹 ft 区,见下)
```
- 烧录用 `w800-rtt-demo/tools/flash-full.py`(1Mbaud,ESC弹幕);**wm.py flash 的 2Mbaud 在本板不稳,勿用**
- 改 prj.config/main/Kconfig 后脚本自动清 build/config 缓存(kconfig 的旧 wmsdk.config 会压住新设置)

## ⚠️ ft 区写保护事件（2026-12-19 战报）
症状：设备不启动(WM固件)/WiFi 永远连不上；串口早期静默。
根因：flash 状态寄存器 BP1+TB 置位 → **0x0-0x2000(ft/BootROM参数区)硬件写保护**，
擦除命令跳过它、写入静默失败。历次"整片擦除"根本擦不到它。
诊断（固件串口 CLI，v26 起）：
```
ft        # 双副本 magic / MAC / rf_cal_flag
ftw       # 0x1F00 原始写探针(MATCH=可写 / MISMATCH=被保护)
flsr      # 读 SR(0x05)/SR1(0x35)
flwr 0x40 # 清 BP/TB 保护位(保留bit6) ← 解保护,写完 ft 区即可写
ftfix     # 重写 ft(中性校准+cal_flag=1+MAC 02:42:57:38:30:30)
```
ft 区是 WM 固件 RF 初始化的前提(rf_cal_flag 无效→RF拒绝启动)。
固件已内置开机自修复(检测 magic 无效→自动写中性参数→重启),但**写保护在时修不了**，须先 `flwr 0x40`。

## 功能
- 每 10s 采集芯片温度 → MQTT `neptune/sensor/chip_temp/state`（HA 自动发现）
- 板载 LED 远程开关（`neptune/cmd/led`：on/off/toggle）
- WiFi OTA 自升级（`neptune/cmd/ota`，payload `update`=默认URL / `http://...`=自定义URL）
- OLED 状态页（SSD1306 SPI，温度大字+LED状态；屏未点亮，详见 docs/oled-final.md）
- Home Assistant 实体：`sensor.neptune_w800_neptune_temp` / `switch.neptune_w800_neptune_led` / `button.neptune_w800_neptune_ota`

## 构建 & OTA
```bash
export WM_IOT_SDK_PATH=~/homelab/tmp/wm_iot_sdk
./sync-and-build.sh          # 同步源码到 SDK example 并构建
cp ~/homelab/tmp/wm_iot_sdk/examples/network/mqtt/temp_node/build/temp_node_ota.img ~/homelab/tmp/ota-firmware/
mosquitto_pub -h 127.0.0.1 -t 'neptune/cmd/ota' -m 'update'
```

## 配置
WiFi/MQTT 地址在 `prj.config`（**含密码，不入库**）。新环境复制模板：
```bash
cp ~/homelab/tmp/wm_iot_sdk/examples/network/mqtt/temp_node/prj.config.example prj.config
# 填入真实值后拷到 SDK example 目录
```

## MQTT 命令
| Topic | Payload | 说明 |
|---|---|---|
| `neptune/cmd/led` | on / off / toggle | LED |
| `neptune/cmd/lcd` | on / off | OLED 重初始化+状态页 / 关屏 |
| `neptune/cmd/ota` | update 或 http://... | OTA 升级 |

## 接线（模组排针，真身已 wiretest 实测）
右排：RX0 TX0 **PB11(PA1/ADC0旁=DC)** **PB6(RES)** **PB7(MOSI)** **PB10(CLK)** ... 5V GND
左排：GND **PA4/SDA** **PA1/SCL** **PB0(CS)** PB5 PB2/TX2 PB3/RX2 PB1 PA1/ADC0 PB4 ... GND VIN 3V3 RST

## 历史
- OLED 点亮战（2.5 天，最终定性模组 GPIO 输出驱动硬件失效）：完整战报复盘见
  `~/dsh-homelab/w-research/neptune-hh-slnpt10x/调研报告.md` §v25
- 全套 OLED 排查调试固件（wiretest/outtest/regdump/adc 桥接实验法）：
  `git tag debug-v24b`（切回 `git checkout debug-v24b -- main/` 可用）
