// ESP32 peripheral bus: window registry, access cost, clock domains, interrupt source levels, reset requests.
#include "esp32_periph_internal.h"
#include <stdio.h>

#define MAX_WIN 48

struct win {
    const char *name; uint32_t base, size; enum esp32_bus bus;
    struct esp32_bus_ops ops; void *ctx;
};
static struct win wins[MAX_WIN];
static int nwin;
static int last_win;

// Costs in APB clocks. Assumptions pending HWTEST (docs/ESP32.md): APB peripherals answer in about 7 APB clocks for a read,
// a posted write occupies the bridge for 4; DPORT is on a shorter path; RTC registers pay the extra RTC bridge.
struct esp32_cost esp32_cost = { .apb_rd = 7, .apb_wr = 4, .dport_rd = 3, .dport_wr = 2, .rtc_rd = 17, .rtc_wr = 14 };

struct esp32_clk esp32_clk = { .cpu_hz = 80000000u, .apb_hz = 80000000u, .xtal_hz = 40000000u, .rtc_hz = 150000u };
struct esp32_dom esp32_dom_apb, esp32_dom_rtc;
struct esp32_clk_cfg esp32_clk_cfg = { .soc_clk_sel = 1, .cpuperiod_sel = 0, .pre_div = 0, .rc8m_hz = 8500000u };

const struct esp32_clk *esp32_clk_get(void) { return &esp32_clk; }
uint64_t esp32_apb_now(uint64_t cyc) { return esp32_dom_now(&esp32_dom_apb, esp32_clk.apb_hz, cyc); }
uint64_t esp32_rtc_now(uint64_t cyc) { return esp32_dom_now(&esp32_dom_rtc, esp32_clk.rtc_hz, cyc); }

void esp32_clk_set_rc8m(uint32_t hz) { esp32_clk_cfg.rc8m_hz = hz ? hz : 8500000u; esp32_clk_update(esp32_dom_apb.base); }
void esp32_clk_set_xtal(uint32_t hz) { esp32_clk.xtal_hz = hz; esp32_clk_update(esp32_dom_apb.base); }
void esp32_clk_set_rtc_slow(uint32_t hz)
{
    esp32_dom_rtc.acc = esp32_dom_now(&esp32_dom_rtc, esp32_clk.rtc_hz, esp32_dom_rtc.base);
    esp32_clk.rtc_hz = hz ? hz : 150000u;
}

void esp32_clk_update(uint64_t cyc)
{
    if (cyc < esp32_dom_apb.base) cyc = esp32_dom_apb.base;
    esp32_dom_apb.acc = esp32_dom_now(&esp32_dom_apb, esp32_clk.apb_hz, cyc); esp32_dom_apb.base = cyc;
    esp32_dom_rtc.acc = esp32_dom_now(&esp32_dom_rtc, esp32_clk.rtc_hz, cyc); esp32_dom_rtc.base = cyc;
    uint32_t cpu, apb;
    switch (esp32_clk_cfg.soc_clk_sel) {
    case 1:  cpu = esp32_clk_cfg.cpuperiod_sel == 2 ? 240000000u : esp32_clk_cfg.cpuperiod_sel == 1 ? 160000000u : 80000000u;
             apb = 80000000u; break;
    case 0:  cpu = apb = esp32_clk.xtal_hz / (esp32_clk_cfg.pre_div + 1); break;
    default: cpu = apb = esp32_clk_cfg.rc8m_hz; break;     // 8 MHz RC (APLL is not modelled)
    }
    if (!cpu) cpu = apb = 1000000u;
    esp32_clk.cpu_hz = cpu; esp32_clk.apb_hz = apb;
}

// ---- registry -------------------------------------------------------------------------------------------------------
int esp32_bus_register(const char *name, uint32_t base, uint32_t size, enum esp32_bus bus,
                       const struct esp32_bus_ops *ops, void *ctx)
{
    if (nwin >= MAX_WIN || !size || !ops || !ops->read || !ops->write) return -1;
    for (int i = 0; i < nwin; i++)
        if (base < wins[i].base + wins[i].size && wins[i].base < base + size) return -1;
    wins[nwin] = (struct win){ name, base, size, bus, *ops, ctx };
    nwin++;
    return 0;
}

static struct win *find(uint32_t a)
{
    struct win *w = &wins[last_win];
    if (nwin && a - w->base < w->size) return w;
    for (int i = 0; i < nwin; i++)
        if (a - wins[i].base < wins[i].size) { last_win = i; return &wins[i]; }
    return NULL;
}
int esp32_periph_mapped(uint32_t a) { return find(a) != NULL; }

int esp32_bus_count(void) { return nwin; }
int esp32_bus_info(int i, const char **name, uint32_t *base, uint32_t *size, enum esp32_bus *bus)
{
    if (i < 0 || i >= nwin) return -1;
    if (name) *name = wins[i].name;
    if (base) *base = wins[i].base;
    if (size) *size = wins[i].size;
    if (bus) *bus = wins[i].bus;
    return 0;
}

static uint32_t cost_of(enum esp32_bus bus, int wr)
{
    uint32_t n = bus == ESP32_BUS_DPORT ? (wr ? esp32_cost.dport_wr : esp32_cost.dport_rd)
               : bus == ESP32_BUS_RTC   ? (wr ? esp32_cost.rtc_wr : esp32_cost.rtc_rd)
                                        : (wr ? esp32_cost.apb_wr : esp32_cost.apb_rd);
    return (uint32_t)esp32_apb_to_cyc(n);
}

