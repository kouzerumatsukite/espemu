// DPORT (0x3FF00000): CPU/peripheral clock config, APP CPU control, the interrupt matrix (69 sources x 2 cores -> CPU line).
#include "esp32_periph_internal.h"

#define DPORT_BASE 0x3FF00000u
enum {
    D_APPCPU_A = 0x02C, D_APPCPU_B = 0x030, D_APPCPU_C = 0x034, D_APPCPU_D = 0x038,
    D_CPU_PER_CONF = 0x03C, D_FROM_CPU0 = 0x0DC, D_PRO_STATUS0 = 0x0EC, D_APP_STATUS0 = 0x0F8,
    D_PRO_MAP = 0x104, D_APP_MAP = 0x218, D_MAP_END = 0x218 + 4 * ESP32_NUM_IRQ_SOURCES,
    D_PERIP_CLK_EN = 0x0C0, D_PERIP_RST_EN = 0x0C4,
};

extern uint32_t esp32_irq_gen;
uint8_t esp32_irq_map[2][ESP32_NUM_IRQ_SOURCES];
static uint32_t regs[0x1000 / 4];
static esp32_dport_write_fn wr_hook;

void esp32_dport_set_write_hook(esp32_dport_write_fn fn) { wr_hook = fn; }
void esp32_dport_poke(uint32_t off, uint32_t v) { if (off < sizeof regs) regs[off >> 2] = v; }

int esp32_appcpu_running(void)
{
    return (regs[D_APPCPU_B >> 2] & 1) && !(regs[D_APPCPU_A >> 2] & 1) && !(regs[D_APPCPU_C >> 2] & 1);
}
uint32_t esp32_appcpu_boot_addr(void) { return regs[D_APPCPU_D >> 2]; }

// Interrupt status words: bit s of PRO_INTR_STATUS_n = source 32n+s is asserted (raw level, before the map).
static uint32_t status_word(int core, int n)
{
    uint32_t v = 0;
    for (int b = 0; b < 32; b++) {
        int s = n * 32 + b;
        if (s < ESP32_NUM_IRQ_SOURCES && esp32_irq_level(core, s)) v |= 1u << b;
    }
    return v;
}

static uint32_t rd(void *ctx, uint32_t off, uint64_t cyc)
{
    if (off >= D_PRO_STATUS0 && off < D_PRO_STATUS0 + 12) return status_word(0, (off - D_PRO_STATUS0) >> 2);
    if (off >= D_APP_STATUS0 && off < D_APP_STATUS0 + 12) return status_word(1, (off - D_APP_STATUS0) >> 2);
    if (off >= D_PRO_MAP && off < D_APP_MAP) return esp32_irq_map[0][(off - D_PRO_MAP) >> 2];
    if (off >= D_APP_MAP && off < D_MAP_END) return esp32_irq_map[1][(off - D_APP_MAP) >> 2];
    return off < sizeof regs ? regs[off >> 2] : 0;
}

static void wr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc)
{
    if (off >= D_PRO_MAP && off < D_PRO_MAP + 4 * ESP32_NUM_IRQ_SOURCES) { esp32_irq_map[0][(off - D_PRO_MAP) >> 2] = v & 31; esp32_irq_gen++; esp32_irq_route_changed(0, (off - D_PRO_MAP) >> 2, v & 31); return; }
    if (off >= D_APP_MAP && off < D_MAP_END) { esp32_irq_map[1][(off - D_APP_MAP) >> 2] = v & 31; esp32_irq_gen++; esp32_irq_route_changed(1, (off - D_APP_MAP) >> 2, v & 31); return; }
    if (off >= D_FROM_CPU0 && off < D_FROM_CPU0 + 16) {               // software interrupts: level = bit 0 of the register
        regs[off >> 2] = v & 1;
        esp32_irq_set(ESP32_SRC_FROM_CPU0 + ((off - D_FROM_CPU0) >> 2), v & 1);
        return;
    }
    if (off < sizeof regs) regs[off >> 2] = v;
    if (off == D_CPU_PER_CONF) { esp32_clk_cfg.cpuperiod_sel = v & 3; esp32_clk_update(cyc); }
    if (off == D_PERIP_RST_EN) {
        if (v & (1u << 13)) esp32_timg_group_reset(0, cyc);
        if (v & (1u << 15)) esp32_timg_group_reset(1, cyc);
    }
    if (wr_hook) wr_hook(off, v, cyc);
}

static void rst(void *ctx, int cold)
{
    memset(regs, 0, sizeof regs);
    for (int c = 0; c < 2; c++) memset(esp32_irq_map[c], 16, sizeof esp32_irq_map[c]);
    regs[D_APPCPU_A >> 2] = 1;                 // APP CPU held in reset until software releases it (assumed reset value)
    regs[D_PERIP_CLK_EN >> 2] = 0xF9C1E06Fu;   // reset values from the register description (assumed)
    regs[D_PERIP_RST_EN >> 2] = 0;
    esp32_clk_cfg.cpuperiod_sel = 0;
    esp32_irq_gen++;
}

void esp32_dport_init(void)
{
    static const struct esp32_bus_ops ops = { rd, wr, NULL, NULL, rst };
    esp32_bus_register("dport", DPORT_BASE, 0x1000, ESP32_BUS_DPORT, &ops, NULL);
}
