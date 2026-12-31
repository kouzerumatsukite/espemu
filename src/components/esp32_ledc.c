// LEDC PWM (0x3FF59000): 4 high-speed + 4 low-speed timers, 8 + 8 channels. The waveform is computed from the time when a pin
// samples it (esp32_ledc_level), so no events are needed except timer-overflow interrupts. Hardware fade is not modelled:
// a duty write takes effect at the next period start.
#include "esp32_periph_internal.h"

enum {
    L_HSTIMER = 0x140, L_LSTIMER = 0x160, L_INT_RAW = 0x180, L_INT_ST = 0x184, L_INT_ENA = 0x188, L_INT_CLR = 0x18C, L_CONF = 0x190,
};
struct ch { uint32_t conf0, hpoint, duty, conf1; uint32_t applied; uint64_t apply_apb; uint32_t pending; int has_pending; };
struct tm { uint32_t conf; uint64_t ref_apb; };
static struct ch ch[16];
static struct tm tm[8];                         // 0..3 high speed, 4..7 low speed
static uint32_t raw, ena, conf;
static uint64_t ovf_next[8];                    // APB clock of the next wrap of each timer with its overflow interrupt enabled (0 = none)

static void arm_ovf(int i, uint64_t apb);

static uint32_t t_res(const struct tm *t) { uint32_t r = t->conf & 0x1F; if (!r) r = 1; return r; }
static uint64_t t_div(const struct tm *t) { uint64_t d = (t->conf >> 5) & 0x3FFFF; return d ? d : 256; }   // 8 fractional bits
static int t_running(const struct tm *t) { return !(t->conf & (1u << 23)) && !(t->conf & (1u << 24)); }
// Period of one counter wrap in APB clocks, scaled by 256.
static uint64_t t_period256(const struct tm *t) { return ((uint64_t)1 << t_res(t)) * t_div(t); }
static uint32_t t_count(const struct tm *t, uint64_t apb)
{
    uint64_t el = (apb - t->ref_apb) * 256;
    return (uint32_t)((el / t_div(t)) & (((uint64_t)1 << t_res(t)) - 1));
}
static uint64_t t_next_wrap_apb(const struct tm *t, uint64_t apb)
{
    uint64_t p = t_period256(t), el = (apb - t->ref_apb) * 256;
    uint64_t next = (el / p + 1) * p;
    return t->ref_apb + (next + 255) / 256;
}

static void settle(int c, uint64_t apb)
{
    if (ch[c].has_pending && apb >= ch[c].apply_apb) { ch[c].applied = ch[c].pending; ch[c].has_pending = 0; }
}

uint32_t esp32_ledc_level(int c, uint64_t cyc)
{
    if (c < 0 || c > 15) return 0xFFFFFFFFu;
    struct ch *h = &ch[c];
    if (!(h->conf0 & 4)) return 0xFFFFFFFFu;                          // SIG_OUT_EN off: the channel does not drive its signal
    struct tm *t = &tm[(c < 8 ? 0 : 4) + (h->conf0 & 3)];
    uint64_t apb = esp32_apb_now(cyc);
    settle(c, apb);
    if (!t_running(t)) return (h->conf0 >> 3) & 1;
    uint32_t res = t_res(t), cnt = t_count(t, apb), mask = (1u << res) - 1;
    uint32_t duty = h->applied >> 4;
    if (duty >= (1u << res)) return 1;
    if (!duty) return (h->conf0 >> 3) & 1 ? 1 : 0;                   // zero duty: idle level (assumed)
    return ((cnt - h->hpoint) & mask) < duty;
}

static uint32_t rd(void *ctx, uint32_t off, uint64_t cyc)
{
    if (off < 0x140) {
        int c = off < 0xA0 ? off / 0x14 : 8 + (off - 0xA0) / 0x14;           // HS channels at 0x00, LS channels at 0xA0 (stride 0x14)
        uint32_t f = off < 0xA0 ? off % 0x14 : (off - 0xA0) % 0x14;
        if (c > 15) return 0;
        switch (f) { case 0: return ch[c].conf0; case 4: return ch[c].hpoint; case 8: return ch[c].duty; case 0xC: return ch[c].conf1;
                     case 0x10: settle(c, esp32_apb_now(cyc)); return ch[c].applied; }
        return 0;
    }
    if (off >= L_HSTIMER && off < L_LSTIMER + 32) {
        int i = off < L_LSTIMER ? (off - L_HSTIMER) / 8 : 4 + (off - L_LSTIMER) / 8;
        if (i > 7) return 0;
        if ((off & 4)) return t_count(&tm[i], esp32_apb_now(cyc));       // VALUE
        return tm[i].conf;
    }
    switch (off) { case L_INT_RAW: return raw; case L_INT_ST: return raw & ena; case L_INT_ENA: return ena; case L_CONF: return conf; }
    return 0;
}

