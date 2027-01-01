// hwtest_wired (HWTEST27): UART1 DMA timing, pin patterns for a logic analyzer, and register dumps of SPI3 / I2S0 / UHCI0.
// Linked into hwtest_system.c's image (hwt27_wired() runs once per clock, at the end of every pass). Nothing here changes the CPU
// clock or touches UART0.
//
//   HWD <mhz> <name> <values...>   UART1 + UHCI0 DMA timing in CPU cycles (pad loopback through the GPIO matrix, no wire needed)
//   HWW <mhz> <name> <values...>   pin patterns (GPIO, SPI3 modes) with the cycle counts the firmware itself saw
//   HWX <mhz> <name> 0xVALUE       raw register dumps (name_0xOFFSET), only registers that are not zero
//
// Pins (all 3.3 V, outputs unless noted; none is a flash, USB or strapping pin that matters after boot):
//   GPIO25 UART1 TX (also routed back to UART1 RX inside the chip: internal loopback, no wire)
//   GPIO26 marker: before every test N pulses of about 10 us (N = the test number printed as test=N), then 100 us of silence
//   GPIO27 GPIO pattern pin     GPIO18 SPI3 SCK    GPIO23 SPI3 MOSI    GPIO19 SPI3 MISO (input)    GPIO4 SPI3 CS0
// Optional jumper: GPIO23 to GPIO19 (MOSI to MISO) so the SPI tests also read back what they sent.
#include <stdint.h>
#include <stddef.h>

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))

extern void hwt_puts(const char *s);
extern void hwt_putu(uint32_t v);
extern void hwt_sp(void);
extern uint32_t hwt_mhz(void);

static inline uint32_t ccount(void) { uint32_t c; __asm__ volatile("rsr.ccount %0" : "=a"(c)); return c; }
static void hexval(uint32_t v)
{
    static const char *d = "0123456789abcdef";
    hwt_puts("0x");
    for (int i = 28; i >= 0; i -= 4) { char c[2] = { d[(v >> i) & 15], 0 }; hwt_puts(c); }
}
static void head(const char *tag, const char *name)
{
    hwt_puts(tag); hwt_sp(); hwt_putu(hwt_mhz()); hwt_sp(); hwt_puts(name);
}
static void num(uint32_t v) { hwt_sp(); hwt_putu(v); }
static void eol(void) { hwt_puts("\r\n"); }
static void delay_cycles(uint32_t n) { uint32_t t = ccount(); while (ccount() - t < n) {} }
static void delay_us(uint32_t us) { delay_cycles(us * hwt_mhz()); }

// ---------------------------------------------------------------- pins
#define GPIO 0x3FF44000u
#define IOMUX 0x3FF49000u
static uint32_t iomux_off(int pin)
{
    switch (pin) {
    case 4: return 0x48; case 18: return 0x70; case 19: return 0x74; case 23: return 0x8C;
    case 25: return 0x24; case 26: return 0x28; case 27: return 0x2C; default: return 0x24;
    }
}
static void pin_gpio(int pin, int input_enable)              // GPIO function (MCU_SEL 2), optional input buffer
{
    REG32(IOMUX + iomux_off(pin)) = (2u << 12) | (input_enable ? (1u << 9) : 0);
}
static void pin_out(int pin, int level)
{
    pin_gpio(pin, 1);
    REG32(GPIO + 0x530 + 4u * pin) = 0x100;                  // simple GPIO output
    REG32(GPIO + (level ? 0x08 : 0x0C)) = 1u << pin;
    REG32(GPIO + 0x24) = 1u << pin;                          // ENABLE_W1TS
}
static void pin_matrix_out(int pin, int sig) { pin_gpio(pin, 1); REG32(GPIO + 0x530 + 4u * pin) = (uint32_t)sig | (1u << 10); REG32(GPIO + 0x24) = 1u << pin; }
static void pin_matrix_in(int pin, int sig) { pin_gpio(pin, 1); REG32(GPIO + 0x130 + 4u * sig) = (uint32_t)pin | (1u << 7); }
#define MARK 26
static void marker(int n)                                    // n pulses on GPIO26, then 100 us of quiet
{
    for (int i = 0; i < n; i++) { REG32(GPIO + 0x08) = 1u << MARK; delay_us(10); REG32(GPIO + 0x0C) = 1u << MARK; delay_us(10); }
    delay_us(100);
}
static int test_no;
static void begin_test(const char *name)
{
    test_no++;
    marker(test_no);
    head("HWW", "test_start"); hwt_sp(); hwt_puts(name); hwt_puts(" test="); hwt_putu((uint32_t)test_no); eol();
}

