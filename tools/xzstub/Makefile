# Builds the ESP8266 xz flasher stub (text.bin + data.bin) and the host decoder test.
# Needs: sudo apt-get install gcc-xtensa-lx106 binutils-xtensa-lx106
CROSS ?= xtensa-lx106-elf-
OUT   ?= build
CFLAGS = -Os -Wall -Wextra -std=gnu11 -mlongcalls -mtext-section-literals -ffunction-sections -fdata-sections \
         -ffreestanding -fno-builtin -fno-asynchronous-unwind-tables -fno-stack-protector

all: $(OUT)/xzstub.text.bin $(OUT)/xzstub.data.bin

$(OUT)/xzstub.elf: xzstub.c lzma_dec.c lzma_dec.h xzstub.ld
	@mkdir -p $(OUT)
	$(CROSS)gcc $(CFLAGS) -nostdlib -Wl,-T,xzstub.ld -Wl,--gc-sections -Wl,-Map,$(OUT)/xzstub.map \
	    -o $@ xzstub.c lzma_dec.c -lgcc

$(OUT)/xzstub.text.bin: $(OUT)/xzstub.elf
	$(CROSS)objcopy -O binary -j .text $< $@
$(OUT)/xzstub.data.bin: $(OUT)/xzstub.elf
	$(CROSS)objcopy -O binary -j .data $< $@
	@$(CROSS)size $<

host-test: host_test.c lzma_dec.c lzma_dec.h
	@mkdir -p $(OUT)
	cc -O2 -Wall -o $(OUT)/host_test host_test.c lzma_dec.c

clean:
	rm -rf $(OUT)
.PHONY: all host-test clean