static void wr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc)
{
    uint64_t apb = esp32_apb_now(cyc);
    if (off < 0x140) {
        int c = off < 0xA0 ? off / 0x14 : 8 + (off - 0xA0) / 0x14;           // HS channels at 0x00, LS channels at 0xA0 (stride 0x14)
        uint32_t f = off < 0xA0 ? off % 0x14 : (off - 0xA0) % 0x14;
        if (c > 15) return;
        switch (f) {
        case 0: ch[c].conf0 = v & 0x1F; break;
        case 4: ch[c].hpoint = v & 0xFFFFF; break;
        case 8: ch[c].duty = v & 0x1FFFFFF; break;
        case 0xC:
            ch[c].conf1 = v & 0x7FFFFFFFu;
            if (v >> 31) {                                              // DUTY_START: latch at the next period start
                struct tm *t = &tm[(c < 8 ? 0 : 4) + (ch[c].conf0 & 3)];
                settle(c, apb);
                ch[c].pending = ch[c].duty; ch[c].has_pending = 1; ch[c].apply_apb = t_next_wrap_apb(t, apb);
                if (!t_running(t)) { ch[c].applied = ch[c].pending; ch[c].has_pending = 0; }
            }
            break;
        }
        return;
    }
    if (off >= L_HSTIMER && off < L_LSTIMER + 32) {
        int i = off < L_LSTIMER ? (off - L_HSTIMER) / 8 : 4 + (off - L_LSTIMER) / 8;
        if (i > 7 || (off & 4)) return;
        uint32_t old = tm[i].conf;
        uint32_t cnt_before = t_count(&tm[i], apb);
        tm[i].conf = v & 0x7FFFFFFu;
        if ((old ^ tm[i].conf) & 0x7FFFFFu) tm[i].ref_apb = apb;   // resolution / divider changed: restart
        if (tm[i].conf & (1u << 24)) tm[i].ref_apb = apb;                                      // RST holds the counter at 0
        else if ((old & (1u << 23)) && !(tm[i].conf & (1u << 23))) tm[i].ref_apb = apb - (uint64_t)cnt_before * t_div(&tm[i]) / 256;   // resume
        arm_ovf(i, apb);
        return;
    }
    switch (off) {
    case L_INT_ENA: ena = v; for (int i = 0; i < 8; i++) arm_ovf(i, apb); esp32_irq_set(ESP32_SRC_LEDC, (raw & ena) != 0); break;
    case L_INT_CLR: raw &= ~v; esp32_irq_set(ESP32_SRC_LEDC, (raw & ena) != 0); break;
    case L_CONF: conf = v; break;
    }
}

static void arm_ovf(int i, uint64_t apb)
{
    ovf_next[i] = ((ena >> i & 1) && t_running(&tm[i])) ? t_next_wrap_apb(&tm[i], apb) : 0;
}

static uint64_t due(void *ctx)
{
    uint64_t d = UINT64_MAX;
    for (int i = 0; i < 8; i++) if (ovf_next[i]) d = esp32_min(d, esp32_apb_cyc(ovf_next[i]));
    return d;
}

static void event(void *ctx, uint64_t cyc)
{
    uint64_t apb = esp32_apb_now(cyc);
    for (int i = 0; i < 8; i++)
        if (ovf_next[i] && ovf_next[i] <= apb) { raw |= 1u << i; arm_ovf(i, apb); }
    esp32_irq_set(ESP32_SRC_LEDC, (raw & ena) != 0);
}

static void rst(void *ctx, int cold)
{
    memset(ch, 0, sizeof ch); memset(tm, 0, sizeof tm); memset(ovf_next, 0, sizeof ovf_next); raw = ena = conf = 0;
    for (int i = 0; i < 8; i++) tm[i].conf = 1u << 23;                   // paused after reset (assumed)
    esp32_irq_set(ESP32_SRC_LEDC, 0);
}

void esp32_ledc_init(void)
{
    static const struct esp32_bus_ops ops = { rd, wr, due, event, rst };
    esp32_bus_register("ledc", 0x3FF59000u, 0x1000, ESP32_BUS_APB, &ops, NULL);
}
