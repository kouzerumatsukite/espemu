// RTC_CNTL (0x3FF48000), RTC watchdog and timer, RTCIO/SENS/RTC-I2C backing, SYSCON/APB_CTRL (0x3FF66000, clock divider).
#include "esp32_periph_internal.h"

enum {
    R_OPTIONS0 = 0x00, R_SLP_TIMER0 = 0x04, R_SLP_TIMER1 = 0x08, R_TIME_UPDATE = 0x0C, R_TIME0 = 0x10, R_TIME1 = 0x14,
    R_RESET_STATE = 0x34, R_INT_ENA = 0x3C, R_INT_RAW = 0x40, R_INT_ST = 0x44, R_INT_CLR = 0x48,
    R_CLK_CONF = 0x70, R_WDTCONFIG0 = 0x8C, R_WDTCONFIG1 = 0x90, R_WDTFEED = 0xA0, R_WDTWPROTECT = 0xA4,
    R_STORE0 = 0x4C, R_STORE3 = 0x58, R_STORE4 = 0xB0, R_STORE7 = 0xBC,
    RTC_INT_WDT = 1u << 3, RTC_INT_TIME_VALID = 1u << 4, RTC_INT_MAIN_TIMER = 1u << 8,
};
#define WDT_KEY 0x50D83AA1u

static uint32_t regs[0x400 / 4];
static uint64_t time_latched;
static int reset_cause = ESP32_RST_POWERON;
static int wdt_stage;
static uint64_t wdt_deadline = UINT64_MAX;     // RTC ticks
static int alarm_armed;

void esp32_rtc_note_reset(int cause) { reset_cause = cause; }

static void irq_update(void)
{
    esp32_irq_set(ESP32_SRC_RTC, (regs[R_INT_RAW >> 2] & regs[R_INT_ENA >> 2]) != 0);
}

static uint32_t stage_action(int st) { return (regs[R_WDTCONFIG0 >> 2] >> (28 - 3 * st)) & 7; }
static uint64_t stage_ticks(int st) { return regs[(R_WDTCONFIG1 >> 2) + st] ? regs[(R_WDTCONFIG1 >> 2) + st] : 1; }

static void wdt_arm(uint64_t cyc)
{
    if (!(regs[R_WDTCONFIG0 >> 2] >> 31 & 1)) { wdt_deadline = UINT64_MAX; return; }
    wdt_deadline = esp32_rtc_now(cyc) + stage_ticks(wdt_stage);
}

static uint64_t alarm_value(void)
{
    return ((uint64_t)(regs[R_SLP_TIMER1 >> 2] & 0xFFFF) << 32) | regs[R_SLP_TIMER0 >> 2];
}

static uint32_t rd(void *ctx, uint32_t off, uint64_t cyc)
{
    switch (off) {
    case R_TIME_UPDATE: return 1u << 30;                        // TIME_VALID
    case R_TIME0: return (uint32_t)time_latched;
    case R_TIME1: return (uint32_t)(time_latched >> 32) & 0xFFFF;
    case R_RESET_STATE: return (uint32_t)reset_cause | ((uint32_t)reset_cause << 6);
    case R_INT_ST: return regs[R_INT_RAW >> 2] & regs[R_INT_ENA >> 2];
    case R_WDTWPROTECT: return regs[off >> 2];
    }
    return regs[off >> 2];
}

