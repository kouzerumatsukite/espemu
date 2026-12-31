// Timer groups TIMG0 (0x3FF5F000) and TIMG1 (0x3FF60000): two 64-bit general timers each, the main system watchdog (MWDT),
// the RTC calibration unit. The LACT timer is plain backing.
#include "esp32_periph_internal.h"

enum {
    T_CFG = 0x00, T_LO = 0x04, T_HI = 0x08, T_UPDATE = 0x0C, T_ALARMLO = 0x10, T_ALARMHI = 0x14, T_LOADLO = 0x18, T_LOADHI = 0x1C,
    T_LOAD = 0x20, T_STRIDE = 0x24,
    WDT_CFG0 = 0x48, WDT_CFG1 = 0x4C, WDT_CFG2 = 0x50, WDT_FEED = 0x60, WDT_WPROT = 0x64, CALI_CFG = 0x68, CALI_RES = 0x6C,
    INT_ENA = 0x98, INT_RAW = 0x9C, INT_ST = 0xA0, INT_CLR = 0xA4,   // offsets from ESP-IDF v4.4 timer_group_reg.h
    C_EN = 1u << 31, C_INC = 1u << 30, C_AUTORELOAD = 1u << 29, C_ALARM_EN = 1u << 10,
};
#define WDT_KEY 0x50D83AA1u
#define WDT_FLASHBOOT (1u << 14)

struct timer { uint32_t cfg; uint64_t val, ref_apb, alarm, load, latched; };
struct tg {
    int idx; uint32_t base;
    struct timer t[2];
    uint32_t r[0x100 / 4];                         // everything else
    uint32_t raw, ena;
    int wdt_stage; uint64_t wdt_deadline;           // APB clocks
};
static struct tg tgs[2];

static uint32_t divider(const struct timer *t) { uint32_t d = (t->cfg >> 13) & 0xFFFF; return d ? d : 65536; }

// Bring the count up to date at apb clocks, keeping the sub-divider remainder.
static void sync(struct timer *t, uint64_t apb)
{
    if ((t->cfg & C_EN) && apb > t->ref_apb) {
        uint64_t n = (apb - t->ref_apb) / divider(t);
        t->val = (t->cfg & C_INC) ? t->val + n : t->val - n;
        t->ref_apb += n * divider(t);
    } else if (!(t->cfg & C_EN)) t->ref_apb = apb;
}

static void irq_update(struct tg *g)
{
    for (int b = 0; b < 4; b++) esp32_irq_set(ESP32_SRC_TG0_T0 + 4 * g->idx + b, ((g->raw & g->ena) >> b & 1) != 0);
}

static uint64_t wdt_ticks(struct tg *g, int stage)
{
    uint64_t pre = g->r[WDT_CFG1 >> 2] >> 16; if (!pre) pre = 1;
    uint64_t t = g->r[(WDT_CFG2 >> 2) + stage];
    return (t ? t : 1) * pre;
}
static void wdt_arm(struct tg *g, uint64_t apb)
{
    uint32_t c = g->r[WDT_CFG0 >> 2];
    if (!(c >> 31) && !(c & WDT_FLASHBOOT)) { g->wdt_deadline = UINT64_MAX; return; }
    g->wdt_deadline = apb + wdt_ticks(g, g->wdt_stage);
}
static uint32_t wdt_action(struct tg *g, int st)
{
    // Flash-boot mode (WDT_FLASHBOOT_MOD_EN, bit 14, reset value 1) runs the watchdog without EN, and stage 0 resets the system.
    if (!(g->r[WDT_CFG0 >> 2] >> 31) && st == 0) return 3;
    return (g->r[WDT_CFG0 >> 2] >> (29 - 2 * st)) & 3;
}

