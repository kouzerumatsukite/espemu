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
static int8_t route[X32_NSOURCES];
static uint8_t level[X32_NSOURCES];

void x32_irq_reset(void)
{
    memset(level, 0, sizeof level);
    for (int i = 0; i < X32_NSOURCES; i++) route[i] = -1;
}

static void recompute(int line)
{
    // The interrupt matrix feeds the PRO CPU: X holds whichever core is running right now, which may be the APP CPU.
    uint32_t *ip = x32_core_intpend(X32_PRO);
    for (int s = 0; s < X32_NSOURCES; s++) if (route[s] == line && level[s]) { *ip |= 1u << line; return; }
    *ip &= ~(1u << line);
}

void x32_irq_route(int source, int cpu_line)
{
    if (source < 0 || source >= X32_NSOURCES) return;
    int old = route[source];
    route[source] = (int8_t)cpu_line;
    if (old >= 0) recompute(old);
    if (cpu_line >= 0) recompute(cpu_line);
}

void x32_irq_set(int source, bool lv)
{
    if (source < 0 || source >= X32_NSOURCES) return;
    level[source] = lv;
    if (route[source] >= 0) recompute(route[source]);
}

void x32_irq_pulse(int source)
{
    if (source < 0 || source >= X32_NSOURCES || route[source] < 0) return;
    *x32_core_intpend(X32_PRO) |= 1u << route[source];
}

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