static void wr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc)
{
    int wdt_locked = off >= R_WDTCONFIG0 && off <= R_WDTFEED && regs[R_WDTWPROTECT >> 2] != WDT_KEY;
    switch (off) {
    case R_OPTIONS0:
        regs[off >> 2] = v & ~((1u << 31) | (1u << 5) | (1u << 4));
        if (v & (1u << 31)) esp32_reset_request(ESP32_RESET_SYSTEM, ESP32_RST_SW);
        else if (v & (1u << 5)) esp32_reset_request(ESP32_RESET_CPU, ESP32_RST_SW_CPU);
        return;
    case R_TIME_UPDATE:
        if (v >> 31) time_latched = esp32_rtc_now(cyc);
        regs[off >> 2] = v & 0x7FFFFFFFu;
        return;
    case R_INT_RAW: case R_INT_ST: return;
    case R_INT_ENA: regs[off >> 2] = v; irq_update(); return;
    case R_INT_CLR: regs[R_INT_RAW >> 2] &= ~v; irq_update(); return;
    case R_CLK_CONF:
        regs[off >> 2] = v;
        esp32_clk_cfg.soc_clk_sel = (v >> 27) & 3;
        esp32_clk_update(cyc);
        return;
    case R_SLP_TIMER0: case R_SLP_TIMER1:
        regs[off >> 2] = v;
        alarm_armed = (regs[R_SLP_TIMER1 >> 2] >> 16) & 1;
        return;
    case R_WDTWPROTECT: regs[off >> 2] = v; return;
    case R_WDTFEED:
        if (wdt_locked) return;
        if (v >> 31) { wdt_stage = 0; wdt_arm(cyc); }
        return;
    }
    if (wdt_locked) return;
    regs[off >> 2] = v;
    if (off >= R_WDTCONFIG0 && off <= R_WDTCONFIG1 + 12) {
        if (off == R_WDTCONFIG0 && !(v >> 31)) wdt_stage = 0;
        wdt_arm(cyc);
    }
}

static uint64_t due(void *ctx)
{
    uint64_t d = UINT64_MAX;
    if (wdt_deadline != UINT64_MAX) d = esp32_rtc_cyc(wdt_deadline);
    if (alarm_armed) d = esp32_min(d, esp32_rtc_cyc(alarm_value()));
    return d;
}

static void event(void *ctx, uint64_t cyc)
{
    uint64_t rtc = esp32_rtc_now(cyc);
    if (alarm_armed && rtc >= alarm_value()) { regs[R_INT_RAW >> 2] |= RTC_INT_MAIN_TIMER; alarm_armed = 0; }
    if (wdt_deadline != UINT64_MAX && rtc >= wdt_deadline) {
        uint32_t a = stage_action(wdt_stage);
        if (a == 1) regs[R_INT_RAW >> 2] |= RTC_INT_WDT;
        else if (a == 2) esp32_reset_request(ESP32_RESET_CPU, ESP32_RST_RTCWDT_CPU);
        else if (a == 3) esp32_reset_request(ESP32_RESET_SYSTEM, ESP32_RST_RTCWDT_SYS);
        else if (a == 4) esp32_reset_request(ESP32_RESET_RTC, ESP32_RST_RTCWDT_RTC);
        if (wdt_stage < 3) wdt_stage++;
        wdt_deadline = rtc + stage_ticks(wdt_stage);
        if (wdt_stage == 3 && !stage_action(3)) wdt_deadline = UINT64_MAX;
    }
    irq_update();
}

static void rst(void *ctx, int cold)
{
    uint32_t keep[8], keep_hi[4];
    for (int i = 0; i < 4; i++) keep[i] = regs[(R_STORE0 >> 2) + i];
    for (int i = 0; i < 4; i++) keep_hi[i] = regs[(R_STORE4 >> 2) + i];
    memset(regs, 0, sizeof regs);
    if (!cold) {                                   // RTC domain survives a system reset
        for (int i = 0; i < 4; i++) regs[(R_STORE0 >> 2) + i] = keep[i];
        for (int i = 0; i < 4; i++) regs[(R_STORE4 >> 2) + i] = keep_hi[i];
    } else reset_cause = ESP32_RST_POWERON;
    regs[R_WDTWPROTECT >> 2] = 0;
    esp32_clk_cfg.soc_clk_sel = 0;                 // XTAL after reset; the bootloader switches to the PLL
    wdt_stage = 0; wdt_deadline = UINT64_MAX; alarm_armed = 0; time_latched = 0;
    esp32_clk_update(esp32_dom_apb.base);
    irq_update();
}

