// hwtest_clocks (HWTEST26): low CPU clocks of the classic ESP32. Linked into the hwtest_all image; hwt26_clocks() is the last phase,
// because it changes the CPU clock and the console divider (it puts the chip back on 240 MHz at the end).
//
// Which CPU clocks exist below 80 MHz (ESP-IDF v4.4 rtc_clk.c, the same registers Arduino's setCpuFrequencyMhz() ends up writing):
//   * the crystal divided by SYSCON_SYSCLK_CONF.PRE_DIV_CNT + 1 (SOC_CLK_SEL = 0): 40, 20, 10, 8, 5, 4, 2 MHz ... Arduino
//     offers XTAL, XTAL/2 and XTAL/4 (40, 20, 10 MHz on a 40 MHz board). APB equals the CPU clock in these modes.
//   * the internal RC fast clock (SOC_CLK_SEL = 2): 8.5 MHz +-5% (RTC_FAST_CLK_FREQ_8M), CPU = APB = that clock. Arduino has no
//     menu entry for it, IDF's rtc_clk_cpu_freq_set_config(RTC_CPU_FREQ_SRC_8M) does it.
//
// For every clock the phase prints (tag HWL, then the HWT lines of hwtest_cycles at that clock; the label is the CPU MHz,
// 9 for the 8.5 MHz RC clock to tell it from XTAL/5 = 8):
//   HWL <label> clk_cpu_apb_khz_x10 <cpu> <apb>      measured against the RTC slow clock, which is calibrated against the crystal first
//   HWL <label> slow_clk_hz <hz>                     the RTC slow (150 kHz RC) clock used as the stopwatch, from TIMG0 RTC calibration
//   HWL <label> delay_1000us_cycles <old> <new>      ROM ets_delay_us(1000) in CPU cycles before / after ets_update_cpu_frequency_rom()
//   HWL <label> switch_cycles <n>                    CCOUNT cycles the register sequence itself takes
//   HWL <label> uart0_clkdiv <reg>                   console divider written for 115200 baud (APB clock / 115200)
// The measurement stopwatch is the RTC_CNTL_TIME counter; every wait has a CCOUNT timeout.
#include <stdint.h>
#include <stddef.h>

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))

extern void hwt_puts(const char *s);
extern void hwt_putu(uint32_t v);
extern void hwt_sp(void);
extern void hwt23_pass(void);
extern void hwt23_set_240mhz(void);
extern void ets_delay_us(uint32_t us);
extern void ets_update_cpu_frequency_rom(uint32_t mhz);

#define SYSCON_CLK 0x3FF66000u      // PRE_DIV_CNT in bits 9:0
#define SYSCON_XTAL_TICK 0x3FF66004u
#define RTC_CLK_CONF 0x3FF48070u    // SOC_CLK_SEL in bits 28:27
#define RTC_APB_FREQ 0x3FF480B4u    // RTC_CNTL_STORE5: (apb >> 12) in both halves
#define RTC_TIME_UPDATE 0x3FF4800Cu
#define RTC_TIME0 0x3FF48010u
#define UART0_CLKDIV 0x3FF40014u
#define UART0_STATUS 0x3FF4001Cu
#define TG0 0x3FF5F000u
#define XTAL_MHZ 40u

static inline uint32_t ccount(void) { uint32_t c; __asm__ volatile("rsr.ccount %0" : "=a"(c)); return c; }

static void wr_line(uint32_t label, const char *name, uint32_t a, uint32_t b, int two)
{
    hwt_puts("HWL "); hwt_putu(label); hwt_sp(); hwt_puts(name); hwt_sp(); hwt_putu(a);
    if (two) { hwt_sp(); hwt_putu(b); }
    hwt_puts("\r\n");
}

