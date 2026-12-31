#include "dev32.h"
#include "x32_internal.h"
#include <string.h>
#include "components/esp32_spi.h"
#include "components/esp32_i2s.h"

void x32_devlib_register(void);

#define MAXDEV 32
static x32_dev_t devs[MAXDEV];
static int ndev;
uint32_t x32_dev_extra;
uint64_t x32_dev_due = UINT64_MAX;

void x32_dev_register(const x32_dev_t *d) { if (ndev < MAXDEV) devs[ndev++] = *d; }

// One line per device. Threads append here (a one-line merge each).
void x32_dev_init_all(void)
{
    ndev = 0;
    x32_devlib_register();                 // clocks, interrupt matrix maps, UART, GPIO, TIMG, RTC_CNTL, I2C, LEDC, eFuse (devlib32.c)
    esp32_spi_register();
    esp32_i2s_register();
}

void x32_dev_reset_all(bool power_on)
{
    x32_irq_reset();
    for (int i = 0; i < ndev; i++) if (devs[i].reset) devs[i].reset(power_on);
    x32_dev_changed();
}

static const x32_dev_t *find(uint32_t a)
{
    for (int i = 0; i < ndev; i++) if (a - devs[i].base < devs[i].size) return &devs[i];
    return NULL;
}

int x32_dev_read(uint32_t a, uint32_t pc, uint32_t *v)
{
    const x32_dev_t *d = find(a);
    if (!d || !d->read) return 0;
    x32_dev_extra = 0;
    *v = d->read(a, pc, &x32_dev_extra);
    return 1;
}

int x32_dev_write(uint32_t a, uint32_t v, uint32_t pc)
{
    const x32_dev_t *d = find(a);
    if (!d || !d->write) return 0;
    x32_dev_extra = 0;
    d->write(a, v, pc, &x32_dev_extra);
    x32_dev_changed();
    return 1;
}

void x32_dev_changed(void)
{
    uint64_t due = UINT64_MAX;
    for (int i = 0; i < ndev; i++) if (devs[i].next_event) { uint64_t t = devs[i].next_event(); if (t < due) due = t; }
    x32_dev_due = due;
}

void x32_dev_poll(void)
{
    for (int guard = 0; guard < 64 && x32_dev_due <= XE.tick; guard++) {
        for (int i = 0; i < ndev; i++)
            if (devs[i].next_event && devs[i].event) { uint64_t t = devs[i].next_event(); if (t <= XE.tick) devs[i].event(t); }
        x32_dev_changed();
    }
}

// ---- interrupt matrix ----
// One route per source and core (DPORT PRO_*_MAP / APP_*_MAP), one level per source and core. The result goes to the
// INTERRUPT bits of that core, which x32_core_intpend() finds whether the core is running or parked.
static int8_t route[2][X32_NSOURCES];
static uint8_t level[2][X32_NSOURCES];
// CPU lines 6, 7, 11, 15, 16 and 29 belong to the core itself (timers, software, profiling). The matrix does not drive
// them: mapping a source to one of them is how firmware disconnects it.
#define INTERNAL_LINES ((1u << 6) | (1u << 7) | (1u << 11) | (1u << 15) | (1u << 16) | (1u << 29))

void x32_irq_reset(void)
{
    memset(level, 0, sizeof level);
    for (int c = 0; c < 2; c++) for (int i = 0; i < X32_NSOURCES; i++) route[c][i] = -1;
}

static void recompute(int core, int line)
{
    uint32_t *ip = x32_core_intpend(core);
    for (int s = 0; s < X32_NSOURCES; s++) if (route[core][s] == line && level[core][s]) { *ip |= 1u << line; return; }
    *ip &= ~(1u << line);
}

void x32_irq_route_core(int core, int source, int cpu_line)
{
    core &= 1;
    if (source < 0 || source >= X32_NSOURCES) return;
    if (cpu_line >= 0 && (INTERNAL_LINES >> (cpu_line & 31) & 1)) cpu_line = -1;
    int old = route[core][source];
    route[core][source] = (int8_t)cpu_line;
    if (old >= 0) recompute(core, old);
    if (cpu_line >= 0) recompute(core, cpu_line);
}

void x32_irq_set_core(int core, int source, bool lv)
{
    core &= 1;
    if (source < 0 || source >= X32_NSOURCES) return;
    level[core][source] = lv;
    if (route[core][source] >= 0) recompute(core, route[core][source]);
}

void x32_irq_pulse_core(int core, int source)
{
    core &= 1;
    if (source < 0 || source >= X32_NSOURCES || route[core][source] < 0) return;
    *x32_core_intpend(core) |= 1u << route[core][source];
}

void x32_irq_core_started(int core)
{
    for (int line = 0; line < 32; line++) if (!(INTERNAL_LINES >> line & 1)) recompute(core & 1, line);
}

void x32_irq_route(int source, int cpu_line) { x32_irq_route_core(0, source, cpu_line); }
void x32_irq_set(int source, bool lv)        { x32_irq_set_core(0, source, lv); x32_irq_set_core(1, source, lv); }
void x32_irq_pulse(int source)               { x32_irq_pulse_core(0, source); x32_irq_pulse_core(1, source); }

// ---- DMA ----
bool x32_dma_read(uint32_t a, void *dst, uint32_t n)
{
    uint8_t *p = x32_ram_ptr(a, n);
    if (!p) return false;
    memcpy(dst, p, n);
    return true;
}

bool x32_dma_write(uint32_t a, const void *src, uint32_t n)
{
    uint8_t *p = x32_ram_ptr(a, n);
    if (!p) return false;
    memcpy(p, src, n);
    x32_decode_invalidate();
    return true;
}
