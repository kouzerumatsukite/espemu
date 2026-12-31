// hwtest_periph (HWTEST25): peripheral and ROM timings that need no wiring, measured with CCOUNT.
// Linked into hwtest_system.c's image (call hwt25_run() once per clock). Nothing here drives a pin:
// SPI2/SPI3 and I2S0 run internally with their chip selects disabled and no pin routed, TIMG0 timer 0 runs
// with its interrupt routed through the interrupt matrix, and the ROM functions are plain calls.
//
//   HWS <mhz> <name> <cycles>      SPI3 start-to-done (CPU-filled buffer and DMA), by clock divider and bit count
//   HWB <mhz> <phase> <raw>        I2S0 interrupt raw bits and FIFO counters in each phase of a CPU-FIFO transmit
//   HWR <mhz> <name> <cycles>      ROM function calls (fixed cost and per byte), ROM printf per character
//   HWU <mhz> <name> <cycles>      UART0 FIFO drain at the console baud rate
//   HWG <mhz> <name> <values...>   TIMG0 timer rate, TIMG0 alarm to CPU interrupt through the matrix
//
// Anything that waits has a CCOUNT timeout, so a missing or different peripheral gives "timeout" lines.
#include <stdint.h>
#include <stddef.h>

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define IRAM __attribute__((section(".iram1"), noinline))

extern void hwt_puts(const char *s);
extern void hwt_putu(uint32_t v);
extern void hwt_sp(void);
extern uint32_t hwt_mhz(void);
extern void hwt_int_set(uint32_t mask);
extern void hwt_vec_begin(void);
extern void hwt_vec_end(void);

static inline uint32_t ccount(void) { uint32_t c; __asm__ volatile("rsr.ccount %0" : "=a"(c)); return c; }
static void line(const char *tag, const char *name, uint32_t a, uint32_t b, int two)
{
    hwt_puts(tag); hwt_sp(); hwt_putu(hwt_mhz()); hwt_sp(); hwt_puts(name); hwt_sp(); hwt_putu(a);
    if (two) { hwt_sp(); hwt_putu(b); }
    hwt_puts("\r\n");
}
static void hexline(const char *tag, const char *name, uint32_t v)
{
    static const char *d = "0123456789abcdef";
    hwt_puts(tag); hwt_sp(); hwt_putu(hwt_mhz()); hwt_sp(); hwt_puts(name); hwt_puts(" 0x");
    for (int i = 28; i >= 0; i -= 4) { char c[2] = { d[(v >> i) & 15], 0 }; hwt_puts(c); }
    hwt_puts("\r\n");
}

#define DPORT_CLK_EN 0x3FF000C0u
#define DPORT_RST_EN 0x3FF000C4u
static void periph_on(uint32_t bit)
{
    REG32(DPORT_CLK_EN) |= bit;
    REG32(DPORT_RST_EN) |= bit;
    REG32(DPORT_RST_EN) &= ~bit;
}
// Resetting a timer group (DPORT_PERIP_RST_EN bit 13/15) also resets its watchdog to flash-boot mode, which resets the chip
// about 0.3 s later (the first board run of hwtest_all hit rst:0x7 this way). So only the clock is enabled for TIMG0, and
// the watchdog is disabled again anyway.
static void wdt_off_again(void)
{
    REG32(0x3FF5F064u) = 0x50D83AA1u; REG32(0x3FF5F048u) = 0; REG32(0x3FF5F064u) = 0;
    REG32(0x3FF60064u) = 0x50D83AA1u; REG32(0x3FF60048u) = 0; REG32(0x3FF60064u) = 0;
}