// ---- SYSCON / APB_CTRL --------------------------------------------------------------------------------------------------
static uint32_t sys_regs[0x100 / 4];
static uint32_t srd(void *ctx, uint32_t off, uint64_t cyc) { return sys_regs[(off & 0xFF) >> 2]; }
static void swr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc)
{
    sys_regs[(off & 0xFF) >> 2] = v;
    if (off == 0) { esp32_clk_cfg.pre_div = v & 0x3FF; esp32_clk_update(cyc); }
}
static void srst(void *ctx, int cold) { memset(sys_regs, 0, sizeof sys_regs); esp32_clk_cfg.pre_div = 0; }

// ---- plain backing for windows nobody models yet ---------------------------------------------------------------------
struct backing { uint32_t *w; uint32_t words; };
static uint32_t brd(void *ctx, uint32_t off, uint64_t cyc) { struct backing *b = ctx; return (off >> 2) < b->words ? b->w[off >> 2] : 0; }
static void bwr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc) { struct backing *b = ctx; if ((off >> 2) < b->words) b->w[off >> 2] = v; }
static void brst(void *ctx, int cold) { struct backing *b = ctx; if (cold) memset(b->w, 0, b->words * 4); }
static uint32_t rtcio[0x400 / 4], sens[0x400 / 4], rtci2c[0x400 / 4];
static struct backing bk[3] = { { rtcio, 0x100 }, { sens, 0x100 }, { rtci2c, 0x100 } };

void esp32_rtc_init(void)
{
    static const struct esp32_bus_ops ops = { rd, wr, due, event, rst };
    static const struct esp32_bus_ops sops = { srd, swr, NULL, NULL, srst };
    static const struct esp32_bus_ops bops = { brd, bwr, NULL, NULL, brst };
    esp32_bus_register("rtc_cntl", 0x3FF48000u, 0x400, ESP32_BUS_RTC, &ops, NULL);
    esp32_bus_register("rtcio", 0x3FF48400u, 0x400, ESP32_BUS_RTC, &bops, &bk[0]);
    esp32_bus_register("sens", 0x3FF48800u, 0x400, ESP32_BUS_RTC, &bops, &bk[1]);
    esp32_bus_register("rtc_i2c", 0x3FF48C00u, 0x400, ESP32_BUS_RTC, &bops, &bk[2]);
    esp32_bus_register("syscon", 0x3FF66000u, 0x1000, ESP32_BUS_APB, &sops, NULL);
}

// App entered straight by the ROM (no second-stage bootloader): CPU and APB stay on the crystal, clock registers at reset values.
void esp32_periph_rom_boot(void)
{
    esp32_clk_cfg.soc_clk_sel = 0;
    esp32_clk_cfg.cpuperiod_sel = 0;
    regs[R_CLK_CONF >> 2] = 0;
    regs[R_STORE4 >> 2] = 0;
    regs[(R_STORE4 >> 2) + 1] = 0;
    esp32_dport_poke(0x3C, 0);
    esp32_clk_update(esp32_dom_apb.base);
}

void esp32_periph_post_bootloader(void)
{
    esp32_clk_cfg.soc_clk_sel = 1;
    esp32_clk_cfg.cpuperiod_sel = 0;
    regs[R_CLK_CONF >> 2] = 1u << 27;
    regs[R_STORE4 >> 2] = (esp32_clk.xtal_hz / 1000000u) | ((esp32_clk.xtal_hz / 1000000u) << 16);
    regs[(R_STORE4 >> 2) + 1] = (80000000u >> 12) | ((80000000u >> 12) << 16);     // RTC_APB_FREQ_REG
    esp32_dport_poke(0x3C, 0);
    esp32_clk_update(esp32_dom_apb.base);
}
