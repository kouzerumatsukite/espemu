/* selftest: IRAM code + data, flash code (.text) and rodata. */
ENTRY(call_start_cpu0)
MEMORY
{
  iram (RX) : org = 0x40080000, len = 0x20000
  dram (RW) : org = 0x3FFB0000, len = 0x2C200
  drom (R)  : org = 0x3F400020, len = 0x3FFFE0
  irom (RX) : org = 0x400D0020, len = 0x3FFFE0
}
SECTIONS
{
  .iram0.text : ALIGN(4) { *(.iram1 .iram1.*) } > iram
  .dram0.data : ALIGN(4) { *(.data .data.*) } > dram
  .dram0.bss (NOLOAD) : ALIGN(8) { *(.bss .bss.* COMMON) } > dram
  .flash.rodata : ALIGN(4) { *(.rodata .rodata.*) } > drom
  .flash.text : ALIGN(4) { *(.literal .text .literal.* .text.*) } > irom
}
PROVIDE( ets_delay_us = 0x40008534 );
PROVIDE( ets_update_cpu_frequency_rom = 0x40008550 );
PROVIDE( rom_i2c_writeReg = 0x400041a4 );
PROVIDE( ets_printf = 0x40007d54 );
PROVIDE( rom_memcpy = 0x4000c2c8 );
PROVIDE( rom_memset = 0x4000c44c );
