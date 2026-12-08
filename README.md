# neptune-temp-node

Neptune (HH-SLNPT100 / WinnerMicro W800) 温度传感节点——WM_IoT_SDK + FreeRTOS。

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