// ------------------------------------------------------------------ SPI3 (VSPI), master, no pins
#define SPI3 0x3FF65000u
static void spi_clock(uint32_t pre, uint32_t n)
{
    if (pre == 1 && n == 1) REG32(SPI3 + 0x18) = 1u << 31;                            // CLK_EQU_SYSCLK
    else REG32(SPI3 + 0x18) = ((pre - 1) << 18) | ((n - 1) << 12) | (((n + 1) / 2 - 1) << 6) | (n - 1);
}
static void spi_common(uint32_t bits)
{
    REG32(SPI3 + 0x34) |= 7;                 // SPI_PIN: CS0..2 disabled (nothing is routed to a pin anyway)
    REG32(SPI3 + 0x1C) = 1u << 27;           // USER: MOSI phase only
    REG32(SPI3 + 0x20) = 0;                  // USER1: no address/dummy
    REG32(SPI3 + 0x24) = 0;                  // USER2: no command
    REG32(SPI3 + 0x28) = bits - 1;           // MOSI_DLEN
    REG32(SPI3 + 0x2C) = 0;
    for (int i = 0; i < 16; i++) REG32(SPI3 + 0x80 + 4 * i) = 0xA5A5A5A5u ^ (uint32_t)i;
}
static uint32_t IRAM spi_go(void)         // cycles from the USR write to USR clear, minimum of 5, 0 on timeout
{
    uint32_t best = 0xFFFFFFFFu;
    for (int r = 0; r < 5; r++) {
        uint32_t t0 = ccount(), t1;
        REG32(SPI3 + 0x00) = 1u << 18;
        for (;;) {
            if (!(REG32(SPI3 + 0x00) & (1u << 18))) { t1 = ccount(); break; }
            if (ccount() - t0 > 10u * 1000u * 1000u) return 0;
        }
        if (t1 - t0 < best) best = t1 - t0;
    }
    return best;
}

typedef struct { uint32_t w0, buf, next; } lldesc_t;
static lldesc_t dma_desc __attribute__((aligned(4)));
static uint32_t dma_buf[16] __attribute__((aligned(4)));

static void run_spi(void)
{
    static const struct { const char *n; uint32_t pre, cnt; } clk[] = {
        { "80M", 1, 1 }, { "40M", 1, 2 }, { "20M", 1, 4 }, { "10M", 1, 8 }, { "1M", 2, 40 },
    };
    static const uint32_t bits[] = { 1, 8, 32, 128, 512 };
    char nm[48];
    periph_on((1u << 16));                                            // DPORT_SPI3_CLK_EN
    for (unsigned c = 0; c < sizeof clk / sizeof clk[0]; c++)
        for (unsigned b = 0; b < sizeof bits / sizeof bits[0]; b++) {
            spi_clock(clk[c].pre, clk[c].cnt);
            spi_common(bits[b]);
            char *o = nm; const char *p = "spi3_cpu_"; while (*p) *o++ = *p++;
            p = clk[c].n; while (*p) *o++ = *p++;
            *o++ = '_'; uint32_t v = bits[b]; char t[8]; int n = 0; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) *o++ = t[--n];
            *o++ = 'b'; *o = 0;
            uint32_t cy = spi_go();
            if (cy) line("HWS", nm, cy, 0, 0); else line("HWS", nm, 0, 0, 0);
        }
    // DMA-fed transmit of 64 bytes (linked-list descriptor in DRAM), same dividers
    periph_on(1u << 22);                                              // DPORT_SPI_DMA_CLK_EN
    REG32(0x3FF005A8u) = (REG32(0x3FF005A8u) & ~(3u << 2)) | (1u << 2);   // DPORT_SPI_DMA_CHAN_SEL: VSPI -> channel 1
    for (int i = 0; i < 16; i++) dma_buf[i] = 0x5A5A5A5Au + (uint32_t)i;
    for (unsigned c = 0; c < 3; c++) {
        spi_clock(clk[c].pre, clk[c].cnt);
        spi_common(512);
        REG32(SPI3 + 0x100) = 0x3Cu; REG32(SPI3 + 0x100) = 0;           // DMA_CONF: reset AHB master / FIFOs / in / out
        dma_desc.w0 = 64u | (64u << 12) | (1u << 30) | (1u << 31);      // size, length, eof, owner = DMA
        dma_desc.buf = (uint32_t)(uintptr_t)dma_buf; dma_desc.next = 0;
        uint32_t best = 0xFFFFFFFFu, ok = 1;
        for (int r = 0; r < 5; r++) {
            dma_desc.w0 = 64u | (64u << 12) | (1u << 30) | (1u << 31);
            REG32(SPI3 + 0x11C) = 0xFFFFFFFFu;                          // DMA_INT_CLR
            REG32(SPI3 + 0x104) = ((uint32_t)(uintptr_t)&dma_desc & 0xFFFFFu) | (1u << 29);   // OUT_LINK: addr, start
            uint32_t t0 = ccount(), t1 = 0;
            REG32(SPI3 + 0x00) = 1u << 18;
            while (ccount() - t0 < 10u * 1000u * 1000u) { if (!(REG32(SPI3 + 0x00) & (1u << 18))) { t1 = ccount(); break; } }
            if (!t1) { ok = 0; break; }
            if (t1 - t0 < best) best = t1 - t0;
            REG32(SPI3 + 0x104) &= ~(1u << 29);
        }
        char *o = nm; const char *p = "spi3_dma_"; while (*p) *o++ = *p++;
        p = clk[c].n; while (*p) *o++ = *p++; p = "_512b"; while (*p) *o++ = *p++; *o = 0;
        line("HWS", nm, ok ? best : 0, 0, 0);
        hexline("HWS", "spi3_dma_int_raw", REG32(SPI3 + 0x114));
    }
}

