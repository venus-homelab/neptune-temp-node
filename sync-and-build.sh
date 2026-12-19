#!/bin/bash
# sync-and-build.sh —— 同步源码到 WM_IoT_SDK example 并构建
#
# 用法:
#   ./sync-and-build.sh                 # 构建,产物 <SDK>/.../build/temp_node.fls
#   ./sync-and-build.sh --flash         # 构建后用 flash-full.py 烧录(ESC弹幕自动逮捕,按一次RESET)
#   ./sync-and-build.sh --flash-erase   # 同上,但先全片擦除(⚠️ 会抹 ft 区,擦后需 ftfix/重建 ft)
#
# 环境变量: WM_IOT_SDK_PATH(SDK路径), RTT_TOOLS(flash-full.py 所在仓库)
set -e
SDK=${WM_IOT_SDK_PATH:-$HOME/homelab/tmp/wm_iot_sdk}
DST=$SDK/examples/network/mqtt/temp_node
RTT_TOOLS=${RTT_TOOLS:-$HOME/homelab/w800-rtt-demo}

[ -d "$SDK" ] || { echo "[FATAL] SDK 不存在: $SDK (export WM_IOT_SDK_PATH=...)"; exit 2; }

# 1. 同步源码
cp prj.config "$DST/prj.config"
cp main/Kconfig "$DST/main/Kconfig"
cp main/src/main.c main/src/lcd_probe.c main/src/lcd_probe.h "$DST/main/src/"

export PATH=$HOME/homelab/tmp/cmake-3.25.1/bin:$HOME/homelab/tmp/wm-venv/bin:$HOME/homelab/tmp/csky-tools/bin:$PATH

# 2. 配置缓存失效处理:
#    kconfig.py --menuconfig True 会拿已存在的 build/config/wmsdk.config 当基底,
#    旧配置会压住 prj.config 的新设置(CLI 就这么静默失效过)→ 配置变了必须清缓存
HIST="$DST/build/.cfg.sha256"
NEW=$(cat prj.config main/Kconfig 2>/dev/null | sha256sum | cut -d' ' -f1)
if [ ! -f "$HIST" ] || [ "$(cat "$HIST" 2>/dev/null)" != "$NEW" ]; then
    echo "[cfg] 配置有变 → 清 build/config 缓存"
    rm -rf "$DST/build/config"
    mkdir -p "$DST/build" && echo "$NEW" > "$HIST"
fi

# 3. 构建(产物含 temp_node.fls = bootloader+app+分区表)
cd "$DST" && python3 $SDK/tools/wm/wm.py build

FLS=$DST/build/temp_node.fls
echo "[ok] 产物: $FLS"
cp "$DST/build/temp_node_ota.img" ~/homelab/tmp/ota-firmware/ 2>/dev/null || true

# 4. 可选烧录
case "$1" in
    --flash)       echo "[flash] 开始烧录(按一次RESET,长按3秒松手)"; python3 "$RTT_TOOLS/tools/flash-full.py" "$FLS" ;;
    --flash-erase) echo "[flash] 全片擦除+烧录(按一次RESET)";               python3 "$RTT_TOOLS/tools/flash-full.py" "$FLS" --erase ;;
esac
