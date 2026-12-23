/* Layout of the xz flasher stub: code in IRAM, data and bss in DRAM (same region the esptool stub uses). */
ENTRY(stub_main)
MEMORY
{
    iram : ORIGIN = 0x40100000, LENGTH = 0x8000
    dram : ORIGIN = 0x3FFE8100, LENGTH = 0x11F00
}
PROVIDE(ets_isr_attach = 0x40000f88);
PROVIDE(ets_isr_unmask = 0x40000fa8);
PROVIDE(ets_delay_us   = 0x40002ecc);
PROVIDE(uart_div_modify = 0x400039d8);
PROVIDE(SelectSpiFunction = 0x40003f58);
PROVIDE(spi_flash_attach  = 0x40004644);
PROVIDE(SPIUnlock      = 0x40004878);
PROVIDE(SPIEraseBlock  = 0x400049b4);
PROVIDE(SPIEraseSector = 0x40004a00);
PROVIDE(SPIWrite       = 0x40004a4c);
PROVIDE(SPIRead        = 0x40004b1c);
PROVIDE(SPIParamCfg    = 0x40004c2c);
SECTIONS
{
    .text : ALIGN(4) { *(.text.entry) *(.text .text.*) *(.literal .literal.*) } > iram
    .data : ALIGN(4) { *(.rodata .rodata.*) *(.data .data.*) } > dram
    .bss (NOLOAD) : ALIGN(4) { _bss_start = .; *(.bss .bss.* COMMON) . = ALIGN(4); _bss_end = .; } > dram
    /DISCARD/ : { *(.comment) *(.xtensa.info) *(.xt.*) *(.eh_frame*) }
}