// ------------------------------------------------------------------ I2S0, CPU FIFO transmit, no pins
#define I2S0 0x3FF4F000u
static void i2s_snap(const char *phase)
{
    char nm[40]; char *o = nm; const char *p = "i2s0_raw_"; while (*p) *o++ = *p++; p = phase; while (*p) *o++ = *p++; *o = 0;
    hexline("HWB", nm, REG32(I2S0 + 0x0C));
    o = nm; p = "i2s0_fifo_conf_"; while (*p) *o++ = *p++; p = phase; while (*p) *o++ = *p++; *o = 0;
    hexline("HWB", nm, REG32(I2S0 + 0x20));
}
static void run_i2s(void)
{
    periph_on(1u << 4);                                               // DPORT_I2S0_CLK_EN
    REG32(I2S0 + 0x08) = 0xF;  REG32(I2S0 + 0x08) = 0;                // CONF: reset TX/RX and both FIFOs
    REG32(I2S0 + 0xAC) = (1u << 20) | 4;                              // CLKM_CONF: clock enable, div 4 (80 MHz / 4)
    REG32(I2S0 + 0xB0) = (16u << 12) | (16u << 18) | (4u << 6) | 4u;  // 16-bit, BCK = MCLK / 4
    REG32(I2S0 + 0x20) = 0;                                           // FIFO_CONF: no DMA descriptors, mode 0
    REG32(I2S0 + 0x18) = 0xFFFFFFFFu;                                 // INT_CLR
    i2s_snap("after_reset");
    hexline("HWB", "i2s0_clkm_conf_readback", REG32(I2S0 + 0xAC));
    hexline("HWB", "i2s0_sample_rate_conf_readback", REG32(I2S0 + 0xB0));
    hexline("HWB", "i2s0_conf_readback", REG32(I2S0 + 0x08));
    for (int i = 0; i < 16; i++) REG32(I2S0 + 0x00) = 0x11110000u * (uint32_t)(i & 15) + (uint32_t)i;
    i2s_snap("after_16_writes");
    for (int i = 16; i < 64; i++) REG32(I2S0 + 0x00) = 0x11110000u * (uint32_t)(i & 15) + (uint32_t)i;   // past the 32-word FIFO threshold
    i2s_snap("after_64_writes");
    hexline("HWB", "i2s0_int_st_after_64_writes", REG32(I2S0 + 0x10));
    uint32_t t0 = ccount();
    REG32(I2S0 + 0x08) = 1u << 4;                                     // TX_START
    i2s_snap("tx_start_plus_0");
    while (ccount() - t0 < 2000u) {}
    i2s_snap("plus_2000_cycles");
    while (ccount() - t0 < 40000u) {}
    i2s_snap("plus_40000_cycles");
    while (ccount() - t0 < 1000000u) {}
    i2s_snap("plus_1000000_cycles");
    REG32(I2S0 + 0x18) = 0xFFFFFFFFu;
    i2s_snap("after_int_clr");
    REG32(I2S0 + 0x08) = 0;
}

// ------------------------------------------------------------------ ROM calls and UART
typedef void *(*memcpy_t)(void *, const void *, uint32_t);
typedef uint32_t (*strlen_t)(const char *);
typedef uint32_t (*v0_t)(void);
typedef int (*printf_t)(const char *, ...);
static uint8_t rbuf[512] __attribute__((aligned(16)));

static uint32_t IRAM time_memcpy(uint32_t n)
{
    memcpy_t f = (memcpy_t)0x4000c2c8u; uint32_t best = 0xFFFFFFFFu;
    for (int r = 0; r < 5; r++) { uint32_t t0 = ccount(); f(rbuf, rbuf + 256, n); uint32_t d = ccount() - t0; if (d < best) best = d; }
    return best;
}
static uint32_t IRAM time_strlen(uint32_t n)
{
    strlen_t f = (strlen_t)0x400014c0u; uint32_t best = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < 128; i++) rbuf[i] = 'x';
    rbuf[n] = 0;
    for (int r = 0; r < 5; r++) { uint32_t t0 = ccount(); f((const char *)rbuf); uint32_t d = ccount() - t0; if (d < best) best = d; }
    return best;
}
static uint32_t IRAM time_ccount_rom(void)
{
    v0_t f = (v0_t)0x4000c050u; uint32_t best = 0xFFFFFFFFu;
    for (int r = 0; r < 5; r++) { uint32_t t0 = ccount(); f(); uint32_t d = ccount() - t0; if (d < best) best = d; }
    return best;
}
static void uart_wait_idle(void) { while (((REG32(0x3FF4001Cu) >> 16) & 0xFF) != 0) {} for (volatile int i = 0; i < 2000; i++) {} }

