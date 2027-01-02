// hwtest_extra (HWTEST28): behaviour that ESP32fun's classic-ESP32 code relies on and the other hwtests did not measure.
// Linked into hwtest_system.c's image (hwt28_extra() runs once per clock). No wiring and no analyzer: pin signals are read back through
// the pad itself (GPIO_IN with the input buffer on), so everything is timed with CCOUNT. Register sequences follow ESP32fun's
// fun_pwm.h / fun_i2c_hw.h / fun_uart_udma_esp32.h (MIT; I2C timing from ESP-IDF hal/esp32/i2c_ll.h, Apache-2.0).
//
//   HWP <mhz> <name> <values...>
//     ledc_<hz>_<duty>_...   LEDC low-speed channel 0 on GPIO32: period and high time in CPU cycles, seen on the pad
//     gpio_irq_*             GPIO rising edge on GPIO27 -> PRO CPU interrupt through the matrix (source 22 -> CPU interrupt 27)
//     i2c_probe_nack_<hz>    I2C0 (SDA GPIO21, SCL GPIO22, internal pull-ups, nothing connected): START + address + STOP, NACKed
//     rng_*                  RNG register 0x3FF75144 read cost and how often the value changes
//     spiread_<n>            ROM SPIRead of n bytes from flash offset 0x1000 (read only)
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
static void head(const char *name) { hwt_puts("HWP"); hwt_sp(); hwt_putu(hwt_mhz()); hwt_sp(); hwt_puts(name); }
static void num(uint32_t v) { hwt_sp(); hwt_putu(v); }
static void txt(const char *s) { hwt_sp(); hwt_puts(s); }
static void eol(void) { hwt_puts("\r\n"); }
static void hexval(uint32_t v)
{
    static const char *d = "0123456789abcdef";
    hwt_puts(" 0x");
    for (int i = 28; i >= 0; i -= 4) { char c[2] = { d[(v >> i) & 15], 0 }; hwt_puts(c); }
}
static void nm_append(char **o, const char *s) { while (*s) *(*o)++ = *s++; }
static void nm_num(char **o, uint32_t v) { char t[10]; int n = 0; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) *(*o)++ = t[--n]; }

#define GPIO 0x3FF44000u
#define IOMUX 0x3FF49000u
#define DPORT_CLK_EN 0x3FF000C0u
#define DPORT_RST_EN 0x3FF000C4u

