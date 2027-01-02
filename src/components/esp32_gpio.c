// GPIO (0x3FF44000) with the GPIO matrix, and IO_MUX (0x3FF49000).
// Pins 0..39. Output: matrix signal (FUNC_OUT_SEL) or the GPIO_OUT register; input: external drive. Peripheral input signals
// reach pins through FUNC_IN_SEL (matrix only: the direct IO_MUX input path is not modelled).
#include "esp32_periph_internal.h"

#define NPIN 40
#define GPIO_BASE 0x3FF44000u
#define MUX_BASE  0x3FF49000u
enum {
    G_OUT = 0x04, G_OUT_W1TS = 0x08, G_OUT_W1TC = 0x0C, G_OUT1 = 0x10, G_OUT1_W1TS = 0x14, G_OUT1_W1TC = 0x18,
    G_EN = 0x20, G_EN_W1TS = 0x24, G_EN_W1TC = 0x28, G_EN1 = 0x2C, G_EN1_W1TS = 0x30, G_EN1_W1TC = 0x34,
    G_STRAP = 0x38, G_IN = 0x3C, G_IN1 = 0x40, G_ST = 0x44, G_ST_W1TS = 0x48, G_ST_W1TC = 0x4C,
    G_ST1 = 0x50, G_ST1_W1TS = 0x54, G_ST1_W1TC = 0x58,
    G_ACPU_INT = 0x60, G_PCPU_INT = 0x68, G_ACPU_INT1 = 0x74, G_PCPU_INT1 = 0x7C,
    G_PIN0 = 0x88, G_IN_SEL = 0x130, G_OUT_SEL = 0x530,
};
static const uint8_t mux_off[NPIN] = {                   // IO_MUX register offset of each GPIO
    0x44, 0x88, 0x40, 0x84, 0x48, 0x6C, 0x60, 0x64, 0x68, 0x54, 0x58, 0x5C, 0x34, 0x38, 0x30, 0x3C, 0x4C, 0x50, 0x70, 0x74,
    0x78, 0x7C, 0x80, 0x8C, 0, 0x24, 0x28, 0x2C, 0, 0, 0, 0, 0x1C, 0x20, 0x14, 0x18, 0x04, 0x08, 0x0C, 0x10 };

static uint32_t out[2], en[2], status[2];
static uint32_t pin_cfg[NPIN], out_sel[NPIN], in_sel[256];
static uint32_t mux[0x100 / 4];
static uint64_t ext_lvl;                                 // externally driven levels
static uint64_t last_drv_lvl, last_lvl, last_drv;        // bitmaps of pins for edge/hook detection
static uint8_t sig_lvl[256], sig_oen[256];
static esp32_gpio_out_fn out_hook;

void esp32_gpio_set_out_hook(esp32_gpio_out_fn fn) { out_hook = fn; }

static int valid_pin(int p) { return p >= 0 && p < NPIN && !(p == 24 || (p >= 28 && p <= 31)); }
static int mcu_sel(int p) { return mux_off[p] || p == 0 ? (mux[mux_off[p] >> 2] >> 12) & 7 : 2; }

// Is the pin driven by the chip, and to what level.
static int drive(int p, uint64_t cyc, int *lvl)
{
    if (!valid_pin(p) || p >= 34 || mcu_sel(p) != 2) return 0;
    uint32_t sel = out_sel[p] & 0x1FF;
    int sig = sel < 256 ? (int)sel : -1;
    int l, oen;
    if (sig < 0) { l = (out[p >> 5] >> (p & 31)) & 1; }
    else if (sig >= 71 && sig <= 86) { uint32_t v = esp32_ledc_level(sig - 71, cyc); l = v == 0xFFFFFFFFu ? 0 : (int)v; }
    else l = sig_lvl[sig];
    if (out_sel[p] & (1u << 9)) l ^= 1;
    if (out_sel[p] & (1u << 10) || sig < 0) oen = (en[p >> 5] >> (p & 31)) & 1;
    else oen = sig_oen[sig];
    if (out_sel[p] & (1u << 11)) oen ^= 1;
    if (oen && l && ((pin_cfg[p] >> 2) & 1)) oen = 0;        // GPIO_PINn_PAD_DRIVER: open drain, a 1 releases the pad
    *lvl = l;
    return oen;
}

// What the chip itself puts on the pad: its driven level, or 1 when it does not drive (released / input, as an I2C master sees it).
int esp32_gpio_chip_level(int p, uint64_t cyc)
{
    int l;
    return drive(p, cyc, &l) ? l : 1;
}

int esp32_gpio_pin_level(int p, uint64_t cyc)
{
    int l;
    if (drive(p, cyc, &l)) return l;
    return valid_pin(p) ? (int)((ext_lvl >> p) & 1) : 0;
}