// ---- clock switching, in the order of rtc_clk_cpu_freq_to_xtal() / rtc_clk_cpu_freq_to_8m() ----
static void apb_freq_update(uint32_t hz) { uint32_t v = (hz >> 12) & 0xFFFFu; REG32(RTC_APB_FREQ) = v | (v << 16); }
static void to_xtal(uint32_t div)
{
    uint32_t f = XTAL_MHZ / div;
    ets_update_cpu_frequency_rom(f);
    REG32(SYSCON_CLK) = (REG32(SYSCON_CLK) & ~0x3FFu) | (div - 1);
    REG32(SYSCON_XTAL_TICK) = (REG32(SYSCON_XTAL_TICK) & ~0xFFu) | (f - 1);           // REF_TICK stays 1 MHz
    REG32(RTC_CLK_CONF) = REG32(RTC_CLK_CONF) & ~(3u << 27);
    apb_freq_update(f * 1000000u);
}
static void to_rc8m(void)
{
    ets_update_cpu_frequency_rom(8);                                                  // IDF passes 8 here, not 8.5
    REG32(SYSCON_CLK) = REG32(SYSCON_CLK) & ~0x3FFu;
    REG32(RTC_CLK_CONF) = (REG32(RTC_CLK_CONF) & ~(3u << 27)) | (2u << 27);
    apb_freq_update(8500000u);
}

// ---- console: 115200 baud from the APB clock (UART_CLKDIV: 20 bit integer part, 4 bit fraction), UART_TICK_REF_ALWAYS_ON = 1 ----
static uint32_t set_baud(uint32_t apb_hz)
{
    uint64_t x16 = ((uint64_t)apb_hz * 16u + 57600u) / 115200u;
    uint32_t reg = (uint32_t)(x16 >> 4) | ((uint32_t)(x16 & 15u) << 20);
    REG32(0x3FF40020u) |= 1u << 27;
    REG32(UART0_CLKDIV) = reg;
    return reg;
}
static void uart_drain(void)
{
    uint32_t t = ccount();
    while (((REG32(UART0_STATUS) >> 16) & 0xFF) != 0 && ccount() - t < 40000000u) {}
    ets_delay_us(400);                                                                // the last character is still in the shift register
}

// ---- stopwatch: RTC_CNTL_TIME (RTC slow clock ticks), calibrated against the crystal by TIMG0 ----
static uint32_t rtc_time(void)
{
    REG32(RTC_TIME_UPDATE) = 1u << 31;
    uint32_t t = ccount();
    while (!(REG32(RTC_TIME_UPDATE) & (1u << 30)) && ccount() - t < 100000u) {}
    return REG32(RTC_TIME0);
}
// XTAL cycles in 1000 RTC slow clock cycles (TIMG_RTCCALICFG, clock select 0 = RTC_MUX); 0 = timeout
static uint32_t slow_cal_xtal_cycles(void)
{
    volatile uint32_t *cfg = &REG32(TG0 + 0x68);
    *cfg &= ~((1u << 31) | (1u << 12));                                               // stop START and START_CYCLING
    *cfg = (*cfg & ~((3u << 13) | (0x7FFFu << 16))) | (1000u << 16);                  // CLK_SEL = 0, MAX = 1000
    *cfg |= 1u << 31;
    uint32_t t = ccount();
    while (!(*cfg & (1u << 15)) && ccount() - t < 100000000u) {}
    return (*cfg & (1u << 15)) ? REG32(TG0 + 0x6C) >> 7 : 0;
}

static uint32_t tg0_read(void)
{
    REG32(TG0 + 0x0C) = 1u << 31;
    uint32_t t = ccount();
    while ((REG32(TG0 + 0x0C) >> 31) && ccount() - t < 2000u) {}
    return REG32(TG0 + 0x04);
}

// CPU and APB clock in 0.1 kHz, measured over `window` RTC ticks; slow_x = XTAL cycles per 1000 slow clocks. 0 when the stopwatch fails.
static void measure(uint32_t slow_x, uint32_t window, uint32_t *cpu_x10, uint32_t *apb_x10)
{
    *cpu_x10 = *apb_x10 = 0;
    if (!slow_x) return;
    REG32(TG0 + 0x00) = 0; REG32(TG0 + 0x18) = 0; REG32(TG0 + 0x1C) = 0; REG32(TG0 + 0x20) = 1;
    REG32(TG0 + 0x00) = (1u << 31) | (1u << 30) | (2u << 13);                         // timer 0: APB / 2
    uint32_t r0 = rtc_time(), r;
    uint32_t guard = ccount();
    do { r = rtc_time(); } while (r == r0 && ccount() - guard < 100000000u);          // wait for a slow clock edge
    uint32_t c0 = ccount(), g0 = tg0_read(), rs = r, re = r;
    do { re = rtc_time(); } while (re - rs < window && ccount() - c0 < 400000000u);
    uint32_t c1 = ccount(), g1 = tg0_read();
    REG32(TG0 + 0x00) = 0;
    uint32_t dt = re - rs;
    if (!dt) return;
    // freq_hz = ticks * slow_hz / dt with slow_hz = XTAL_Hz * 1000 / slow_x; in 0.1 kHz that is ticks * XTAL_Hz * 10 / (slow_x * dt)
    uint64_t k = (uint64_t)XTAL_MHZ * 1000000ull * 10ull, den = (uint64_t)slow_x * dt;
    *cpu_x10 = (uint32_t)((uint64_t)(c1 - c0) * k / den);
    *apb_x10 = (uint32_t)((uint64_t)(g1 - g0) * 2u * k / den);
}

