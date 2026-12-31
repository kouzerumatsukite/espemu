#ifndef PROF_CORE_H
#define PROF_CORE_H

// Chip family and core index shared by all profilers and the symbol table.
//
// ESP8266 is a single core LX106 with call0/ret only; it never changes anything here, so every profiler stays on
// core 0 and its output is unchanged. The ESP32 (LX6) has two cores (PRO = 0, APP = 1) and windowed calls
// (CALL4/8/12, CALLX4/8/12, ENTRY, RETW). Whoever runs a core calls prof_set_core() before running it, so
// the hooks in icache_prof.h, line_prof.h and the CPU hotspot profiler land on the right per-core state.

#include <stdint.h>

#define PROF_CORES 2

typedef enum { PROF_FAMILY_ESP8266 = 0, PROF_FAMILY_ESP32 = 1 } prof_family_t;

extern int g_prof_core;        // core that is running now, 0..PROF_CORES-1
extern int g_prof_cores;       // cores of the selected chip (1 for ESP8266, 2 for ESP32)
extern int g_prof_family;      // prof_family_t of the selected chip

// Select the chip family: sets g_prof_cores and resets g_prof_core to 0.
void prof_set_family(int family);
// Switch the profilers to a core (out of range values are ignored).
void prof_set_core(int core);
// Name of an address region for the selected family ("IRAM", "IROM", ...), used to keep symbol lookups inside a region.
int  prof_region(uint32_t addr);
// True if an ELF/map symbol address belongs in the symbol table of the selected family.
int  prof_symbol_addr_ok(uint32_t addr);

#endif