static void run_rom_uart(void)
{
    static const uint32_t sizes[] = { 0, 16, 64, 256 };
    char nm[24];
    for (unsigned i = 0; i < 4; i++) { char *o = nm; const char *p = "memcpy_"; while (*p) *o++ = *p++; uint32_t v = sizes[i]; char t[6]; int n = 0; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) *o++ = t[--n]; *o = 0; line("HWR", nm, time_memcpy(sizes[i]), 0, 0); }
    line("HWR", "strlen_0", time_strlen(0), 0, 0);
    line("HWR", "strlen_64", time_strlen(64), 0, 0);
    line("HWR", "xthal_get_ccount", time_ccount_rom(), 0, 0);
    // ROM printf: N characters into an empty FIFO (blanks, so the log stays readable)
    static const char *msgs[] = { " ", "                ", "                                " };
    static const uint32_t lens[] = { 1, 16, 32 };
    printf_t pf = (printf_t)0x40007d54u;
    for (unsigned i = 0; i < 3; i++) {
        uart_wait_idle();
        uint32_t t0 = ccount(); pf(msgs[i]); uint32_t d = ccount() - t0;
        uart_wait_idle();
        hwt_puts("\r\n");
        char *o = nm; const char *p = "ets_printf_chars_"; while (*p) *o++ = *p++; uint32_t v = lens[i]; char t[4]; int n = 0; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) *o++ = t[--n]; *o = 0;
        line("HWR", nm, d, 0, 0);
    }
    // UART0 drain: 64 blanks into the FIFO, time until the FIFO is empty and the shifter idle
    uart_wait_idle();
    uint32_t t0 = ccount();
    for (int i = 0; i < 64; i++) REG32(0x3FF40000u) = ' ';
    uint32_t t_fifo = ccount() - t0, t_empty = 0, t_idle = 0;
    while (ccount() - t0 < 60u * 1000u * 1000u) {
        uint32_t st = REG32(0x3FF4001Cu);
        if (!t_empty && ((st >> 16) & 0xFF) == 0) t_empty = ccount() - t0;
        if (t_empty && ((st >> 24) & 0xF) == 0) { t_idle = ccount() - t0; break; }
    }
    hwt_puts("\r\n");
    line("HWU", "uart0_64_chars_fifo_fill", t_fifo, 0, 0);
    line("HWU", "uart0_64_chars_fifo_empty", t_empty, 0, 0);
    line("HWU", "uart0_64_chars_idle", t_idle, 0, 0);
    hexline("HWU", "uart0_clkdiv", REG32(0x3FF40014u));
}

// ------------------------------------------------------------------ TIMG0 timer and its interrupt through the matrix
#define TG0 0x3FF5F000u
static uint32_t dbg_raw, dbg_st, dbg_cfg, dbg_ena, dbg_intpend, dbg_ps, dbg_vb;
static uint32_t IRAM tg_irq_once(uint32_t ticks)
{
    __asm__ volatile("movi a8, 0\n wsr.excsave6 a8" ::: "a8");
    REG32(TG0 + 0x00) = 0;                          // stop
    REG32(TG0 + 0x18) = 0; REG32(TG0 + 0x1C) = 0; REG32(TG0 + 0x20) = 1;       // load 0
    REG32(TG0 + 0x10) = ticks; REG32(TG0 + 0x14) = 0;                          // alarm
    REG32(TG0 + 0xA4) = 1;                                                     // clear T0 interrupt
    hwt_int_set(1u << 27);
    uint32_t t0 = ccount();
    REG32(TG0 + 0x00) = (1u << 31) | (1u << 30) | (2u << 13) | (1u << 11) | (1u << 10);   // EN, INCREASE, divider 2, LEVEL_INT_EN, ALARM_EN
    uint32_t r = 0;
    for (;;) {
        __asm__ volatile("rsr.excsave6 %0" : "=a"(r));
        if (r) break;
        if (ccount() - t0 > 6u * 1000u * 1000u) break;
    }
    if (!r) {                                                     // no interrupt: keep what the timer and the CPU showed
        dbg_raw = REG32(TG0 + 0x9C); dbg_st = REG32(TG0 + 0xA0); dbg_cfg = REG32(TG0 + 0x00);
        __asm__ volatile("rsr.intenable %0" : "=a"(dbg_ena)); __asm__ volatile("rsr.interrupt %0" : "=a"(dbg_intpend)); __asm__ volatile("rsr.ps %0" : "=a"(dbg_ps)); __asm__ volatile("rsr.vecbase %0" : "=a"(dbg_vb));
    }
    hwt_int_set(0);
    REG32(TG0 + 0x00) = 0;
    REG32(TG0 + 0xA4) = 1;
    return r ? r - t0 : 0;
}

