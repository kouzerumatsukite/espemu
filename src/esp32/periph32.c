// Classic ESP32 peripherals at the level bare-metal images need: UART0 with FIFO timing, the clock
// registers (RTC_CNTL, DPORT, APB_CTRL), the PRO CPU flash MMU table and cache enable, GPIO output,
// and SPI2/SPI3 transfers with their busy time. Every other register reads back what was written.
// Register offsets: ESP32 TRM v4.x and ESP-IDF soc/esp32/include/soc/*_reg.h.
#include "esp32.h"
#include "x32_internal.h"
#include <string.h>
#include "components/esp32_spi.h"
#include "components/esp32_i2s.h"

FILE *x32_uart_out;
static uint32_t regs[X32_PERI_SIZE / 4];
#define R(a) regs[((a) - X32_PERI_BASE) >> 2]

// ---- UART0 ----
#define UART0 0x3FF40000u
static uint32_t tx_cnt;          // bytes in the TX FIFO (including the one being shifted out)
static uint64_t tx_done_tick;    // tick at which the byte now shifting out has left
static uint8_t rx_buf[4096];
static size_t rx_head, rx_len;

static uint64_t uart_byte_ticks(void)
{
    uint32_t div = R(UART0 + 0x14);
    uint32_t whole = div & 0xFFFFF, frac = (div >> 20) & 0xF;
    if (!whole) whole = 1;
    uint32_t apb = XE.apb_mhz ? XE.apb_mhz : 80;
    // 10 bit times (8N1) of (whole + frac/16) APB cycles each, in 480 MHz ticks.
    return (uint64_t)10 * (whole * 16 + frac) * 480 / (16ull * apb);
}

static void uart_update(void)
{
    while (tx_cnt && XE.tick >= tx_done_tick) {
        tx_cnt--;
        if (tx_cnt) tx_done_tick += uart_byte_ticks();
    }
}

static void uart_push(uint8_t c)
{
    uart_update();
    if (tx_cnt >= 128) return;                  // FIFO full: the byte is lost, as on the chip
    if (!tx_cnt) tx_done_tick = XE.tick + uart_byte_ticks();
    tx_cnt++;
    if (x32_uart_out) { fputc(c, x32_uart_out); if (c == '\n') fflush(x32_uart_out); }
}

void x32_uart_tx(uint8_t c)
{
    uart_update();
    if (tx_cnt >= 128) {   // the ROM waits for room
        uint64_t wait_ticks = tx_done_tick > XE.tick ? tx_done_tick - XE.tick : 0;
        x32_add_cycles((wait_ticks + XE.tpc - 1) / XE.tpc, X32_C_ROM);
    }
    uart_push(c);
}

void x32_uart_rx_push(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n && rx_len < sizeof rx_buf; i++) rx_buf[(rx_head + rx_len++) % sizeof rx_buf] = p[i];
}

// ---- clocks ----
static void clock_update(void)
{
    uint32_t sel = (R(0x3FF48070) >> 27) & 3;
    uint32_t cpu, apb;
    if (sel == 1) {                                     // PLL
        uint32_t ps = R(0x3FF0003C) & 3;
        cpu = ps == 2 ? 240 : ps == 1 ? 160 : 80;
        apb = 80;
    } else if (sel == 0) {                              // XTAL / (PRE_DIV + 1)
        cpu = XE.xtal_mhz / ((R(0x3FF66000) & 0x3FF) + 1);
        apb = cpu;
    } else { cpu = 8; apb = 8; }                         // RC_FAST / APLL (not used by bare-metal images)
    if (!cpu) cpu = 1;
    if (cpu != XE.cpu_mhz || apb != XE.apb_mhz) {
        if (!x32_quiet) x32_log("CPU clock %u MHz, APB %u MHz (cycle %llu)", cpu, apb, (unsigned long long)XE.cycles);
        x32_set_clock(cpu, apb);
    }
}

