CC          ?= arc-linux-gcc
OBJCOPY     ?= arc-linux-objcopy

# Bare-metal ARC600 firmware flags
FW_CFLAGS   = -mcpu=arc600 -mno-atomic -Os -Wall -Wextra -ffreestanding -fno-builtin
FW_LDFLAGS  = -nostartfiles -nostdlib -T arc600_build.ld

# Linux host user-space tool flags
HOST_CFLAGS = -O2 -Wall -Wextra

TARGET_FW   = tb100_sp_fw_oss
TARGET_TOOL = sp_mbox_test

all: $(TARGET_FW).hex $(TARGET_TOOL)

$(TARGET_FW).elf: crt0.S sp_fw.c arc600_build.ld
	$(CC) $(FW_CFLAGS) $(FW_LDFLAGS) crt0.S sp_fw.c -o $@

$(TARGET_FW).hex: $(TARGET_FW).elf
	$(OBJCOPY) -O ihex $< $@

$(TARGET_TOOL): sp_mbox_test.c
	$(CC) $(HOST_CFLAGS) $< -o $@

clean:
	rm -f $(TARGET_FW).elf $(TARGET_FW).hex $(TARGET_TOOL)

.PHONY: all clean
