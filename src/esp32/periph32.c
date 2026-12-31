// Classic ESP32 peripherals at the level bare-metal images need: UART0 with FIFO timing, the clock
// registers (RTC_CNTL, DPORT, APB_CTRL), the PRO CPU flash MMU table and cache enable, GPIO output,
// and SPI2/SPI3 transfers with their busy time. Every other register reads back what was written.
// Register offsets: ESP32 TRM v4.x and ESP-IDF soc/esp32/include/soc/*_reg.h.
#include "esp32.h"
#include "x32_internal.h"
#include "dev32.h"
#include <string.h>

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
    { uint32_t dv; if (x32_dev_read(a, pc, &dv)) return dv; }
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
    if (x32_dev_write(a, v, pc)) return;
    if (a - 0x3FF10000u < 0x400u) { XE.mmu[(a - 0x3FF10000u) >> 2] = (uint16_t)(v & 0x1FF); return; }
    if (a == UART0 + 0x00) { uart_push((uint8_t)v); return; }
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
    else if (a >= 0x3FF0002Cu && a <= 0x3FF00038u) x32_appcpu_ctrl_written();                  // DPORT_APPCPU_CTRL_A..D: start / stop the APP CPU
    else if (a == 0x3FF00040u) { XE.cache_on = (v >> 3) & 1; if (v & 0x10) x32_cache_flush(); }   // DPORT_PRO_CACHE_CTRL: enable, flush
    else if ((a == 0x3FF64000u || a == 0x3FF65000u) && (v & (1u << 18))) spi_start(a, a == 0x3FF65000u);
}

void x32_peri_reset(void)
{
    x32_dev_init_all();
    memset(regs, 0, sizeof regs);
    memset(spi, 0, sizeof spi);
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
    x32_dev_reset_all(true);
}