static void one_clock(uint32_t label, int rc, uint32_t div, uint32_t slow_x, uint32_t *cpu_x10_out)
{
    uint32_t nominal_hz = rc ? 8500000u : XTAL_MHZ * 1000000u / div;
    uart_drain();
    uint32_t c0 = ccount();
    if (rc) to_rc8m(); else to_xtal(div);
    uint32_t c1 = ccount();
    set_baud(nominal_hz);
    // ROM delay with the old and the new ticks-per-microsecond value is what Arduino/IDF code does between the two steps;
    // ets_update_cpu_frequency_rom() was already called in the switch, so measure a reference with the previous value restored.
    ets_update_cpu_frequency_rom(40);                                                // stale value (the crystal clock) for the first number
    uint32_t d0 = ccount(); ets_delay_us(1000); uint32_t old_c = ccount() - d0;
    ets_update_cpu_frequency_rom(rc ? 8 : XTAL_MHZ / div);
    d0 = ccount(); ets_delay_us(1000); uint32_t new_c = ccount() - d0;
    uint32_t cpu_x10, apb_x10;
    measure(slow_x, 4000, &cpu_x10, &apb_x10);
    if (rc && cpu_x10) set_baud(cpu_x10 * 100u);                                      // the RC clock is not 8.5 MHz exactly: use the measured one
    wr_line(label, "clk_cpu_apb_khz_x10", cpu_x10, apb_x10, 1);
    wr_line(label, "delay_1000us_cycles", old_c, new_c, 1);
    wr_line(label, "switch_cycles", c1 - c0, 0, 0);
    wr_line(label, "uart0_clkdiv", REG32(UART0_CLKDIV), 0, 0);
    hwt23_pass();
    *cpu_x10_out = cpu_x10;
}

void hwt26_clocks(void)
{
    hwt_puts("HWL begin hwtest_clocks (HWTEST26): XTAL/1,2,4,5 and the RC fast clock\r\n");
    REG32(0x3FF000C0u) |= 1u << 13;                                                   // TIMG clock on (no reset pulse: it re-arms the watchdog)
    REG32(TG0 + 0x64) = 0x50D83AA1u; REG32(TG0 + 0x48) = 0; REG32(TG0 + 0x64) = 0;
    uart_drain();
    to_xtal(1);                                                                       // calibrate on the crystal clock, whatever it ran on before
    set_baud(XTAL_MHZ * 1000000u);
    uint32_t slow_x = slow_cal_xtal_cycles();
    hwt_puts("HWL 40 slow_clk_hz "); hwt_putu(slow_x ? (uint32_t)((uint64_t)XTAL_MHZ * 1000000ull * 1000ull / slow_x) : 0); hwt_puts("\r\n");
    uint32_t x;
    one_clock(40, 0, 1, slow_x, &x);
    one_clock(20, 0, 2, slow_x, &x);
    one_clock(10, 0, 4, slow_x, &x);
    one_clock(8, 0, 5, slow_x, &x);
    one_clock(9, 1, 1, slow_x, &x);                                                   // label 9: the 8.5 MHz RC clock
    uart_drain();
    to_xtal(1);                                                                       // back on the crystal, then PLL 240 MHz as the other phases left it
    set_baud(XTAL_MHZ * 1000000u);
    hwt23_set_240mhz();
    set_baud(80000000u);
    hwt_puts("HWL end\r\n");
}