// ---- SPI2 (HSPI) / SPI3 (VSPI) / I2S0 / I2S1: src/components/esp32_{spi,i2s,dma}.c ----
// The models use the shared host interface; time is XE.tick (480 ticks per us), DMA reads/writes SRAM through x32_ram_ptr.
static struct esp32_spi spi_m[2];
static struct esp32_i2s i2s_m[2];
int x32_irq_level[64];                      // level of each ETS interrupt source; the interrupt matrix reads it
uint64_t x32_spi_bytes(int n) { return spi_m[n & 1].tx_bytes_total; }

static uint32_t h_rd32(void *c, uint32_t a) { (void)c; uint8_t *p = x32_ram_ptr(a, 4); uint32_t v = 0; if (p) memcpy(&v, p, 4); return v; }
static void h_wr32(void *c, uint32_t a, uint32_t v) { (void)c; uint8_t *p = x32_ram_ptr(a, 4); if (p) memcpy(p, &v, 4); }
static uint64_t h_now(void *c) { (void)c; return XE.tick; }
static uint64_t h_apb(void *c, uint64_t n) { (void)c; return n * 480 / (XE.apb_mhz ? XE.apb_mhz : 80); }
static void h_irq(void *c, int src, int lvl) { (void)c; if (src >= 0 && src < 64) x32_irq_level[src] = lvl; }
static const struct esp32_host periph_host = { .tick_hz = 480000000ull, .rd32 = h_rd32, .wr32 = h_wr32, .now = h_now, .apb_to_ticks = h_apb, .irq = h_irq };

// Bring the models up to XE.tick: finished transfers clear SPI_USR, I2S words leave and DMA descriptors close.
static void periph_sync(void)
{
    for (int i = 0; i < 2; i++) { esp32_spi_event(&spi_m[i], XE.tick); esp32_i2s_event(&i2s_m[i], XE.tick); }
}
uint64_t x32_periph_due(void)
{
    uint64_t d = UINT64_MAX;
    for (int i = 0; i < 2; i++) {
        uint64_t a = esp32_spi_due(&spi_m[i]), b = esp32_i2s_due(&i2s_m[i]);
        if (a < d) d = a;
        if (b < d) d = b;
    }
    return d;
}
void x32_periph_event(void) { periph_sync(); }
struct esp32_spi *x32_spi_model(int bus) { return &spi_m[bus == 3]; }
struct esp32_i2s *x32_i2s_model(int port) { return &i2s_m[port & 1]; }

int x32_gpio_level(int pin)             // level of a GPIO as its output register says (outputs only; inputs read high, inferred pull-up)
{
    uint32_t out, en;
    if (pin < 0) return 1;
    if (pin < 32) { out = R(0x3FF44004); en = R(0x3FF44020); return (out & en) >> pin & 1 || !(en >> pin & 1); }
    out = R(0x3FF44010); en = R(0x3FF4402C);
    return (out & en) >> (pin - 32) & 1 || !(en >> (pin - 32) & 1);
}

// -1: not a model register; else which model: 0/1 SPI2/SPI3, 2/3 I2S0/I2S1
static int model_of(uint32_t a, uint32_t *off)
{
    if (a - 0x3FF64000u < 0x200u) { *off = a - 0x3FF64000u; return 0; }
    if (a - 0x3FF65000u < 0x200u) { *off = a - 0x3FF65000u; return 1; }
    if (a - 0x3FF4F000u < 0x100u) { *off = a - 0x3FF4F000u; return 2; }
    if (a - 0x3FF6D000u < 0x100u) { *off = a - 0x3FF6D000u; return 3; }
    return -1;
}