// ---------------------------------------------------------------- register dumps
static void dump(const char *base, uint32_t addr, uint32_t len)
{
    static const char *d = "0123456789abcdef";
    for (uint32_t o = 0; o < len; o += 4) {
        uint32_t v = REG32(addr + o);
        if (!v) continue;
        char nm[40], *p = nm; const char *s = base; while (*s) *p++ = *s++;
        *p++ = '_'; *p++ = '0'; *p++ = 'x'; *p++ = d[(o >> 8) & 15]; *p++ = d[(o >> 4) & 15]; *p++ = d[o & 15]; *p = 0;
        head("HWX", nm); hwt_sp(); hexval(v); eol();
    }
}

// ---------------------------------------------------------------- UART1 + UHCI0 DMA
#define U1 0x3FF50000u
#define UH 0x3FF54000u
typedef struct { uint32_t control, buffer, next; } desc_t;
static desc_t txd __attribute__((aligned(4)));
static desc_t rxd __attribute__((aligned(4)));
static uint8_t txb[320] __attribute__((aligned(4)));
static uint8_t rxb[320] __attribute__((aligned(4)));
#define OWNER (1u << 31)
#define EOF_ (1u << 30)

static void uhci_stop(void)
{
    REG32(UH + 0x24) = 1u << 28;
    REG32(UH + 0x28) = 1u << 28;
    uint32_t conf = REG32(UH + 0x00) & ~15u;
    REG32(UH + 0x00) = conf | 15u;
    REG32(UH + 0x00) = conf;
    REG32(UH + 0x0C) = 0;
    REG32(UH + 0x10) = 0x1FFFF;
}
static void uart1_init(uint32_t baud)
{
    pin_out(25, 1);                                          // TX pin idles high
    REG32(0x3FF000C0u) |= (1u << 5) | (1u << 8);             // DPORT: UART1 and UHCI0 clocks
    REG32(0x3FF000C4u) |= (1u << 5) | (1u << 8);
    REG32(0x3FF000C4u) &= ~((1u << 5) | (1u << 8));
    uint32_t div = (1000000u * 16u + baud / 2u) / baud;      // 1 MHz REF_TICK baud generator (same as ESP32fun's uart_dma)
    REG32(U1 + 0x14) = (div >> 4) | ((div & 15u) << 20);
    REG32(U1 + 0x20) = (1u << 25) | (3u << 2) | (1u << 4);   // 8 data bits, 1 stop bit, REF_TICK
    REG32(U1 + 0x24) = 0;
    REG32(U1 + 0x40) = (40000000u + baud - 1u) / baud;       // IDLE_CONF: RX packet ends after this many source ticks of silence
    REG32(U1 + 0x0C) = 0;
    REG32(U1 + 0x10) = 0x7FFFF;
    REG32(GPIO + 0x530 + 4u * 25) = 17u | (1u << 10);        // U1TXD (signal 17) out on GPIO25
    REG32(GPIO + 0x130 + 4u * 17) = 25u | (1u << 7);         // U1RXD (signal 17) in from GPIO25: pad loopback
    REG32(UH + 0x00) = (1u << 22) | (1u << 19) | (1u << 10) | (1u << 8) | (1u << 6);
    REG32(UH + 0x2C) = (1u << 6) | (1u << 2);
    REG32(UH + 0x64) = 0;
    uhci_stop();
    for (int i = 0; i < 256 && ((REG32(U1 + 0x1C) & 255u) || 0); i++) (void)REG32(U1);   // drain RX FIFO
    REG32(U1 + 0x10) = 0x7FFFF;
}