static void irq_update(void)
{
    uint32_t pro0 = status[0], pro1 = status[1], app0 = status[0], app1 = status[1];
    uint32_t pm0 = 0, pm1 = 0, am0 = 0, am1 = 0;
    for (int p = 0; p < NPIN; p++) {
        uint32_t c = pin_cfg[p];
        if (c & (1u << 15)) { if (p < 32) pm0 |= 1u << p; else pm1 |= 1u << (p - 32); }
        if (c & (1u << 13)) { if (p < 32) am0 |= 1u << p; else am1 |= 1u << (p - 32); }
    }
    esp32_irq_set_core(0, ESP32_SRC_GPIO, ((pro0 & pm0) | (pro1 & pm1)) != 0);
    esp32_irq_set_core(1, ESP32_SRC_GPIO, ((app0 & am0) | (app1 & am1)) != 0);
}

static int in_reeval;                                    // set_input from an out hook must not re-enter

void esp32_gpio_reevaluate(uint64_t cyc)
{
    int changed = 0;
    if (in_reeval) return;
    in_reeval = 1;
    for (int p = 0; p < NPIN; p++) {
        if (!valid_pin(p)) continue;
        int dl, d = drive(p, cyc, &dl);
        int lvl = d ? dl : (int)((ext_lvl >> p) & 1);
        uint64_t bit = 1ull << p;
        int old_lvl = (last_lvl & bit) != 0;
        int old_drv_l = (last_drv_lvl & bit) != 0, old_drv = (last_drv & bit) != 0;
        if (d != old_drv || (d && dl != old_drv_l)) {
            if (out_hook && d) out_hook(p, dl, cyc);
            else if (out_hook && !d && old_drv) out_hook(p, lvl, cyc);
        }
        last_drv = d ? last_drv | bit : last_drv & ~bit;
        last_drv_lvl = dl && d ? last_drv_lvl | bit : last_drv_lvl & ~bit;
        uint32_t type = (pin_cfg[p] >> 7) & 7;
        int set = 0;
        if (lvl != old_lvl) set = (lvl && (type & 1) && type <= 3) || (!lvl && (type & 2) && type <= 3);
        if ((type == 4 && !lvl) || (type == 5 && lvl)) set = 1;
        if (set && !(status[p >> 5] >> (p & 31) & 1)) { status[p >> 5] |= 1u << (p & 31); changed = 1; }
        last_lvl = lvl ? last_lvl | bit : last_lvl & ~bit;
    }
    (void)changed;
    in_reeval = 0;
    irq_update();
}

void esp32_gpio_set_input(int p, int level, uint64_t cyc)
{
    if (!valid_pin(p)) return;
    ext_lvl = level ? ext_lvl | (1ull << p) : ext_lvl & ~(1ull << p);
    esp32_gpio_reevaluate(cyc);
}

void esp32_gpio_periph_out(int sig, int level, int oen, uint64_t cyc)
{
    if (sig < 0 || sig > 255) return;
    sig_lvl[sig] = level != 0; sig_oen[sig] = oen != 0;
    esp32_gpio_reevaluate(cyc);
}

// 1 when peripheral input `in_sig` is routed through the matrix to a pad that drives output signal `out_sig` (a pad loopback
// such as UART1 TX to UART1 RX on one pin, as IDF's internal loopback and ESP32fun's uart_dma tests set it up).
int esp32_gpio_routes(int out_sig, int in_sig)
{
    if (in_sig < 0 || in_sig > 255) return 0;
    uint32_t s = in_sel[in_sig];
    int g = s & 0x3F;
    return (s & 0x80) && g < NPIN && (out_sel[g] & 0x1FF) == (uint32_t)out_sig;
}

uint32_t esp32_gpio_periph_in(int sig, uint64_t cyc)
{
    if (sig < 0 || sig > 255) return 0;
    uint32_t s = in_sel[sig];
    int v;
    if (!(s & 0x80)) return 0;                              // direct IO_MUX path: not modelled
    int g = s & 0x3F;
    v = g == 0x30 ? 0 : g == 0x38 ? 1 : g < NPIN ? esp32_gpio_pin_level(g, cyc) : 0;
    return (v ^ ((s >> 6) & 1)) & 1;
}

static uint32_t levels(int hi, uint64_t cyc)
{
    uint32_t v = 0;
    for (int b = 0; b < (hi ? 8 : 32); b++) v |= (uint32_t)esp32_gpio_pin_level(hi * 32 + b, cyc) << b;
    return v;
}
static uint32_t int_view(int core, int hi)
{
    uint32_t v = 0;
    for (int b = 0; b < (hi ? 8 : 32); b++) {
        int p = hi * 32 + b;
        if ((status[hi] >> b & 1) && (pin_cfg[p] >> (core == 0 ? 15 : 13) & 1)) v |= 1u << b;
    }
    return v;
}