// ---- register access ----
uint32_t x32_peri_read(uint32_t a, uint32_t pc)
{
    if (a - 0x3FF10000u < 0x400u) return XE.mmu[(a - 0x3FF10000u) >> 2];          // PRO CPU flash MMU table
    if (a == UART0 + 0x00) {                                                       // RX FIFO
        if (!rx_len) return 0;
        uint8_t c = rx_buf[rx_head]; rx_head = (rx_head + 1) % sizeof rx_buf; rx_len--;
        return c;
    }
    if (a == UART0 + 0x1C) { uart_update(); return (tx_cnt << 16) | (rx_len > 128 ? 128 : (uint32_t)rx_len); }
    if (a == 0x3FF4403Cu) {                                                        // GPIO_IN: outputs read back, inputs high (pulled up, inferred)
        uint32_t en = R(0x3FF44020);
        return (R(0x3FF44004) & en) | ~en;
    }
    if (a == 0x3FF44040u) { uint32_t en = R(0x3FF4402C); return ((R(0x3FF44010) & en) | ~en) & 0xFF; }
    uint32_t off;
    int m = model_of(a, &off);
    if (m >= 0) {
        periph_sync();
        return m < 2 ? esp32_spi_read(&spi_m[m], off) : esp32_i2s_read(&i2s_m[m - 2], off);
    }
    (void)pc;
    return R(a);
}

void x32_peri_write(uint32_t a, uint32_t v, uint32_t pc)
{
    (void)pc;
    if (a - 0x3FF10000u < 0x400u) { XE.mmu[(a - 0x3FF10000u) >> 2] = (uint16_t)(v & 0x1FF); return; }
    if (a == UART0 + 0x00) { uart_push((uint8_t)v); return; }
    uint32_t moff;
    int m = model_of(a, &moff);
    if (m >= 0) {
        periph_sync();
        if (m < 2) esp32_spi_write(&spi_m[m], moff, v); else esp32_i2s_write(&i2s_m[m - 2], moff, v);
        return;
    }
    switch (a) {
    case 0x3FF44008u: R(0x3FF44004) |= v; return;           // GPIO_OUT_W1TS
    case 0x3FF4400Cu: R(0x3FF44004) &= ~v; return;          // GPIO_OUT_W1TC
    case 0x3FF44014u: R(0x3FF44010) |= v & 0xFF; return;
    case 0x3FF44018u: R(0x3FF44010) &= ~v; return;
    case 0x3FF44024u: R(0x3FF44020) |= v; return;           // GPIO_ENABLE_W1TS
    case 0x3FF44028u: R(0x3FF44020) &= ~v; return;
    case 0x3FF44030u: R(0x3FF4402C) |= v & 0xFF; return;
    case 0x3FF44034u: R(0x3FF4402C) &= ~v; return;
    case 0x3FF40000u + 0x14: R(a) = v; return;              // UART0 CLKDIV
    }
    R(a) = v;
    if (a == 0x3FF48070u || a == 0x3FF0003Cu || a == 0x3FF66000u) clock_update();
    else if (a == 0x3FF00040u) { XE.cache_on = (v >> 3) & 1; if (v & 0x10) x32_cache_flush(); }   // DPORT_PRO_CACHE_CTRL: enable, flush
}

void x32_peri_reset(void)
{
    memset(regs, 0, sizeof regs);
    for (int i = 0; i < 2; i++) { esp32_spi_init(&spi_m[i], 2 + i, &periph_host); esp32_i2s_init(&i2s_m[i], i, &periph_host); }
    memset(x32_irq_level, 0, sizeof x32_irq_level);
    tx_cnt = 0; rx_head = rx_len = 0;
    // State after the ESP-IDF second-stage bootloader (inferred from ESP-IDF v4.4 bootloader_clock / rtc_clk code):
    R(0x3FF48070) = 1u << 27;                         // RTC_CNTL_CLK_CONF: SOC_CLK_SEL = PLL
    R(0x3FF0003C) = 0;                                // DPORT_CPU_PER_CONF: 80 MHz
    R(0x3FF480B0) = XE.xtal_mhz | (XE.xtal_mhz << 16);   // RTC_XTAL_FREQ_REG
    R(0x3FF480B4) = (80000000u >> 12) | ((80000000u >> 12) << 16);   // RTC_APB_FREQ_REG
    R(0x3FF00040) = 1u << 3;                          // DPORT_PRO_CACHE_CTRL: cache enabled
    R(UART0 + 0x14) = 80000000u / 115200u | ((80000000u * 16u / 115200u) & 0xF) << 20;   // CLKDIV for 115200 baud at APB 80 MHz
    R(UART0 + 0x20) = 0x0800001C;                     // CONF0 reset value
    XE.cache_on = true;
}
