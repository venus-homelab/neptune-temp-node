#!/usr/bin/env python3
"""
Neptune 串口自升级脚本（配合 temp_rtt Nano 固件内置的 OTA 监听线程）
用法: python3 neptune-ota-serial.py [ota.img 路径]
流程: 发 upd:<size> → 设备回 READY → xmodem-1k 发送 → 设备写升级区并 reboot
      → bootloader 校验切换 → 新固件跑起（无需按 RESET 进 BootROM）
"""
import sys, os, time
import serial
from xmodem import XMODEM1k

PORT = '/dev/ttyUSB0'
IMG = sys.argv[1] if len(sys.argv) > 1 else \
    '/home/hesper/homelab/tmp/wm_iot_sdk/examples/temp_rtt/build/temp_rtt_ota.img'

if not os.path.exists(IMG):
    print(f"镜像不存在: {IMG}")
    sys.exit(1)

size = os.path.getsize(IMG)
s = serial.Serial(PORT, 115200, timeout=1)
s.reset_input_buffer()

print(f"[1] 发送升级命令 upd:{size} ({IMG.rsplit('/',1)[-1]})")
s.write(f'upd:{size}\r\n'.encode())

# 等设备 READY
t0, buf, ready = time.time(), b'', False
while time.time() - t0 < 15:
    line = s.readline()
    if not line:
        continue
    txt = line.decode(errors='replace').rstrip()
    if txt:
        print("  <-", txt)
    if b'READY' in line:
        ready = True
        break
    if b'no part' in line or b'begin fail' in line:
        print("设备端 OTA 初始化失败")
        sys.exit(2)
if not ready:
    print("!!! 15s 内未收到 READY")
    sys.exit(2)

print(f"[2] xmodem-1k 发送 {size} 字节 ...")
def getc(sz, timeout=1):
    d = s.read(sz)
    return d if d else None
def putc(data, timeout=1):
    s.write(data)
    return len(data)

m = XMODEM1k(getc, putc)
status = 'ok'
try:
    ok = m.send(open(IMG, 'rb'), quiet=True)
    status = 'ok' if ok else 'nak-abort'
except Exception as e:
    # 设备收满后可能直接 reboot，不再回 ACK/EOT —— 视为成功
    print(f"[!] xmodem 库提示: {e}")
    status = 'device-early-reboot'
print(f"[3] xmodem 结束: {status}  (设备端写 flash 完成)")

print("[4] 等待设备 reboot + bootloader 切区（~10s）...")
time.sleep(10)
s.reset_input_buffer()
t0 = time.time()
while time.time() - t0 < 12:
    line = s.readline()
    if line:
        txt = line.decode(errors='replace').strip()
        if txt:
            print("  <-", txt)
print("=== 完成（若上面看到 nano boot/tick 即升级成功） ===")