static uint32_t rd(void *ctx, uint32_t off, uint64_t cyc)
{
    switch (off) {
    case G_OUT: return out[0];
    case G_OUT1: return out[1] & 0xFF;
    case G_EN: return en[0];
    case G_EN1: return en[1] & 0xFF;
    case G_STRAP: return 0x12;                    // boot strapping pins (assumed: SPI boot, 3.3 V flash)
    case G_IN: return levels(0, cyc);
    case G_IN1: return levels(1, cyc);
    case G_ST: return status[0];
    case G_ST1: return status[1] & 0xFF;
    case G_ACPU_INT: return int_view(1, 0);
    case G_ACPU_INT1: return int_view(1, 1);
    case G_PCPU_INT: return int_view(0, 0);
    case G_PCPU_INT1: return int_view(0, 1);
    }
    if (off >= G_PIN0 && off < G_PIN0 + 4 * NPIN) return pin_cfg[(off - G_PIN0) >> 2];
    if (off >= G_IN_SEL && off < G_IN_SEL + 4 * 256) return in_sel[(off - G_IN_SEL) >> 2];
    if (off >= G_OUT_SEL && off < G_OUT_SEL + 4 * NPIN) return out_sel[(off - G_OUT_SEL) >> 2];
    return 0;
}

static void wr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc)
{
    switch (off) {
    case G_OUT: out[0] = v; break;
    case G_OUT_W1TS: out[0] |= v; break;
    case G_OUT_W1TC: out[0] &= ~v; break;
    case G_OUT1: out[1] = v & 0xFF; break;
    case G_OUT1_W1TS: out[1] |= v & 0xFF; break;
    case G_OUT1_W1TC: out[1] &= ~v; break;
    case G_EN: en[0] = v; break;
    case G_EN_W1TS: en[0] |= v; break;
    case G_EN_W1TC: en[0] &= ~v; break;
    case G_EN1: en[1] = v & 0xFF; break;
    case G_EN1_W1TS: en[1] |= v & 0xFF; break;
    case G_EN1_W1TC: en[1] &= ~v; break;
    case G_ST: status[0] = v; break;
    case G_ST_W1TS: status[0] |= v; break;
    case G_ST_W1TC: status[0] &= ~v; break;
    case G_ST1: status[1] = v & 0xFF; break;
    case G_ST1_W1TS: status[1] |= v & 0xFF; break;
    case G_ST1_W1TC: status[1] &= ~v; break;
    default:
        if (off >= G_PIN0 && off < G_PIN0 + 4 * NPIN) pin_cfg[(off - G_PIN0) >> 2] = v & 0x3FFFFu;
        else if (off >= G_IN_SEL && off < G_IN_SEL + 4 * 256) in_sel[(off - G_IN_SEL) >> 2] = v & 0xFF;
        else if (off >= G_OUT_SEL && off < G_OUT_SEL + 4 * NPIN) out_sel[(off - G_OUT_SEL) >> 2] = v & 0xFFF;
        break;
    }
    esp32_gpio_reevaluate(cyc);
}

static void rst(void *ctx, int cold)
{
    memset(out, 0, sizeof out); memset(en, 0, sizeof en); memset(status, 0, sizeof status);
    memset(pin_cfg, 0, sizeof pin_cfg); memset(in_sel, 0, sizeof in_sel);
    memset(sig_lvl, 0, sizeof sig_lvl); memset(sig_oen, 1, sizeof sig_oen);
    for (int p = 0; p < NPIN; p++) out_sel[p] = 0x100;      // simple GPIO output
    last_drv = last_drv_lvl = last_lvl = 0;
    for (unsigned i = 0; i < sizeof mux / 4; i++) mux[i] = 0x2800;
    irq_update();
}

static uint32_t mrd(void *ctx, uint32_t off, uint64_t cyc) { return (off >> 2) < sizeof mux / 4 ? mux[off >> 2] : 0; }
static void mwr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc)
{
    if ((off >> 2) < sizeof mux / 4) mux[off >> 2] = v;
    esp32_gpio_reevaluate(cyc);
}

void esp32_gpio_init(void)
{
    static const struct esp32_bus_ops ops = { rd, wr, NULL, NULL, rst };
    static const struct esp32_bus_ops mops = { mrd, mwr, NULL, NULL, NULL };
    esp32_bus_register("gpio", GPIO_BASE, 0x1000, ESP32_BUS_APB, &ops, NULL);
    esp32_bus_register("io_mux", MUX_BASE, 0x1000, ESP32_BUS_APB, &mops, NULL);
}