// ---------------------------------------------------------------- LEDC, read back on the pad
#define LEDC 0x3FF59000u
static void ledc_case(uint32_t hz, uint32_t bits, uint32_t duty, const char *duty_name)
{
    uint32_t src = hwt_mhz() < 80u ? hwt_mhz() * 1000000u : 80000000u;
    uint64_t div = ((uint64_t)src * 256u + (((uint64_t)hz << bits) / 2u)) / ((uint64_t)hz << bits);
    REG32(DPORT_CLK_EN) |= 1u << 11;                                          // DPORT: LEDC clock
    REG32(DPORT_RST_EN) &= ~(1u << 11);
    REG32(LEDC + 0x190) = (REG32(LEDC + 0x190) & ~1u) | 1u | (1u << 31);      // LEDC_CONF: APB clock, gate open
    REG32(LEDC + 0x160) = bits | ((uint32_t)div << 5) | (1u << 25) | (1u << 24) | (1u << 26);   // LS timer 0: resolution, divider, global clock, RESET, UPDATE
    REG32(LEDC + 0x160) = bits | ((uint32_t)div << 5) | (1u << 25) | (1u << 26);
    REG32(LEDC + 0xA0 + 0x14 * 0) = 0 | (1u << 2);                            // LS channel 0: timer 0, output enable
    REG32(LEDC + 0xA0 + 4) = 0;                                               // hpoint
    REG32(LEDC + 0xA0 + 8) = duty << 4;                                       // duty with 4 fractional bits
    REG32(LEDC + 0xA0 + 12) = (1u << 31) | (1u << 30) | (1u << 20) | (1u << 10);   // one step, one cycle, increase
    REG32(LEDC + 0xA0) |= 1u << 4;                                            // start
    REG32(IOMUX + 0x1C) = (2u << 12) | (1u << 9);                             // GPIO32: GPIO function, input buffer on
    REG32(GPIO + 0x530 + 4u * 32) = 79u | (1u << 10);                         // LS channel 0 output (signal 79)
    REG32(GPIO + 0x30) = 1u << 0;                                             // ENABLE1_W1TS: GPIO32
    uint32_t expect = (uint32_t)(((uint64_t)hwt_mhz() * 1000000u) / hz);
    // find edges on the pad: rising, falling, rising
    uint32_t t_start = ccount(), r1 = 0, f1 = 0, r2 = 0, budget = expect * 6u + 100000u;
    int st = 0;                                                                // 0 wait low, 1 wait rise, 2 wait fall, 3 wait rise
    for (;;) {
        uint32_t now = ccount(), lvl = REG32(GPIO + 0x40) & 1u;                // GPIO_IN1: GPIO32 is bit 0
        if (now - t_start > budget) break;
        if (st == 0) { if (!lvl) st = 1; }
        else if (st == 1) { if (lvl) { r1 = now; st = 2; } }
        else if (st == 2) { if (!lvl) { f1 = now; st = 3; } }
        else { if (lvl) { r2 = now; break; } }
    }
    char nm[48], *o = nm;
    nm_append(&o, "ledc_"); nm_num(&o, hz); nm_append(&o, "hz_"); nm_append(&o, duty_name); *o = 0;
    head(nm); txt("period_cycles"); num(r2 ? r2 - r1 : 0); txt("high_cycles"); num(r2 ? f1 - r1 : 0); txt("expected_period"); num(expect);
    txt("divider_x256"); num((uint32_t)div); eol();
    REG32(LEDC + 0xA0 + 0x0C) = 0; REG32(LEDC + 0xA0) = 0;
    REG32(GPIO + 0x530 + 4u * 32) = 0x100; REG32(GPIO + 0x34) = 1u << 0;     // output off again
}

// ---------------------------------------------------------------- GPIO rising edge -> CPU interrupt
static void IRAM gpio_irq(void)
{
    const int pin = 27;
    REG32(IOMUX + 0x2C) = (2u << 12) | (1u << 9);
    REG32(GPIO + 0x530 + 4u * pin) = 0x100;
    REG32(GPIO + 0x0C) = 1u << pin;                                           // low
    REG32(GPIO + 0x24) = 1u << pin;                                           // output on
    REG32(0x3FF0015Cu) = 27;                                                  // DPORT_PRO_GPIO_INTERRUPT_PRO_MAP: source 22 -> CPU interrupt 27 (level 3)
    REG32(GPIO + 0x88 + 4u * pin) = (1u << 7) | (1u << 15);                   // rising edge, PRO CPU interrupt enable
    uint32_t best = 0xFFFFFFFFu;
    hwt_vec_begin();
    for (int r = 0; r < 5; r++) {
        __asm__ volatile("movi a8, 0\n wsr.excsave6 a8" ::: "a8");
        REG32(GPIO + 0x0C) = 1u << pin;
        REG32(GPIO + 0x4C) = 1u << pin;                                       // STATUS_W1TC
        hwt_int_set(1u << 27);
        uint32_t t0 = ccount(), got = 0;
        REG32(GPIO + 0x08) = 1u << pin;                                       // rising edge
        for (;;) {
            __asm__ volatile("rsr.excsave6 %0" : "=a"(got));
            if (got) break;
            if (ccount() - t0 > 1000000u) break;
        }
        hwt_int_set(0);
        if (got && got - t0 < best) best = got - t0;
        if (!got) { best = 0; break; }
    }
    hwt_vec_end();
    REG32(GPIO + 0x88 + 4u * pin) = 0;
    REG32(GPIO + 0x0C) = 1u << pin;
    REG32(GPIO + 0x4C) = 1u << pin;
    head("gpio_irq_rising_to_handler_cycles"); num(best == 0xFFFFFFFFu ? 0 : best); eol();
    uint32_t t = ccount(); for (int i = 0; i < 16; i++) (void)REG32(GPIO + 0x44); uint32_t rd = ccount() - t;   // one more GPIO read for scale
    head("gpio_status_read_cycles_x16"); num(rd); eol();
}