static uint32_t rd(void *ctx, uint32_t off, uint64_t cyc)
{
    struct tg *g = ctx;
    if (off < 2 * T_STRIDE) {
        struct timer *t = &g->t[off / T_STRIDE];
        switch (off % T_STRIDE) {
        case T_CFG: return t->cfg;
        case T_LO: return (uint32_t)t->latched;
        case T_HI: return (uint32_t)(t->latched >> 32);
        case T_ALARMLO: return (uint32_t)t->alarm;
        case T_ALARMHI: return (uint32_t)(t->alarm >> 32);
        case T_LOADLO: return (uint32_t)t->load;
        case T_LOADHI: return (uint32_t)(t->load >> 32);
        }
        return 0;
    }
    switch (off) {
    case INT_RAW: return g->raw;
    case INT_ST: return g->raw & g->ena;
    case INT_ENA: return g->ena;
    case CALI_CFG: return g->r[off >> 2];
    }
    return g->r[(off >> 2) % (0x100 / 4)];
}

static void wr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc)
{
    struct tg *g = ctx;
    uint64_t apb = esp32_apb_now(cyc);
    if (off < 2 * T_STRIDE) {
        struct timer *t = &g->t[off / T_STRIDE];
        switch (off % T_STRIDE) {
        case T_CFG: sync(t, apb); if (!(t->cfg & C_EN) && (v & C_EN)) t->ref_apb = apb; t->cfg = v & ~(1u << 9) /* keep reserved clear */; return;
        case T_UPDATE: sync(t, apb); t->latched = t->val; return;
        case T_ALARMLO: t->alarm = (t->alarm & ~0xFFFFFFFFull) | v; return;
        case T_ALARMHI: t->alarm = (t->alarm & 0xFFFFFFFFull) | ((uint64_t)v << 32); return;
        case T_LOADLO: t->load = (t->load & ~0xFFFFFFFFull) | v; return;
        case T_LOADHI: t->load = (t->load & 0xFFFFFFFFull) | ((uint64_t)v << 32); return;
        case T_LOAD: t->val = t->load; t->ref_apb = apb; return;
        }
        return;
    }
    int wprot_ok = g->r[WDT_WPROT >> 2] == WDT_KEY;
    switch (off) {
    case INT_RAW: case INT_ST: return;
    case INT_ENA: g->ena = v; irq_update(g); return;
    case INT_CLR: g->raw &= ~v; irq_update(g); return;
    case WDT_WPROT: g->r[off >> 2] = v; return;
    case WDT_FEED: if (wprot_ok) { g->wdt_stage = 0; wdt_arm(g, apb); } return;
    case CALI_CFG:
        // Calibration of the RTC slow clock against XTAL: completes at once (assumed). Result = XTAL clocks per CALI_MAX slow clocks.
        g->r[off >> 2] = v & ~(1u << 31);
        if (v >> 31) {
            uint64_t slow = (v >> 16) & 0x7FFF;
            uint64_t xt = slow * esp32_clk.xtal_hz / esp32_clk.rtc_hz;
            g->r[CALI_CFG >> 2] |= 1u << 15;                         // RDY
            g->r[CALI_RES >> 2] = (uint32_t)(xt << 7);
        }
        return;
    }
    if (off >= WDT_CFG0 && off <= WDT_CFG2 + 12) {
        if (!wprot_ok) return;
        g->r[off >> 2] = v;
        if (off == WDT_CFG0 && !(v >> 31)) g->wdt_stage = 0;
        wdt_arm(g, apb);
        return;
    }
    g->r[(off >> 2) % (0x100 / 4)] = v;
}

static uint64_t due(void *ctx)
{
    struct tg *g = ctx;
    uint64_t d = UINT64_MAX;
    for (int i = 0; i < 2; i++) {
        struct timer *t = &g->t[i];
        if (!(t->cfg & C_EN) || !(t->cfg & C_ALARM_EN)) continue;
        uint64_t steps = (t->cfg & C_INC) ? (t->alarm > t->val ? t->alarm - t->val : 0) : (t->val > t->alarm ? t->val - t->alarm : 0);
        d = esp32_min(d, esp32_apb_cyc(t->ref_apb + steps * divider(t)));
    }
    if (g->wdt_deadline != UINT64_MAX) d = esp32_min(d, esp32_apb_cyc(g->wdt_deadline));
    return d;
}

