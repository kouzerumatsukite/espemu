#include "prof_core.h"

int g_prof_core = 0;
int g_prof_cores = 1;
int g_prof_family = PROF_FAMILY_ESP8266;

void prof_set_family(int family)
{
    g_prof_family = family == PROF_FAMILY_ESP32 ? PROF_FAMILY_ESP32 : PROF_FAMILY_ESP8266;
    g_prof_cores = g_prof_family == PROF_FAMILY_ESP32 ? 2 : 1;
    g_prof_core = 0;
}

void prof_set_core(int core)
{
    if (core >= 0 && core < g_prof_cores) g_prof_core = core;
}

int prof_region(uint32_t a)
{
    if (g_prof_family == PROF_FAMILY_ESP32) {
        if (a < 0x3F400000u) return 0;
        if (a < 0x3F800000u) return 1;      // DROM (flash data)
        if (a < 0x3FF80000u) return 2;      // external SRAM / peripherals window
        if (a < 0x3FFB0000u) return 3;      // RTC DATA
        if (a < 0x40000000u) return 4;      // DRAM
        if (a < 0x40070000u) return 5;      // ROM
        if (a < 0x400A0000u) return 6;      // IRAM
        if (a < 0x400C2000u) return 7;      // IRAM (cache-mapped)
        if (a < 0x400D0000u) return 8;      // RTC FAST
        if (a < 0x40400000u) return 9;      // IROM (flash code)
        return 10;
    }
    if (a < 0x40000000u) return 0;
    if (a < 0x40100000u) return 1;
    if (a < 0x40200000u) return 2;
    return 3;
}

int prof_symbol_addr_ok(uint32_t a)
{
    if (g_prof_family == PROF_FAMILY_ESP32)
        return (a >= 0x3F400000u && a < 0x3F800000u) || (a >= 0x3FF80000u && a < 0x40400000u) ||
               (a >= 0x50000000u && a < 0x50002000u);
    return a >= 0x3FFE0000u;
}