// ---------------------------------------------------------------- I2C0 probe of an absent address
#define I2C0 0x3FF53000u
#define I2C_FIFO 0x6001301Cu
static void i2c_probe(uint32_t hz)
{
    REG32(IOMUX + 0x7C) = (2u << 12) | (1u << 9) | (1u << 8);                 // GPIO21 (SDA): GPIO function, input, pull-up
    REG32(IOMUX + 0x80) = (2u << 12) | (1u << 9) | (1u << 8);                 // GPIO22 (SCL)
    REG32(GPIO + 0x88 + 4u * 21) = 1u << 2; REG32(GPIO + 0x88 + 4u * 22) = 1u << 2;   // open-drain pad driver
    REG32(GPIO + 0x530 + 4u * 21) = 30u | (1u << 10); REG32(GPIO + 0x530 + 4u * 22) = 29u | (1u << 10);   // SDA (30), SCL (29) out
    REG32(GPIO + 0x130 + 4u * 30) = 21u | (1u << 7); REG32(GPIO + 0x130 + 4u * 29) = 22u | (1u << 7);     // and in
    REG32(GPIO + 0x24) = (1u << 21) | (1u << 22);
    REG32(DPORT_CLK_EN) |= 1u << 7;
    REG32(DPORT_RST_EN) |= 1u << 7; REG32(DPORT_RST_EN) &= ~(1u << 7);        // DPORT: I2C0 clock, reset pulse
    REG32(I2C0 + 0x50) = 15; REG32(I2C0 + 0x54) = 15;                         // SDA/SCL filter
    REG32(I2C0 + 0x28) = 0; REG32(I2C0 + 0x24) = 0x3FFFF;                     // interrupts off and cleared
    REG32(I2C0 + 0x18) = 4u | (4u << 5);                                      // FIFO thresholds
    REG32(I2C0 + 0x18) |= (1u << 12) | (1u << 13); REG32(I2C0 + 0x18) &= ~((1u << 12) | (1u << 13));
    REG32(I2C0 + 0x04) = 3u | (1u << 4) | (1u << 8);                          // master, SDA/SCL drive modes
    uint32_t half = 80000000u / hz / 2u;
    REG32(I2C0 + 0x00) = half - 1u; REG32(I2C0 + 0x38) = half - 13u;
    REG32(I2C0 + 0x30) = half / 2u; REG32(I2C0 + 0x34) = half / 2u;
    REG32(I2C0 + 0x40) = half; REG32(I2C0 + 0x44) = half; REG32(I2C0 + 0x48) = half; REG32(I2C0 + 0x4C) = half;
    REG32(I2C0 + 0x0C) = 80u * 5000u;                                         // SCL/SDA timeout
    for (int i = 0; i < 8; i++) REG32(I2C0 + 0x58 + 4u * i) = (4u << 11);     // END
    REG32(I2C0 + 0x58) = (0u << 11);                                          // RSTART
    REG32(I2C0 + 0x5C) = (1u << 11) | 1u | (1u << 8);                         // WRITE 1 byte, check ACK
    REG32(I2C0 + 0x60) = (3u << 11);                                          // STOP
    REG32(I2C_FIFO) = 0x3Cu << 1;                                             // address 0x3C, write
    uint32_t t0 = ccount(), ack_err = 0, trans = 0, done = 0, raw = 0;
    REG32(I2C0 + 0x04) |= 1u << 5;                                            // TRANS_START
    uint32_t budget = (hz == 100000u ? 2000u : 600u) * hwt_mhz();             // 2 ms / 0.6 ms
    for (;;) {
        uint32_t now = ccount() - t0;
        raw = REG32(I2C0 + 0x20);
        if (!ack_err && (raw & (1u << 10))) ack_err = now;
        if (!trans && (raw & (1u << 7))) trans = now;
        if (!done && (REG32(I2C0 + 0x58 + 8) >> 31)) done = now;              // STOP command done
        if ((ack_err && trans) || done || now > budget * 5u) break;
    }
    char nm[40], *o = nm; nm_append(&o, "i2c_probe_nack_"); nm_num(&o, hz); *o = 0;
    head(nm); txt("ack_err_cycles"); num(ack_err); txt("trans_complete_cycles"); num(trans); txt("stop_done_cycles"); num(done);
    txt("scl_period_cycles"); num((uint32_t)(((uint64_t)hwt_mhz() * 1000000u) / hz)); txt("raw"); hexval(raw); eol();
    // abort: STOP, then reset the FIFOs
    REG32(I2C0 + 0x24) = 0x3FFFF;
    REG32(I2C0 + 0x58) = (3u << 11); REG32(I2C0 + 0x5C) = (4u << 11);
    REG32(I2C0 + 0x04) |= 1u << 5;
    uint32_t ts = ccount(); while (!(REG32(I2C0 + 0x58) >> 31) && ccount() - ts < hwt_mhz() * 1000u) {}
    REG32(I2C0 + 0x18) |= (1u << 12) | (1u << 13); REG32(I2C0 + 0x18) &= ~((1u << 12) | (1u << 13));
    REG32(I2C0 + 0x24) = 0x3FFFF;
    REG32(GPIO + 0x530 + 4u * 21) = 0x100; REG32(GPIO + 0x530 + 4u * 22) = 0x100;
}

