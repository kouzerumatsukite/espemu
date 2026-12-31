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

// SPI2/SPI3 and I2S0/I2S1 are x32 devices: src/components/esp32_{spi,i2s}.c, registered in dev32.c.

// ---- register access ----
uint32_t x32_peri_read(uint32_t a, uint32_t pc)
{
    { uint32_t cv; if (x32_cache_reg_read(a, &cv)) return cv; }                    // cache control, flash MMU tables
    { uint32_t dv; if (x32_dev_read(a, pc, &dv)) return dv; }
    (void)pc;
    return R(a);
}

void x32_peri_write(uint32_t a, uint32_t v, uint32_t pc)
{
    if (x32_cache_reg_write(a, v)) return;
    if (x32_dev_write(a, v, pc)) return;
    R(a) = v;
}

void x32_peri_reset(void)
{
    x32_dev_init_all();
    memset(regs, 0, sizeof regs);
    x32_dev_reset_all(true);
}

int x32_wdt_resets = 1;
int x32_last_reset = 1;

void x32_peri_reboot(void)
{
    memset(regs, 0, sizeof regs);
    x32_dev_reset_all(false);
}