static void event(void *ctx, uint64_t cyc)
{
    struct tg *g = ctx;
    uint64_t apb = esp32_apb_now(cyc);
    for (int i = 0; i < 2; i++) {
        struct timer *t = &g->t[i];
        sync(t, apb);
        if (!(t->cfg & C_EN) || !(t->cfg & C_ALARM_EN)) continue;
        int hit = (t->cfg & C_INC) ? t->val >= t->alarm : t->val <= t->alarm;
        if (!hit) continue;
        if (t->cfg & ((1u << 11) | (1u << 12))) g->raw |= 1u << i;
        t->cfg &= ~C_ALARM_EN;                                   // the alarm disarms itself
        if (t->cfg & C_AUTORELOAD) { t->val = t->load; t->ref_apb = apb; t->cfg |= C_ALARM_EN; }
    }
    if (g->wdt_deadline != UINT64_MAX && apb >= g->wdt_deadline) {
        uint32_t a = wdt_action(g, g->wdt_stage);
        if (a == 1) g->raw |= 1u << 2;
        else if (a == 2) esp32_reset_request(ESP32_RESET_CPU, ESP32_RST_TGWDT_CPU);
        else if (a == 3) esp32_reset_request(ESP32_RESET_SYSTEM, g->idx ? ESP32_RST_TG1WDT_SYS : ESP32_RST_TG0WDT_SYS);
        if (g->wdt_stage < 3) g->wdt_stage++;
        if (wdt_action(g, g->wdt_stage)) g->wdt_deadline = apb + wdt_ticks(g, g->wdt_stage); else g->wdt_deadline = UINT64_MAX;
    }
    irq_update(g);
}

static void rst(void *ctx, int cold)
{
    struct tg *g = ctx;
    int idx = g->idx; uint32_t base = g->base;
    memset(g, 0, sizeof *g);
    g->idx = idx; g->base = base;
    g->t[0].cfg = g->t[1].cfg = C_INC | C_AUTORELOAD | (1u << 13);         // reset value 0x60002000: divider 1
    g->r[WDT_CFG1 >> 2] = 1u << 16;
    g->r[(WDT_CFG2 >> 2)] = g->r[(WDT_CFG2 >> 2) + 1] = g->r[(WDT_CFG2 >> 2) + 2] = g->r[(WDT_CFG2 >> 2) + 3] = 26000000u;
    g->wdt_deadline = UINT64_MAX;
    irq_update(g);
}

// DPORT_PERIP_RST_EN bit 13 (group 0) / 15 (group 1) put the group back in its reset state. That includes WDTCONFIG0: flash-boot
// mode is on again, so the watchdog runs and resets the system after WDTCONFIG2[0] ticks (26,000,000 APB ticks, about 0.33 s at
// 80 MHz) unless software disables it again. Real board: hwtest_all resetting TIMG0 for its timer test was reset with rst:0x7.
// The power-on state of the emulator stays "bootloader already disabled it".
void esp32_timg_group_reset(int idx, uint64_t cyc)
{
    struct tg *g = &tgs[idx];
    rst(g, 0);
    g->r[WDT_CFG0 >> 2] = WDT_FLASHBOOT | (1u << 15) | (1u << 18);
    g->wdt_stage = 0;
    wdt_arm(g, esp32_apb_now(cyc));
}

void esp32_timg_init(void)
{
    static const struct esp32_bus_ops ops = { rd, wr, due, event, rst };
    for (int i = 0; i < 2; i++) {
        tgs[i].idx = i; tgs[i].base = i ? 0x3FF60000u : 0x3FF5F000u;
        esp32_bus_register(i ? "timg1" : "timg0", tgs[i].base, 0x1000, ESP32_BUS_APB, &ops, &tgs[i]);
    }
}