// One DMA transmit of n bytes at the given baud, optionally with the RX link armed to catch the loopback.
// Counts CPU cycles from the OUT_LINK start write to: first byte in the TX FIFO or shifter, OUT_EOF raw, TX FIFO and shifter empty,
// and (with rx) IN_SUC_EOF.
static void uart_dma_case(uint32_t n, uint32_t baud, int rx)
{
    char nm[48], *p = nm;
    const char *s = rx ? "uart1_dma_loop_" : "uart1_dma_tx_"; while (*s) *p++ = *s++;
    { char t[8]; int k = 0; uint32_t v = n; do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v); while (k) *p++ = t[--k]; }
    *p++ = 'b'; *p++ = '_';
    { char t[10]; int k = 0; uint32_t v = baud; do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v); while (k) *p++ = t[--k]; }
    *p = 0;
    begin_test(nm);
    uart1_init(baud);
    for (uint32_t i = 0; i < n; i++) txb[i] = (uint8_t)(0x41 + (i & 15));
    for (uint32_t i = 0; i < sizeof rxb; i++) rxb[i] = 0;
    uint32_t cap = (n + 3u) & ~3u;
    txd.buffer = (uint32_t)(uintptr_t)txb; txd.next = 0; txd.control = OWNER | EOF_ | (n << 12) | cap;
    uint32_t rcap = (n + 8u + 3u) & ~3u;
    rxd.buffer = (uint32_t)(uintptr_t)rxb; rxd.next = 0; rxd.control = OWNER | rcap;
    uhci_stop();
    REG32(U1 + 0x10) = 0x7FFFF;
    if (rx) REG32(UH + 0x28) = ((uint32_t)(uintptr_t)&rxd & 0xFFFFFu) | (1u << 29);
    uint32_t budget = (n * 12u * 1000u / (baud / 1000u) + 5000u) * hwt_mhz();       // frame time x1.2 + 5 ms, in cycles
    uint32_t t_first = 0, t_eof = 0, t_done = 0, t_rx = 0;
    REG32(GPIO + 0x08) = 1u << MARK;                         // marker high: the analyzer measures marker -> start bit
    uint32_t t0 = ccount();
    REG32(UH + 0x24) = ((uint32_t)(uintptr_t)&txd & 0xFFFFFu) | (1u << 29);
    for (;;) {
        uint32_t now = ccount() - t0;
        uint32_t st = REG32(U1 + 0x1C), raw = REG32(UH + 0x04);
        if (!t_first && (st & ((255u << 16) | (15u << 24)))) t_first = now ? now : 1;
        if (!t_eof && (raw & (1u << 13))) t_eof = now ? now : 1;
        if (t_first && !t_done && !(st & ((255u << 16) | (15u << 24)))) t_done = now ? now : 1;
        if (rx && !t_rx && (raw & (1u << 5))) t_rx = now ? now : 1;
        if (t_done && t_eof && (!rx || t_rx)) break;
        if (now > budget) break;
    }
    uint32_t raw_end = REG32(UH + 0x04), st_end = REG32(U1 + 0x1C);
    REG32(GPIO + 0x0C) = 1u << MARK;
    head("HWD", nm);
    hwt_puts(" first_byte "); hwt_putu(t_first);
    hwt_puts(" out_eof "); hwt_putu(t_eof);
    hwt_puts(" tx_done "); hwt_putu(t_done);
    hwt_puts(" wire_cycles "); hwt_putu((uint32_t)(((uint64_t)n * 10u * (uint64_t)hwt_mhz() * 1000000u) / baud));
    if (rx) {
        uint32_t len = (rxd.control >> 12) & 4095u, ok = len == n;
        for (uint32_t i = 0; ok && i < n; i++) if (rxb[i] != txb[i]) ok = 0;
        hwt_puts(" in_suc_eof "); hwt_putu(t_rx);
        hwt_puts(" rx_len "); hwt_putu(len);
        hwt_puts(" rx_ok "); hwt_putu(ok);
        hwt_puts(" rx_owner "); hwt_putu(rxd.control >> 31);
    }
    hwt_puts(" raw_end "); hexval(raw_end);
    hwt_puts(" status_end "); hexval(st_end);
    eol();
    if (rx && baud == 115200u) { dump("uhci0", UH, 0x80); dump("uart1", U1, 0x80); }
    uhci_stop();
    delay_us(2000);
}

