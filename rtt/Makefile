## W800 Neptune — RT-Thread Nano 移植构建（Linux / csky-elfabiv2）
## 源自 awesomeoy/w806-rtt-nano（W806）改造：链接布局改 W800、LED 改 PB8
TOOLCHAIN ?= $(HOME)/homelab/tmp/csky-tools/bin
CROSS     = $(TOOLCHAIN)/csky-elfabiv2-
CC       = $(CROSS)gcc
AS       = $(CROSS)gcc
LD       = $(CROSS)gcc
SIZE     = $(CROSS)size
OBJCOPY  = $(CROSS)objcopy

BUILDDIR = Obj
TARGET   = w800_rtt

# W800 flash 布局：bootloader 0x0~0xF400，app XIP 0x0800F400 起
CFLAGS  = -mcpu=ck804ef -mhard-float -DGCC_COMPILE=1 -DTLS_CONFIG_CPU_XT804=1 \
          -O2 -g3 -Wall -ffunction-sections -fdata-sections -c
ASFLAGS = -mcpu=ck804ef -mhard-float -Wa,--gdwarf2 -c $(INC)
LDFLAGS = -mcpu=ck804ef -mhard-float -nostartfiles -Wl,--gc-sections \
          -Wl,-zmax-page-size=1024 -T ld/W800/gcc_csky.ld
LIBS    = -L lib/W800 -ldsp

INC = -Iapp/inc -Iapp/inc/compat \
      -Iinclude -Iinclude/arch/xt804 -Iinclude/arch/xt804/csi_core \
      -Iinclude/arch/xt804/csi_dsp -Iinclude/driver \
      -Irt-thread/include -Irt-thread/include/libc -Irt-thread/bsp \
      -Irt-thread/components/finsh -Irt-thread/components/device

# ---- 源文件 ----
CORE_SRC   = $(wildcard rt-thread/src/*.c)
X804_CSRC  = rt-thread/libcpu/cky/x804/cpu.c
X804_ASRC  = rt-thread/libcpu/cky/x804/context_x804.s
FINSH_SRC  = $(wildcard rt-thread/components/finsh/*.c)
DEVICE_SRC = rt-thread/components/device/device.c
BSP_CSRC   = $(filter-out %contex_test.c, $(wildcard platform/arch/xt804/bsp/*.c))
BSP_ASRC   = platform/arch/xt804/bsp/startup.S platform/arch/xt804/bsp/vectors.S
LIBC_SRC   = platform/arch/xt804/libc/libc_port.c
DRV_SRC    = $(wildcard platform/drivers/*.c)
APP_SRC    = $(wildcard app/src/*.c)

CSRC = $(CORE_SRC) $(X804_CSRC) $(FINSH_SRC) $(DEVICE_SRC) \
       $(filter-out $(BSP_ASRC),$(BSP_CSRC)) $(LIBC_SRC) $(DRV_SRC) $(APP_SRC)
SSRC = $(X804_ASRC) $(BSP_ASRC)

OBJ = $(patsubst %.c,$(BUILDDIR)/%.o,$(CSRC)) $(patsubst %.s,$(BUILDDIR)/%.o,$(SSRC)) \
      $(patsubst %.S,$(BUILDDIR)/%.o,$(SSRC))

all: $(BUILDDIR)/$(TARGET).bin
	@$(SIZE) $(BUILDDIR)/$(TARGET).elf

$(BUILDDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	@echo "CC     $<"; $(CC) $(CFLAGS) $(INC) $< -o $@

$(BUILDDIR)/%.o: %.s
	@mkdir -p $(dir $@)
	@echo "AS     $<"; $(AS) $(ASFLAGS) $< -o $@

$(BUILDDIR)/%.o: %.S
	@mkdir -p $(dir $@)
	@echo "AS     $<"; $(AS) $(ASFLAGS) $< -o $@

$(BUILDDIR)/$(TARGET).elf: $(OBJ)
	@echo "LINK   $@"; $(LD) $(LDFLAGS) $^ $(LIBS) -o $@

$(BUILDDIR)/$(TARGET).bin: $(BUILDDIR)/$(TARGET).elf
	$(OBJCOPY) -O binary $< $@

clean:
	rm -rf $(BUILDDIR)

.PHONY: all clean