uint32_t esp32_periph_cost(uint32_t addr, int wr)
{
    struct win *w = find(addr);
    return cost_of(w ? w->bus : ESP32_BUS_APB, wr);
}

uint32_t esp32_periph_read(uint32_t addr, uint64_t cyc, uint32_t *cost)
{
    struct win *w = find(addr);
    if (cost) *cost = w ? cost_of(w->bus, 0) : cost_of(ESP32_BUS_APB, 0);
    return w ? w->ops.read(w->ctx, addr - w->base, cyc) : 0;
}

void esp32_periph_write(uint32_t addr, uint32_t v, uint64_t cyc, uint32_t *cost)
{
    struct win *w = find(addr);
    if (cost) *cost = w ? cost_of(w->bus, 1) : cost_of(ESP32_BUS_APB, 1);
    if (w) w->ops.write(w->ctx, addr - w->base, v, cyc);
}

uint64_t esp32_periph_due(void)
{
    uint64_t d = UINT64_MAX;
    for (int i = 0; i < nwin; i++) if (wins[i].ops.due) d = esp32_min(d, wins[i].ops.due(wins[i].ctx));
    return d;
}

void esp32_periph_event(uint64_t cyc)
{
    for (int i = 0; i < nwin; i++)
        if (wins[i].ops.event && wins[i].ops.due && wins[i].ops.due(wins[i].ctx) <= cyc) wins[i].ops.event(wins[i].ctx, cyc);
}

// ---- interrupt source levels ------------------------------------------------------------------------------------------
static uint32_t src_level[2][3];      // bit per source, per core
uint32_t esp32_irq_gen;
extern uint8_t esp32_irq_map[2][ESP32_NUM_IRQ_SOURCES];    // esp32_dport.c: 5-bit CPU line for each source

static esp32_irq_set_fn irq_set_sink;
static esp32_irq_route_fn irq_route_sink;
void esp32_irq_set_sinks(esp32_irq_set_fn set, esp32_irq_route_fn route) { irq_set_sink = set; irq_route_sink = route; }
void esp32_irq_route_changed(int core, int source, int line) { if (irq_route_sink) irq_route_sink(core, source, line); }

void esp32_irq_set_core(int core, int s, int level)
{
    if (s < 0 || s >= ESP32_NUM_IRQ_SOURCES) return;
    uint32_t *w = &src_level[core & 1][s >> 5], m = 1u << (s & 31);
    uint32_t n = level ? (*w | m) : (*w & ~m);
    if (n != *w) { *w = n; esp32_irq_gen++; if (irq_set_sink) irq_set_sink(core & 1, s, level != 0); }
}
void esp32_irq_set(int s, int level) { esp32_irq_set_core(0, s, level); esp32_irq_set_core(1, s, level); }
int esp32_irq_level(int core, int s) { return s >= 0 && s < ESP32_NUM_IRQ_SOURCES && (src_level[core & 1][s >> 5] >> (s & 31) & 1); }
uint32_t esp32_irq_generation(void) { return esp32_irq_gen; }

uint32_t esp32_irq_pending(int core)
{
    core &= 1;
    uint32_t m = 0;
    for (int s = 0; s < ESP32_NUM_IRQ_SOURCES; s++)
        if (src_level[core][s >> 5] >> (s & 31) & 1) m |= 1u << (esp32_irq_map[core][s] & 31);
    return m;
}

// ---- resets -----------------------------------------------------------------------------------------------------------
static int rst_scope, rst_cause;
void esp32_reset_request(int scope, int cause) { if (scope > rst_scope) { rst_scope = scope; rst_cause = cause; } }
int esp32_reset_pending(int *cause)
{
    int s = rst_scope;
    if (cause) *cause = rst_cause;
    if (s) esp32_rtc_note_reset(rst_cause);
    rst_scope = 0;
    return s;
}

void esp32_periph_reset(int cold)
{
    if (cold) {
        memset(&esp32_dom_apb, 0, sizeof esp32_dom_apb); memset(&esp32_dom_rtc, 0, sizeof esp32_dom_rtc);
        esp32_clk.rtc_hz = esp32_clk.rtc_hz ? esp32_clk.rtc_hz : 150000u;
    }
    memset(src_level, 0, sizeof src_level); esp32_irq_gen++;
    if (irq_route_sink) for (int c = 0; c < 2; c++) for (int s = 0; s < ESP32_NUM_IRQ_SOURCES; s++) irq_route_sink(c, s, -1);
    rst_scope = 0;
    for (int i = 0; i < nwin; i++) if (wins[i].ops.reset) wins[i].ops.reset(wins[i].ctx, cold);
    esp32_clk_update(esp32_dom_apb.base);        // after every window has reset its clock selection
}

void esp32_periph_init(void)
{
    nwin = 0; last_win = 0;
    esp32_dport_init(); esp32_rtc_init(); esp32_uart_init(); esp32_gpio_init(); esp32_timg_init();
    esp32_i2c_init(); esp32_ledc_init(); esp32_efuse_init();
    esp32_periph_reset(1);
}