// ---------------------------------------------------------------- GPIO patterns (GPIO27)
#define P27 27
static void gpio_patterns(void)
{
    pin_out(P27, 0);
    begin_test("gpio_back_to_back_20_pulses");
    uint32_t t0 = ccount();
    for (int i = 0; i < 20; i++) { REG32(GPIO + 0x08) = 1u << P27; REG32(GPIO + 0x0C) = 1u << P27; }
    uint32_t dt = ccount() - t0;
    head("HWW", "gpio_back_to_back_20_pulses_cycles"); num(dt); eol();

    static const uint32_t gaps[] = { 24, 240, 2400 };
    for (unsigned g = 0; g < 3; g++) {
        begin_test(g == 0 ? "gpio_edges_every_24_cycles" : g == 1 ? "gpio_edges_every_240_cycles" : "gpio_edges_every_2400_cycles");
        uint32_t t = ccount();
        for (int i = 0; i < 16; i++) {
            while (ccount() - t < gaps[g] * (uint32_t)(i + 1)) {}
            REG32(GPIO + ((i & 1) ? 0x0C : 0x08)) = 1u << P27;
        }
        uint32_t span = ccount() - t;
        head("HWW", "gpio_edges_span_cycles"); num(gaps[g]); num(span); eol();
        REG32(GPIO + 0x0C) = 1u << P27;
    }

    begin_test("gpio_marker_to_pin_store_gap");
    REG32(GPIO + 0x08) = 1u << MARK;
    REG32(GPIO + 0x08) = 1u << P27;                          // two consecutive stores: the analyzer reads the pad skew
    delay_us(20);
    REG32(GPIO + 0x0C) = (1u << P27) | (1u << MARK);

    // write-to-readback latency on the pad itself (input buffer enabled), no wire: IN reads the pad level
    uint32_t best_up = 0xFFFFFFFFu, best_dn = 0xFFFFFFFFu;
    for (int r = 0; r < 8; r++) {
        uint32_t t = ccount(); REG32(GPIO + 0x08) = 1u << P27;
        while (!(REG32(GPIO + 0x3C) & (1u << P27))) { if (ccount() - t > 100000u) break; }
        uint32_t d = ccount() - t; if (d < best_up) best_up = d;
        t = ccount(); REG32(GPIO + 0x0C) = 1u << P27;
        while (REG32(GPIO + 0x3C) & (1u << P27)) { if (ccount() - t > 100000u) break; }
        d = ccount() - t; if (d < best_dn) best_dn = d;
    }
    head("HWW", "gpio_write_to_readback_cycles"); num(best_up); num(best_dn); eol();
    // the cost of the polling read itself, for subtracting
    uint32_t t = ccount(); for (int i = 0; i < 16; i++) (void)REG32(GPIO + 0x3C);
    uint32_t reads = ccount() - t;
    head("HWW", "gpio_in_read_cycles_x16"); num(reads); eol();
}

