// Two Xtensa LX6 cores (PRO CPU = core 0, APP CPU = core 1) on top of the single-core interpreter in cpu32.c.
//
// X / XE hold the core that is running. Switching copies the per-core part of that state into the parked
// slot and the other core's state back in, so cpu32.c, mem32.c and the profiler stay one-core code. Cores are
// interleaved in slices (XE.smp_quantum cycles): the core that is behind in time runs until it has caught up
// with the other plus one quantum. With the APP CPU in reset nothing is copied at all, so single-core runs
// cost nothing. Per-core in this emulator: AR/FR/BR and every special register (X), time (cycles, ticks,
// instruction count), the register scoreboard, CCOMPARE match times and the cycle category counters.
// Shared: memory, peripherals, flash cache, the peripheral bus and the clock.
#include "esp32.h"
#include "x32_internal.h"
#include "dev32.h"
#include "../components/esp32_periph.h"
#include <string.h>

typedef struct {
    x32_cpu_t cpu;
    uint64_t cycles, insns, tick;
    uint64_t rdy[64], frdy[16], brdy, accrdy;
    uint64_t cat[X32_C_N];
    uint64_t ccomp_at[3];
} core_t;

static core_t park;            // the core that is NOT in X / XE
static int app_on;             // APP CPU released from reset
static uint64_t gtick;         // highest tick any core has reached: XE.tick never goes back

__attribute__((weak)) void x32_prof_set_core(int core) { (void)core; }

static void save(core_t *c)
{
    c->cpu = X;
    c->cycles = XE.cycles; c->insns = XE.insns; c->tick = XE.tick;
    memcpy(c->rdy, XE.rdy, sizeof c->rdy); memcpy(c->frdy, XE.frdy, sizeof c->frdy);
    c->brdy = XE.brdy; c->accrdy = XE.accrdy;
    memcpy(c->cat, XE.cat, sizeof c->cat);
    memcpy(c->ccomp_at, x32_ccomp_at, sizeof c->ccomp_at);
}

static void load(const core_t *c)
{
    X = c->cpu;
    XE.cycles = c->cycles; XE.insns = c->insns;
    if (XE.tick > gtick) gtick = XE.tick;
    XE.tick = c->tick > gtick ? c->tick : gtick;
    memcpy(XE.rdy, c->rdy, sizeof c->rdy); memcpy(XE.frdy, c->frdy, sizeof c->frdy);
    XE.brdy = c->brdy; XE.accrdy = c->accrdy;
    memcpy(XE.cat, c->cat, sizeof c->cat);
    memcpy(x32_ccomp_at, c->ccomp_at, sizeof c->ccomp_at);
}

static void swap_cores(void)
{
    core_t cur;
    save(&cur);
    load(&park);
    park = cur;
    XE.core ^= 1;
    x32_prof_set_core(XE.core);
}

void x32_smp_reset(void)
{
    memset(&park, 0, sizeof park);
    app_on = 0;
    gtick = 0;
    XE.core = X32_PRO;
    XE.smp = 0;
    if (!XE.smp_quantum) XE.smp_quantum = 32;
    x32_prof_set_core(X32_PRO);
}

int x32_core_cur(void) { return XE.core; }
int x32_app_running(void) { return app_on; }

uint32_t *x32_core_intpend(int core) { return core == XE.core ? &X.intpend : &park.cpu.intpend; }
uint32_t x32_core_ccount(int core)
{
    if (core == XE.core) return x32_ccount();
    return (uint32_t)park.cycles + park.cpu.ccount_adj;
}
uint64_t x32_core_cycles(int core) { return core == XE.core ? XE.cycles : park.cycles; }
uint64_t x32_core_insns(int core) { return core == XE.core ? XE.insns : park.insns; }

// Reset state of a core that starts at `entry` (the ROM has done its job): window 0, PS as after reset, no timers pending.
static void fresh_core(core_t *c, uint32_t entry, uint64_t now_cycles, uint64_t now_tick)
{
    memset(c, 0, sizeof *c);
    c->cpu.ps = 0x1F;
    c->cpu.vecbase = X32_ROM0_BASE;
    c->cpu.ws = 1;
    c->cpu.pc = entry;
    c->cpu.cpenable = 0;
    c->cycles = now_cycles;
    c->tick = now_tick;
    for (int i = 0; i < 3; i++) c->ccomp_at[i] = UINT64_MAX;
}

void x32_app_start(uint32_t entry)
{
    if (app_on) return;
    // The APP CPU's clock starts at the time of the PRO CPU that released it. CCOUNT restarts at 0 there, as after a reset.
    fresh_core(&park, entry, XE.core == X32_PRO ? XE.cycles : park.cycles, XE.tick);
    if (XE.core == X32_APP) { /* started from the APP core itself: not meaningful */ return; }
    park.cpu.ccount_adj = (uint32_t)-(uint32_t)park.cycles;
    app_on = 1;
    XE.smp = 1;
    x32_irq_core_started(X32_APP);           // sources that were asserted before the start are still asserted
}

void x32_app_stop(void)
{
    if (!app_on) return;
    if (XE.core == X32_APP) swap_cores();
    app_on = 0;
    XE.smp = 0;
}

void x32_run_smp(uint64_t max_cycles)
{
    if (!app_on) { x32_run(max_cycles); return; }
    while (!XE.stop) {
        // The core that is behind runs; the other one is the bound for this slice.
        if (park.cycles < XE.cycles) swap_cores();
        if (XE.cycles >= max_cycles && park.cycles >= max_cycles) break;
        uint64_t limit = park.cycles + XE.smp_quantum;
        if (limit <= XE.cycles) limit = XE.cycles + 1;
        if (limit > max_cycles) limit = max_cycles;
        x32_run(limit);
        if (!app_on) { x32_run(max_cycles); return; }
        if (XE.cycles >= max_cycles && park.cycles >= max_cycles) break;
    }
}

// One instruction of the whole chip, scheduled like x32_run_smp (same slices), for callers that look at X after every
// instruction (--prof-from waits for a PC on either core).
void x32_step_smp(void)
{
    static uint64_t limit;
    if (!app_on) { x32_step(); return; }
    if (XE.cycles >= limit) {
        if (park.cycles < XE.cycles) swap_cores();
        limit = park.cycles + XE.smp_quantum;
        if (limit <= XE.cycles) limit = XE.cycles + 1;
    }
    x32_step();
}

const uint64_t *x32_core_cat(int core) { return core == XE.core ? XE.cat : park.cat; }

// DPORT_APPCPU_CTRL_A..D (TRM): A bit0 RESETTING, B bit0 CLKGATE_EN, C bit0 RUNSTALL, D boot address. The register file lives in
// components/esp32_dport.c; esp32_appcpu_running() says whether the clock is on, the core is not stalled and not in reset.
// ESP-IDF sets the boot address, enables the clock, clears the stall and pulses RESETTING: the core starts when "running" turns on.
void x32_appcpu_ctrl_written(void)
{
    static int was_running;
    int run = esp32_appcpu_running();
    if (run && !was_running && esp32_appcpu_boot_addr()) x32_app_start(esp32_appcpu_boot_addr());
    else if (!run && was_running) x32_app_stop();
    was_running = run;
}
