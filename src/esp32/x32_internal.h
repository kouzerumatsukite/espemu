// Internal glue between the ESP32 emulator files (not a public interface).
#pragma once
#include "esp32.h"

extern uint64_t x32_now;                 // issue cycle of the instruction being executed
void x32_abort_insn(void) __attribute__((noreturn));   // leave the current instruction after a fault
void x32_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void x32_decode_invalidate(void);        // code memory changed
uint32_t x32_drain(void);                // cycles until the peripheral store buffer is empty
void x32_prof_cache(int data, int miss);
extern int x32_quiet;
extern uint64_t x32_ccomp_at[3];     // CCOMPARE match times of the running core (cpu32.c), swapped by smp32.c
