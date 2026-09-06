# =====================================================================
#  NovaOS -- build system
#
#    make            build build/novaos.img (bootable hard disk image)
#    make run        build and start it in QEMU
#    make clean      remove everything in build/
# =====================================================================

ARCH      ?= i686
CC        := $(shell command -v $(ARCH)-elf-gcc || command -v gcc)
AS        := nasm
LD        := $(shell command -v $(ARCH)-elf-ld || command -v ld)
PYTHON    := python3

BUILD     := build
BOOT      := boot
KERNEL    := kernel
TOOLS     := tools
ROOTFS    := rootfs

TARGET    := $(BUILD)/novaos.img
KERNEL_ELF:= $(BUILD)/kernel.elf
KERNEL_BIN:= $(BUILD)/kernel.bin

# ---- source lists ---------------------------------------------------
K_C_SRCS := $(sort $(wildcard $(KERNEL)/*.c))
K_ASM    := $(KERNEL)/entry.asm $(KERNEL)/isr.asm
K_OBJS   := $(patsubst $(KERNEL)/%.c,$(BUILD)/%.o,$(K_C_SRCS)) \
            $(patsubst $(KERNEL)/%.asm,$(BUILD)/%.o,$(K_ASM))

BOOT_OBJS := $(BUILD)/stage1.bin $(BUILD)/stage2.bin

# ---- compiler flags -------------------------------------------------
INCLUDES := -I$(KERNEL)
CFLAGS   := -m32 -std=gnu11 -O2 -g \
            -ffreestanding -fno-pic -fno-pie -fno-stack-protector \
            -fno-builtin -fno-common -fno-omit-frame-pointer \
            -fno-strict-aliasing \
            -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
            -Wno-sign-compare -Wno-discarded-qualifiers \
            -Wno-array-bounds \
            $(INCLUDES)

ASFLAGS  := -f elf32
LDFLAGS  := -m elf_i386 -T $(KERNEL)/link.ld -nostdlib

# =====================================================================
.PHONY: all run clean rootfs image dirs

all: $(TARGET)

dirs:
	@mkdir -p $(BUILD)

# ---- boot sectors ---------------------------------------------------
$(BUILD)/stage1.bin: $(BOOT)/stage1.asm | dirs
	$(AS) -f bin $< -o $@

$(BUILD)/stage2.bin: $(BOOT)/stage2.asm | dirs
	$(AS) -f bin $< -o $@

# ---- kernel ---------------------------------------------------------
$(BUILD)/%.o: $(KERNEL)/%.c | dirs
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: $(KERNEL)/%.asm | dirs
	$(AS) $(ASFLAGS) $< -o $@

$(KERNEL_ELF): $(K_OBJS)
	$(LD) $(LDFLAGS) $(K_OBJS) -o $@

$(KERNEL_BIN): $(KERNEL_ELF)
	objcopy -O binary $< $@

# ---- file system ----------------------------------------------------
rootfs:
	$(PYTHON) $(TOOLS)/genrootfs.py

$(BUILD)/novafs.img: rootfs | dirs
	$(PYTHON) $(TOOLS)/mkfs.py $(ROOTFS) $@ 256

# ---- disk image -----------------------------------------------------
#   LBA 0        stage 1 (MBR)
#   LBA 1..63    stage 2
#   LBA 64       kernel header
#   LBA 65..     kernel
#   LBA 1024..   NovaFS image
image: $(BOOT_OBJS) $(KERNEL_BIN) $(BUILD)/novafs.img
	$(PYTHON) $(TOOLS)/mkimage.py \
	    --stage1 $(BUILD)/stage1.bin \
	    --stage2 $(BUILD)/stage2.bin \
	    --kernel $(KERNEL_BIN) \
	    --novafs $(BUILD)/novafs.img \
	    --out $(TARGET)

$(TARGET): image

run: $(TARGET)
	qemu-system-i386 -drive file=$(TARGET),format=raw \
	    -m 256 -serial stdio -net nic,model=rtl8139 -net user

run-nographic: $(TARGET)
	qemu-system-i386 -drive file=$(TARGET),format=raw \
	    -m 256 -serial stdio -display none

clean:
	rm -rf $(BUILD)
	rm -rf $(ROOTFS)
