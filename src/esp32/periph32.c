// Classic ESP32 peripherals that are not devices yet: the PRO CPU flash MMU table and SPI2/SPI3 transfers with their busy time.
// Every other register reads back what was written. Clocks, UART, GPIO, timers, RTC_CNTL, I2C, LEDC and eFuse are devices
// (devlib32.c over src/components/esp32_*.c).
// Register offsets: ESP32 TRM v4.x and ESP-IDF soc/esp32/include/soc/*_reg.h.
#include "esp32.h"
#include "x32_internal.h"
#include "dev32.h"
#include <string.h>

static uint32_t regs[X32_PERI_SIZE / 4];
#define R(a) regs[((a) - X32_PERI_BASE) >> 2]

// ---- SPI2 (HSPI) / SPI3 (VSPI) ----
typedef struct { uint64_t busy_until; uint64_t bytes, transfers; } spi_t;
static spi_t spi[2];
uint64_t x32_spi_bytes(int n) { return spi[n & 1].bytes; }

static void spi_start(uint32_t base, int n)
{
    uint32_t clk = R(base + 0x18), apb = XE.apb_mhz ? XE.apb_mhz : 80;
    uint64_t div = (clk & (1u << 31)) ? 1 : (uint64_t)(((clk >> 18) & 0x1FFF) + 1) * (((clk >> 12) & 0x3F) + 1);
    uint32_t user = R(base + 0x1C);
    uint64_t bits = 0;
    if (user & (1u << 27)) bits += (R(base + 0x28) & 0xFFFFFF) + 1;      // MOSI
    if (user & (1u << 28)) bits += (R(base + 0x2C) & 0xFFFFFF) + 1;      // MISO
    if (user & (1u << 31)) bits += ((R(base + 0x24) >> 28) & 0xF) + 1;   // command
    if (user & (1u << 30)) bits += ((R(base + 0x20) >> 26) & 0x3F) + 1;  // address
    if (user & (1u << 29)) bits += (R(base + 0x20) & 0xFF) + 1;          // dummy
    // A transfer takes its bits at the SPI clock plus a few APB cycles to start (inferred).
    uint64_t ticks = (bits * div + 8) * 480 / apb;
    spi[n].busy_until = XE.tick + ticks;
    spi[n].bytes += ((user & (1u << 27)) ? ((R(base + 0x28) & 0xFFFFFF) + 1) : 0) / 8;
    spi[n].transfers++;
}

// ---- register access ----
uint32_t x32_peri_read(uint32_t a, uint32_t pc)
{
    { uint32_t cv; if (x32_cache_reg_read(a, &cv)) return cv; }                    // cache control, flash MMU tables
    { uint32_t dv; if (x32_dev_read(a, pc, &dv)) return dv; }
    if (a == 0x3FF64000u || a == 0x3FF65000u) {                                    // SPI_CMD: USR stays set while busy
        int n = a == 0x3FF65000u;
        uint32_t v = R(a);
        if (XE.tick < spi[n].busy_until) v |= 1u << 18; else v &= ~(1u << 18);
        return v;
    }
    (void)pc;
    return R(a);
}

void x32_peri_write(uint32_t a, uint32_t v, uint32_t pc)
{
    if (x32_cache_reg_write(a, v)) return;
    if (x32_dev_write(a, v, pc)) return;
    R(a) = v;
    if (a >= 0x3FF0002Cu && a <= 0x3FF00038u) x32_appcpu_ctrl_written();                    // DPORT_APPCPU_CTRL_A..D: start / stop the APP CPU
    if ((a == 0x3FF64000u || a == 0x3FF65000u) && (v & (1u << 18))) spi_start(a, a == 0x3FF65000u);
}

void x32_peri_reset(void)
{
    x32_dev_init_all();
    memset(regs, 0, sizeof regs);
    memset(spi, 0, sizeof spi);
    x32_dev_reset_all(true);
}
