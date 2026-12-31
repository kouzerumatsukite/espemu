// Private to the esp32_*.c files.
#pragma once
#include "esp32_periph.h"
#include <string.h>

typedef unsigned __int128 esp32_u128;

// A clock domain counted from the CPU cycle counter: count(cyc) = acc + (cyc - base) * hz / cpu_hz.
struct esp32_dom { uint64_t acc, base; };
extern struct esp32_clk esp32_clk;
extern struct esp32_dom esp32_dom_apb, esp32_dom_rtc;

static inline uint64_t esp32_dom_now(const struct esp32_dom *d, uint32_t hz, uint64_t cyc)
{
    if (cyc < d->base) cyc = d->base;
    return d->acc + (uint64_t)(((esp32_u128)(cyc - d->base) * hz) / esp32_clk.cpu_hz);
}
// First CPU cycle at which the domain count reaches target (>= d->base).
static inline uint64_t esp32_dom_cyc(const struct esp32_dom *d, uint32_t hz, uint64_t target)
{
    if (target <= d->acc) return d->base;
    esp32_u128 n = (esp32_u128)(target - d->acc) * esp32_clk.cpu_hz + hz - 1;
    return d->base + (uint64_t)(n / hz);
}
static inline uint64_t esp32_apb_cyc(uint64_t apb_target) { return esp32_dom_cyc(&esp32_dom_apb, esp32_clk.apb_hz, apb_target); }
static inline uint64_t esp32_rtc_cyc(uint64_t rtc_target) { return esp32_dom_cyc(&esp32_dom_rtc, esp32_clk.rtc_hz, rtc_target); }
// CPU cycles for a count of APB clocks (rounded up) at the present clocks.
static inline uint64_t esp32_apb_to_cyc(uint64_t n)
{
    return (uint64_t)(((esp32_u128)n * esp32_clk.cpu_hz + esp32_clk.apb_hz - 1) / esp32_clk.apb_hz);
}

// Clock source selection inputs (owned by dport/rtc models), recomputed by esp32_clk_update().
struct esp32_clk_cfg {
    uint32_t soc_clk_sel;     // RTC_CNTL CLK_CONF[28:27]: 0 XTAL, 1 PLL, 2 RC 8M, 3 APLL
    uint32_t cpuperiod_sel;   // DPORT CPU_PER_CONF[1:0]: 0 80, 1 160, 2 240 MHz (PLL)
    uint32_t pre_div;         // SYSCON SYSCLK_CONF[9:0]: XTAL divider - 1
    uint32_t rc8m_hz;
};
extern struct esp32_clk_cfg esp32_clk_cfg;
void esp32_clk_update(uint64_t cyc);     // syncs the domains at cyc, then applies esp32_clk_cfg

static inline uint64_t esp32_min(uint64_t a, uint64_t b) { return a < b ? a : b; }

// interrupt source numbers (ETS_*_INTR_SOURCE)
enum {
    ESP32_SRC_TG0_T0 = 14, ESP32_SRC_TG0_T1, ESP32_SRC_TG0_WDT, ESP32_SRC_TG0_LACT,
    ESP32_SRC_TG1_T0, ESP32_SRC_TG1_T1, ESP32_SRC_TG1_WDT, ESP32_SRC_TG1_LACT,
    ESP32_SRC_GPIO = 22, ESP32_SRC_GPIO_NMI = 23, ESP32_SRC_FROM_CPU0 = 24,
    ESP32_SRC_UART0 = 34, ESP32_SRC_UART1, ESP32_SRC_UART2,
    ESP32_SRC_LEDC = 43, ESP32_SRC_EFUSE = 44, ESP32_SRC_RTC = 46,
    ESP32_SRC_I2C0 = 49, ESP32_SRC_I2C1 = 50,
};

// reset causes reported in RTC_CNTL_RESET_STATE
enum { ESP32_RST_POWERON = 1, ESP32_RST_SW = 3, ESP32_RST_DEEPSLEEP = 5, ESP32_RST_TG0WDT_SYS = 7, ESP32_RST_TG1WDT_SYS = 8,
       ESP32_RST_RTCWDT_SYS = 9, ESP32_RST_TGWDT_CPU = 11, ESP32_RST_SW_CPU = 12, ESP32_RST_RTCWDT_CPU = 13,
       ESP32_RST_RTCWDT_RTC = 16 };
void esp32_reset_request(int scope, int cause);
void esp32_rtc_note_reset(int cause);
void esp32_irq_route_changed(int core, int source, int line);

// component init (each registers its windows)
void esp32_dport_init(void);
void esp32_rtc_init(void);
void esp32_uart_init(void);
void esp32_gpio_init(void);
void esp32_timg_init(void);
void esp32_timg_group_reset(int idx, uint64_t cyc);
void esp32_i2c_init(void);
void esp32_ledc_init(void);
void esp32_efuse_init(void);

// matrix state used across files
void esp32_intmatrix_reset(void);
uint32_t esp32_intmatrix_read(uint32_t off);              // DPORT offsets 0xDC..0x32B
int      esp32_intmatrix_write(uint32_t off, uint32_t v); // returns 1 if handled
uint32_t esp32_ledc_level(int signal_idx, uint64_t cyc);  // signal_idx 0..15 (HS0..7, LS0..7); returns -1 (all ones) if not driving
void     esp32_gpio_reevaluate(uint64_t cyc);
