#!/bin/bash
# W800 Neptune RT-Thread Nano 顺序构建（绕开 make 依赖玄学，输出逐文件可控）
set -e
TOOLCHAIN=${TOOLCHAIN:-$HOME/homelab/tmp/csky-tools/bin}
CROSS=$TOOLCHAIN/csky-elfabiv2
OUT=Obj
mkdir -p $OUT
CFLAGS="-mcpu=ck804ef -mhard-float -DGCC_COMPILE=1 -DTLS_CONFIG_CPU_XT804=1 -O2 -g3 -Wall -ffunction-sections -fdata-sections"
INC="-Iapp/inc -Iapp/inc/compat -Iinclude -Iinclude/arch/xt804 -Iinclude/arch/xt804/csi_core -Iinclude/arch/xt804/csi_dsp -Iinclude/driver -Irt-thread/include -Irt-thread/include/libc -Irt-thread/bsp -Irt-thread/components/finsh -Irt-thread/components/device"
LDFLAGS="-mcpu=ck804ef -mhard-float -nostartfiles -Wl,--gc-sections -Wl,-zmax-page-size=1024 -T ld/W800/gcc_csky.ld"

echo "=== 编译 C ==="
fail=0
for f in rt-thread/src/*.c rt-thread/libcpu/cky/x804/cpu.c \
         rt-thread/components/finsh/*.c rt-thread/components/device/*.c \
         platform/arch/xt804/bsp/board_init.c platform/arch/xt804/bsp/system.c \
         platform/arch/xt804/bsp/trap_c.c platform/arch/xt804/libc/libc_port.c rt-thread/bsp/board.c \
         platform/drivers/*.c app/src/*.c; do
  o=$OUT/$(echo $f | tr '/' '_'); o=${o%.c}.o
  if ! $CROSS-gcc $CFLAGS $INC -c "$f" -o "$o"; then echo "!!! FAIL: $f"; fail=1; fi
done
echo "=== 编译汇编 ==="
for f in rt-thread/libcpu/cky/x804/context_x804.s platform/arch/xt804/bsp/startup.S platform/arch/xt804/bsp/vectors.S; do
  o=$OUT/$(echo $f | tr '/' '_'); o=${o%.s}.o; o=${o%.S}.o
  printf '\n' >> "$f"   # 补文件尾换行（消警告）
  if ! $CROSS-gcc -mcpu=ck804ef -mhard-float $INC -c "$f" -o "$o"; then echo "!!! FAIL: $f"; fail=1; fi
done
[ $fail -eq 1 ] && { echo "=== 存在编译失败，停止 ==="; exit 1; }
echo "=== 链接 ==="
$CROSS-gcc $LDFLAGS $OUT/*.o -L lib/W806 -ldsp -o $OUT/w800_rtt.elf
$CROSS-size $OUT/w800_rtt.elf
$CROSS-objcopy -O binary $OUT/w800_rtt.elf $OUT/w800_rtt.bin
echo "=== 完成: $OUT/w800_rtt.bin ==="
