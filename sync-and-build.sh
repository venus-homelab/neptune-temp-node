#!/bin/bash
# 把本仓库源码同步进 WM_IoT_SDK 的 example 目录并构建
# 用法: ./sync-and-build.sh [--flash-note]
set -e
SDK=${WM_IOT_SDK_PATH:?请先 export WM_IOT_SDK_PATH=~/homelab/tmp/wm_iot_sdk}
DST=$SDK/examples/network/mqtt/temp_node
cp main/src/main.c main/src/lcd_probe.c main/src/lcd_probe.h "$DST/main/src/"
echo "源码已同步 → $DST/main/src/"
export PATH=$HOME/homelab/tmp/cmake-3.25.1/bin:$HOME/homelab/tmp/wm-venv/bin:$HOME/homelab/tmp/csky-tools/bin:$PATH
cd "$DST" && python3 $SDK/tools/wm/wm.py build
echo "OTA 镜像: cp $DST/build/temp_node_ota.img ~/homelab/tmp/ota-firmware/ && mosquitto_pub -h 127.0.0.1 -t 'neptune/cmd/ota' -m 'update'"
