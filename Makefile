# =====================================================================
#  NovaOS -- build system
#
#    make            build build/novaos.img (bootable hard disk image)
#    make run        build and start it in QEMU
#    make clean      remove everything in build/
#
#  Sources live flat in the repository root (that is how the tree is
#  published); everything generated goes to build/.
# =====================================================================

ARCH      ?= i686
CC        := $(shell command -v $(ARCH)-elf-gcc || command -v gcc)
AS        := nasm
LD        := $(shell command -v $(ARCH)-elf-ld || command -v ld)
PYTHON    := python3

BUILD     := build
ROOTFS    := rootfs

TARGET    := $(BUILD)/novaos.img
KERNEL_ELF:= $(BUILD)/kernel.elf
KERNEL_BIN:= $(BUILD)/kernel.bin

# ---- source lists ---------------------------------------------------
K_C_SRCS := $(sort $(wildcard *.c))
K_ASM    := entry.asm isr.asm
K_OBJS   := $(patsubst %.c,$(BUILD)/%.o,$(K_C_SRCS)) \
            $(patsubst %.asm,$(BUILD)/%.o,$(K_ASM))

BOOT_OBJS := $(BUILD)/stage1.bin $(BUILD)/stage2.bin

# ---- compiler flags -------------------------------------------------
INCLUDES := -I.
CFLAGS   := -m32 -std=gnu11 -O2 -g \
            -ffreestanding -fno-pic -fno-pie -fno-stack-protector \
            -fno-builtin -fno-common -fno-omit-frame-pointer \
            -fno-strict-aliasing \
            -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
            -Wno-sign-compare -Wno-discarded-qualifiers \
            -Wno-array-bounds \
            $(INCLUDES)

ASFLAGS  := -f elf32
LDFLAGS  := -m elf_i386 -T link.ld -nostdlib

# =====================================================================
.PHONY: all run clean rootfs image dirs

all: $(TARGET)

dirs:
	@mkdir -p $(BUILD)

# ---- boot sectors ---------------------------------------------------
$(BUILD)/stage1.bin: stage1.asm | dirs
	$(AS) -f bin $< -o $@

$(BUILD)/stage2.bin: stage2.asm | dirs
	$(AS) -f bin $< -o $@

# ---- kernel ---------------------------------------------------------
$(BUILD)/%.o: %.c | dirs
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.asm | dirs
	$(AS) $(ASFLAGS) $< -o $@

$(KERNEL_ELF): $(K_OBJS)
	$(LD) $(LDFLAGS) $(K_OBJS) -o $@

$(KERNEL_BIN): $(KERNEL_ELF)
	objcopy -O binary $< $@

# ---- file system ----------------------------------------------------
rootfs:
	$(PYTHON) genrootfs.py

$(BUILD)/novafs.img: rootfs | dirs
	$(PYTHON) mkfs.py $(ROOTFS) $@ 256

# ---- disk image -----------------------------------------------------
#   LBA 0        stage 1 (MBR)
#   LBA 1..63    stage 2
#   LBA 64       kernel header
#   LBA 65..     kernel
#   LBA 1024..   NovaFS image
image: $(BOOT_OBJS) $(KERNEL_BIN) $(BUILD)/novafs.img
	$(PYTHON) mkimage.py \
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
