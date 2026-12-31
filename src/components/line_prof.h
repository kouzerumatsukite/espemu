#ifndef LINE_PROF_H
#define LINE_PROF_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "prof_core.h"

// Per-address access counters. Every address gets three independent counters:
//   exec   instruction fetches that started at this address
//   read   data loads (l8ui/l16ui/l16si/l32i/l32r...) whose effective address is this address
//   write  data stores to this address
// and, for the instruction at an address, how many loads/stores it issued (loads, stores).
// Zero overhead while off (a single predicted branch in the CPU loop).
#define LINE_PROF_SLOTS (1u << 18)

typedef struct {
    uint32_t addr;
    uint8_t  used;
    uint64_t exec, read, write;
    uint64_t loads, stores;   // data reads / writes ISSUED BY the instruction at this address (for source-line views)
    uint64_t dhit, dmiss;     // flash data reads (PROGMEM, rodata) at this address that hit / missed the iCache
    uint64_t imiss;           // instruction fetches at this address that missed the iCache (a flash refill stall)
    uint64_t ldmiss;          // flash data-read misses ISSUED BY the instruction at this address
    uint64_t cycles;          // CPU cycles spent on the instruction at this address (only when the CPU core reports them with line_prof_cycles)
} line_prof_row_t;

typedef struct {
    bool     active;
    uint64_t dropped;   // accesses lost because the table was full
    uint32_t used;
    bool     have_cycles;   // line_prof_cycles() was called, so the dumps get a "cycles" column after ldmiss
} line_prof_state_t;

extern line_prof_state_t g_line_prof;

void line_prof_set_active(bool on);
void line_prof_reset(void);

void line_prof_exec_slow(uint32_t pc);
void line_prof_read_slow(uint32_t addr);
void line_prof_write_slow(uint32_t addr);
void line_prof_icache_slow(uint32_t addr, int data, int miss);
void line_prof_cycles_slow(uint32_t n);

static inline void line_prof_exec(uint32_t pc)   { if (__builtin_expect(g_line_prof.active, 0)) line_prof_exec_slow(pc); }
static inline void line_prof_read(uint32_t a)    { if (__builtin_expect(g_line_prof.active, 0)) line_prof_read_slow(a); }
static inline void line_prof_icache(uint32_t a, int data, int miss) { if (__builtin_expect(g_line_prof.active, 0)) line_prof_icache_slow(a, data, miss); }
// Charge n CPU cycles to the instruction that line_prof_exec() last saw on this core (stalls included). Cores that count
// cycles (ESP32) call it once per instruction; ESP8266 never does, so its dumps keep their columns.
static inline void line_prof_cycles(uint32_t n) { if (__builtin_expect(g_line_prof.active, 0)) line_prof_cycles_slow(n); }
static inline void line_prof_write(uint32_t a)   { if (__builtin_expect(g_line_prof.active, 0)) line_prof_write_slow(a); }

// Per core views (ESP32 has two cores; the ones without the suffix add all cores together, which on an ESP8266 is just
// its one core). core -1 means all cores.
void line_prof_get_core(int core, uint32_t addr, uint64_t *exec, uint64_t *read, uint64_t *write);
int  line_prof_snapshot_core(int core, line_prof_row_t *out, int max_out);
int  line_prof_dump_core(const char *path, int core);
int  line_prof_dump_symbols_core(const char *path, int core);

// Counters for one address (all zero when never touched).
void line_prof_get(uint32_t addr, uint64_t *exec, uint64_t *read, uint64_t *write);
// Rows sorted by address. Returns the number written (<= max_out).
int  line_prof_snapshot(line_prof_row_t *out, int max_out);
// Dump as text, one touched address per line: "addr exec read write loads stores dhit dmiss imiss ldmiss [symbol]" (hex addr, decimal counts), with symbol if known.
int  line_prof_dump(const char *path);

// Totals per symbol (needs a loaded .map/.elf, see `symmap`): every counted address is attributed to the nearest preceding
// symbol in its memory region. Text file sorted by exec desc: "exec read write loads stores dhit dmiss imiss ldmiss addrs symbol". Addresses with no symbol are
// summed into "(no symbol)". Returns the number of symbol rows, or -1 if the file cannot be written.
int  line_prof_dump_symbols(const char *path);

#endif
