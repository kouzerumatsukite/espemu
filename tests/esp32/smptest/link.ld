/* smptest: everything in RAM so the ROM bootloader of QEMU (and esp32emu) can run it. */
ENTRY(call_start_cpu0)
MEMORY
{
  iram (RX) : org = 0x40080000, len = 0x10000
  dram (RW) : org = 0x3FFB0000, len = 0x20000
}
SECTIONS
{
  .iram0.text : ALIGN(4) { *(.literal .text .literal.* .text.*) } > iram
  .dram0.data : ALIGN(4) { *(.rodata .rodata.* .data .data.*) } > dram
  .dram0.bss (NOLOAD) : ALIGN(8) { *(.bss .bss.* COMMON) } > dram
}
PROVIDE( ets_printf = 0x40007d54 );
PROVIDE( ets_set_appcpu_boot_addr = 0x4000689c );
