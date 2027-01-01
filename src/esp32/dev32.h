// ESP32 device registry and interrupt matrix: the one extension point for peripheral code.
// A device lives in its own file (src/esp32/<name>32.c or src/components/esp32_<name>.c), fills an x32_dev_t,
// and registers it from x32_dev_init_all() in dev32.c (one line per device: the only shared edit).
// Time: devices read XE.tick (480 ticks per us; XE.tpc ticks per CPU cycle) and use apb_ticks()/XE.apb_mhz to convert.
#pragma once
#include "esp32.h"

typedef struct x32_dev {
    const char *name;
    uint32_t base, size;                                   // register window (peripheral address as seen by the PRO CPU, AHB alias folded to 0x3FF4xxxx)
    void     (*reset)(bool power_on);
    // Return the register value / take the write. *extra = CPU cycles the access costs on top of the standard
    // APB/DPORT cost in the cost table (default 0). Accesses are word sized; sub-word stores arrive as read-modify-write.
    uint32_t (*read)(uint32_t addr, uint32_t pc, uint32_t *extra);
    void     (*write)(uint32_t addr, uint32_t v, uint32_t pc, uint32_t *extra);
    uint64_t (*next_event)(void);                          // tick at which the device wants event() called, UINT64_MAX = none
    void     (*event)(uint64_t tick);                      // may call x32_irq_*, read/write guest memory via x32_dma_*
} x32_dev_t;

void x32_dev_register(const x32_dev_t *d);                 // before x32_dev_reset_all()
void x32_dev_init_all(void);                               // dev32.c: the list of registered devices
void x32_dev_reset_all(bool power_on);
int  x32_dev_read(uint32_t a, uint32_t pc, uint32_t *v);   // 1 if a device claimed the access
int  x32_dev_write(uint32_t a, uint32_t v, uint32_t pc);
extern uint32_t x32_dev_extra;                             // extra cycles of the last device access (mem32.c adds it)
extern uint64_t x32_dev_due;                               // earliest next_event of any device (cached)
void x32_dev_poll(void);                                   // run events that are due at XE.tick; called by x32_run
void x32_irq_reset(void);
void x32_dev_changed(void);                                // a device's next_event() moved earlier: recompute x32_dev_due

// ---- Interrupt matrix ----
// Sources use the ETS_*_INTR_SOURCE numbers (ESP-IDF soc/soc.h, 0..68). The DPORT *_INTR_MAP registers
// (the periph/DPORT thread) call x32_irq_route(); a device calls x32_irq_set() for a level source (stays asserted
// until it sets 0) or x32_irq_pulse() for an edge source. The result lands in the INTERRUPT bits of each core whose map routes the source.
#define X32_NSOURCES 69
void x32_irq_route(int source, int cpu_line);              // PRO CPU map: cpu_line 0..31; -1 or a line of the core's own (6, 7, 11, 15, 16, 29) = disconnected
void x32_irq_set(int source, bool level);                  // both cores (each through its own map)
void x32_irq_pulse(int source);                            // both cores
void x32_irq_route_core(int core, int source, int cpu_line);   // core 0 = PRO map, 1 = APP map
void x32_irq_set_core(int core, int source, bool level);
void x32_irq_pulse_core(int core, int source);
void x32_irq_core_started(int core);                       // a core left reset with cleared INTERRUPT bits: take over the levels that are high

// ---- DMA / bus-master access to guest RAM (no CPU cost, no exceptions) ----
// Returns false for addresses that are not RAM; flash and peripheral windows are not DMA targets.
bool x32_dma_read(uint32_t a, void *dst, uint32_t n);
bool x32_dma_write(uint32_t a, const void *src, uint32_t n);

static inline uint64_t x32_apb_ticks(uint64_t apb_cycles) { return apb_cycles * 480000u / (XE.apb_khz ? XE.apb_khz : 80000); }