// TIMG_T0UPDATE: bit 31 latches the counter into T0LO/T0HI and the hardware clears it when done (IDF timg_ll). At 240 MHz the CPU
// read the old latch value when this waited for nothing (the v3 board log: tg0_ticks_per_cycles wrapped negative).
static void tg0_update(void)
{
    REG32(TG0 + 0x0C) = 1u << 31;
    uint32_t t = ccount();
    while ((REG32(TG0 + 0x0C) >> 31) && ccount() - t < 2000u) {}
}

static void run_timg(void)
{
    REG32(DPORT_CLK_EN) |= 1u << 13;                                  // DPORT_TIMERGROUP_CLK_EN (no reset pulse: it re-arms the watchdog)
    wdt_off_again();
    // rate: ticks of timer 0 (APB / 2) per 10000 CPU cycles
    REG32(TG0 + 0x00) = 0; REG32(TG0 + 0x18) = 0; REG32(TG0 + 0x1C) = 0; REG32(TG0 + 0x20) = 1;
    REG32(TG0 + 0x00) = (1u << 31) | (1u << 30) | (2u << 13);
    tg0_update(); uint32_t a = REG32(TG0 + 0x04); uint32_t c0 = ccount();
    while (ccount() - c0 < 1000000u) {}
    tg0_update(); uint32_t b = REG32(TG0 + 0x04); uint32_t c1 = ccount();
    REG32(TG0 + 0x00) = 0;
    line("HWG", "tg0_ticks_per_cycles", b - a, c1 - c0, 1);
    // alarm -> CPU interrupt 27 (level 3) through DPORT_PRO_TG_T0_LEVEL_INT_MAP; two delays give the fixed part
    REG32(0x3FF0013Cu) = 27;
    REG32(TG0 + 0x98) = 1;                                            // INT_ENA: T0
    uint32_t d1 = 0xFFFFFFFFu, d2 = 0xFFFFFFFFu;
    hwt_vec_begin();
    for (int r = 0; r < 5; r++) {
        uint32_t x = tg_irq_once(2000); if (x && x < d1) d1 = x;
        if (!x) break;                                               // no interrupt: do not wait out every repeat
        x = tg_irq_once(20000); if (x && x < d2) d2 = x;
    }
    hwt_vec_end();
    REG32(TG0 + 0x98) = 0;
    if (d1 == 0xFFFFFFFFu || d2 == 0xFFFFFFFFu) { line("HWG", "tg0_alarm_irq_timeout", 0, 0, 0);
        hexline("HWG", "tg0_diag_int_raw", dbg_raw); hexline("HWG", "tg0_diag_int_st", dbg_st); hexline("HWG", "tg0_diag_t0config", dbg_cfg);
        hexline("HWG", "tg0_diag_intenable", dbg_ena); hexline("HWG", "tg0_diag_interrupt", dbg_intpend); hexline("HWG", "tg0_diag_ps", dbg_ps); hexline("HWG", "tg0_diag_vecbase", dbg_vb);
        return; }
    hwt_puts("HWG "); hwt_putu(hwt_mhz()); hwt_puts(" tg0_alarm_irq_ticks2000_20000_cycles "); hwt_putu(d1); hwt_sp(); hwt_putu(d2);
    hwt_puts(" cycles_per_tick_x100 "); hwt_putu((d2 - d1) * 100 / 18000u);
    hwt_puts(" fixed_x100 ");
    { int64_t f = ((int64_t)d1 * 18000 - 2000 * (int64_t)(d2 - d1)) * 100 / 18000; if (f < 0) { hwt_puts("-"); f = -f; } hwt_putu((uint32_t)f); }
    hwt_puts("\r\n");
}

void hwt25_run(void)
{
    run_rom_uart();
    run_timg();
    run_i2s();
    run_spi();
}