// ---------------------------------------------------------------- SPI3 pins and modes
#define SPI3 0x3FF65000u
static void spi_pins_case(uint32_t mode, uint32_t pre, uint32_t cnt, const char *hz_name)
{
    char nm[40], *p = nm; const char *s = "spi3_pins_mode"; while (*s) *p++ = *s++;
    *p++ = (char)('0' + mode); *p++ = '_'; s = hz_name; while (*s) *p++ = *s++; *p = 0;
    begin_test(nm);
    uint32_t cpol = mode >> 1, out_edge = (mode == 1 || mode == 2) ? 1u : 0u;      // mode 1 and 2 shift on the other edge (IDF spi_ll)
    REG32(SPI3 + 0x18) = ((pre - 1) << 18) | ((cnt - 1) << 12) | (((cnt + 1) / 2 - 1) << 6) | (cnt - 1);
    REG32(SPI3 + 0x34) = (cpol << 29) | 6u;                 // CK_IDLE_EDGE, CS1/CS2 disabled, CS0 enabled
    REG32(SPI3 + 0x1C) = (1u << 0) | (1u << 27) | (1u << 28) | (out_edge << 7);   // full duplex, MOSI and MISO phases, CK_OUT_EDGE
    REG32(SPI3 + 0x20) = 0; REG32(SPI3 + 0x24) = 0;
    REG32(SPI3 + 0x28) = 31; REG32(SPI3 + 0x2C) = 31;       // 32 bits each way
    REG32(SPI3 + 0x80) = 0x3CA55A96u;
    REG32(GPIO + 0x08) = 1u << MARK;
    uint32_t t0 = ccount(), t1 = 0;
    REG32(SPI3 + 0x00) = 1u << 18;
    while (ccount() - t0 < 5u * 1000u * 1000u) { if (!(REG32(SPI3 + 0x00) & (1u << 18))) { t1 = ccount(); break; } }
    REG32(GPIO + 0x0C) = 1u << MARK;
    head("HWW", nm); hwt_puts(" cycles "); hwt_putu(t1 ? t1 - t0 : 0); hwt_puts(" tx 0x3ca55a96 rx "); hexval(REG32(SPI3 + 0x80)); eol();
    delay_us(50);
}
static void spi_pins(void)
{
    REG32(0x3FF000C0u) |= 1u << 16; REG32(0x3FF000C4u) |= 1u << 16; REG32(0x3FF000C4u) &= ~(1u << 16);   // DPORT: SPI3 clock, reset pulse
    pin_out(4, 1);
    pin_matrix_out(18, 63);                                  // VSPICLK
    pin_matrix_out(23, 65);                                  // VSPID (MOSI)
    pin_matrix_out(4, 68);                                   // VSPICS0
    pin_matrix_in(19, 64);                                   // VSPIQ (MISO)
    for (uint32_t m = 0; m < 4; m++) { spi_pins_case(m, 2, 40, "1MHz"); spi_pins_case(m, 1, 20, "4MHz"); }
    spi_pins_case(0, 1, 8, "10MHz");
    dump("spi3_after_pins", SPI3, 0x100);
    // back to plain GPIO so later phases and the analyzer see quiet pins
    REG32(GPIO + 0x530 + 4u * 18) = 0x100; REG32(GPIO + 0x530 + 4u * 23) = 0x100; REG32(GPIO + 0x530 + 4u * 4) = 0x100;
}

void hwt27_wired(void)
{
    test_no = 0;
    head("HWW", "pins"); hwt_puts(" uart1_tx=25 marker=26 gpio=27 sck=18 mosi=23 miso=19 cs=4 jumper_optional=23-19"); eol();
    pin_out(MARK, 0);
    uart_dma_case(16, 115200, 0);
    uart_dma_case(16, 115200, 1);
    uart_dma_case(100, 1000000, 1);
    uart_dma_case(300, 1000000, 0);
    gpio_patterns();
    spi_pins();
    head("HWW", "done"); eol();
}
