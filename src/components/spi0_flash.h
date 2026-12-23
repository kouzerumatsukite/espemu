// SPI0: the flash controller (window 0x60000200) and the host-side flash image accessors.
#pragma once
#include <stdint.h>

#define SPI0           (0x200 / 4)           // word index of SPI0 in peri[]
#define SPI0_CTRL_REG  (SPI0 + 2)
#define SPI0_USER_REG  (SPI0 + 7)
#define IOMUX_CONF_REG (0x800 / 4)         // 0x60000800, IO_MUX_CONF; reads 0x205 after the ROM on a real board
#define IOMUX_CONF_SPI0_SYSCLK 0x100u       // bit 8: Espressif sets it for an 80 MHz flash clock
#define SPI0_CLOCK_REG (SPI0 + 6)           // 0x60000218, SPI_CLOCK

void spi0_reset(void);                       // after the peri[] backing store was cleared
void spi0_icache_read(uint32_t flash_off, uint8_t *dst, uint32_t n, uint64_t start_tick, uint32_t ticks_per_clk);

// APB clocks per SPI0 (flash) clock, measured with hwtest16: after a write to SPI_CLOCK it follows SPI_CLOCK (bit 31 CLK_EQU_SYSCLK
// = /1, else (CLKDIV_PRE bits 30:18 + 1) * (CLKCNT_N bits 17:12 + 1), so 0 = /1, 0x1001 = /2, 0x3043 = /4); after a write to SPI_CTRL
// it follows SPI_CTRL (bit 12 = /1, else bits 11:8 + 1). The boot ROM leaves both set to the header's divider.
uint32_t spi0_clock_div(void);
void spi0_clock_written(uint32_t off);       // after a guest write to SPI0 CTRL (0x208) or CLOCK (0x218)