// ---------------------------------------------------------------- RNG
static void rng(void)
{
    volatile uint32_t *r = (volatile uint32_t *)0x3FF75144u;
    uint32_t t = ccount(); uint32_t a = 0; for (int i = 0; i < 16; i++) a ^= *r; uint32_t c = ccount() - t;
    head("rng_read_cycles_x16"); num(c); eol();
    uint32_t prev = *r, changes = 0, t0 = ccount(), n = 0;
    while (n < 1024) { uint32_t v = *r; if (v != prev) changes++; prev = v; n++; }
    head("rng_value_changes_in_1024_reads"); num(changes); txt("cycles"); num(ccount() - t0); txt("xor16"); hexval(a); eol();
}

// ---------------------------------------------------------------- ROM SPIRead
typedef int (*spiread_t)(uint32_t src, void *dst, uint32_t size);
static uint32_t rbuf[1024] __attribute__((aligned(16)));
static void spiread(void)
{
    spiread_t f = (spiread_t)0x40062ed8u;
    static const uint32_t sizes[] = { 64, 1024, 4096 };
    for (unsigned i = 0; i < 3; i++) {
        uint32_t best = 0xFFFFFFFFu; int rc = 0;
        for (int r = 0; r < 3; r++) { uint32_t t = ccount(); rc = f(0x1000, rbuf, sizes[i]); uint32_t d = ccount() - t; if (d < best) best = d; }
        char nm[24], *o = nm; nm_append(&o, "spiread_"); nm_num(&o, sizes[i]); *o = 0;
        head(nm); txt("cycles"); num(best); txt("rc"); num((uint32_t)rc); txt("first_word"); hexval(rbuf[0]); eol();
    }
}

void hwt28_extra(void)
{
    head("begin"); eol();
    rng();
    spiread();
    gpio_irq();
    ledc_case(1000, 10, 256, "duty25");
    ledc_case(1000, 10, 512, "duty50");
    ledc_case(1000, 10, 768, "duty75");
    ledc_case(20000, 8, 64, "duty25");
    ledc_case(20000, 8, 128, "duty50");
    i2c_probe(100000u);
    i2c_probe(400000u);
    head("done"); eol();
}
