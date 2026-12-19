# neptune-temp-node

Neptune (HH-SLNPT100 / WinnerMicro W800) 温度传感节点。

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
