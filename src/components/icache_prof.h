#ifndef ICACHE_PROF_H
#define ICACHE_PROF_H

#include <stdbool.h>
#include <stdint.h>
#include "prof_core.h"

#define IC_PROF_STACK_MAX 64
#define IC_PROF_SLOTS     1024
#define IC_PROF_HIST      24
#define IC_PROF_TREE_MAX  2048

typedef struct {
    uint32_t addr;
    uint64_t self_hits;
    uint64_t self_misses;
    uint64_t incl_hits;
    uint64_t incl_misses;
    uint32_t hist_hits[IC_PROF_HIST];
    uint32_t hist_misses[IC_PROF_HIST];
    char     name[48];
} ic_prof_entry_t;

typedef struct {
    uint16_t id;
    uint16_t parent;
    uint32_t addr;
    uint64_t calls;
    uint64_t cpu_self;
    uint64_t cpu_incl;
    uint64_t ic_self_hits;
    uint64_t ic_self_misses;
    uint64_t ic_incl_hits;
    uint64_t ic_incl_misses;
    char     name[48];
} ic_prof_tree_node_t;

typedef struct {
    uint64_t total_hits;
    uint64_t total_misses;
    uint64_t total_data_misses;
    int      stack_depth;
    int      hist_head;
    uint32_t global_hist_hits[IC_PROF_HIST];
    uint32_t global_hist_misses[IC_PROF_HIST];
} ic_prof_summary_t;

// Fast-path flags checked inline with __builtin_expect(..., 0)
extern bool g_ic_prof_active;
extern bool g_ic_prof_stack_active;

void ic_prof_set_active(bool on);
void ic_prof_set_cpu_active(bool on);
bool ic_prof_is_active(void);
void ic_prof_reset(void);
void ic_prof_reset_cpu(void);
void ic_prof_reset_icache(void);

// Hot-path recording hooks (only called when active)
void ic_prof_call_slow(uint32_t target, uint32_t ret_addr);
void ic_prof_ret_slow(uint32_t ret_pc);
void ic_prof_hit_slow(int data);
void ic_prof_miss_slow(int data);
void ic_prof_cpu_hit_slow(uint32_t pc);
void ic_prof_after_rom_slow(uint32_t rom_pc, uint32_t prev_ra, uint32_t new_pc, uint32_t new_ra);

int  ic_prof_get_sp(void);
void ic_prof_trim_sp(int sp);
void ic_prof_unwind_stack(void);

static inline void ic_prof_call(uint32_t target, uint32_t ret_addr)
{
    if (__builtin_expect(g_ic_prof_stack_active, 0)) ic_prof_call_slow(target, ret_addr);
}
static inline void ic_prof_ret(uint32_t ret_pc)
{
    if (__builtin_expect(g_ic_prof_stack_active, 0)) ic_prof_ret_slow(ret_pc);
}
// Windowed calls (ESP32 CALL4/8/12, CALLX4/8/12 and RETW/RETW.N). target is the callee address, ret_addr the address of
// the instruction after the call (pc + 3) and ret_pc the address returned to, both without the window bits that
// the hardware keeps in the top two bits of a0. Window overflow/underflow handlers and interrupt entry are not calls.
static inline void ic_prof_callw(uint32_t target, uint32_t ret_addr)
{
    if (__builtin_expect(g_ic_prof_stack_active, 0)) ic_prof_call_slow(target, ret_addr);
}
static inline void ic_prof_retw(uint32_t ret_pc)
{
    if (__builtin_expect(g_ic_prof_stack_active, 0)) ic_prof_ret_slow(ret_pc);
}
static inline void ic_prof_hit(int data)
{
    if (__builtin_expect(g_ic_prof_active, 0)) ic_prof_hit_slow(data);
}
static inline void ic_prof_miss(int data)
{
    if (__builtin_expect(g_ic_prof_active, 0)) ic_prof_miss_slow(data);
}
static inline void ic_prof_cpu_hit(uint32_t pc)
{
    if (__builtin_expect(g_ic_prof_stack_active, 0)) ic_prof_cpu_hit_slow(pc);
}
static inline void ic_prof_after_rom(uint32_t rom_pc, uint32_t prev_ra, uint32_t new_pc, uint32_t new_ra)
{
    if (__builtin_expect(g_ic_prof_stack_active, 0)) ic_prof_after_rom_slow(rom_pc, prev_ra, new_pc, new_ra);
}

// Core 0 (the only core of an ESP8266).
int ic_prof_top(ic_prof_entry_t *out, int max_out, ic_prof_summary_t *sum_out);
int ic_prof_tree_snapshot(ic_prof_tree_node_t *out, int max_out);
// A given core of a dual-core chip. State is kept per core; hits/misses go to the core set with prof_set_core().
int ic_prof_top_core(int core, ic_prof_entry_t *out, int max_out, ic_prof_summary_t *sum_out);
int ic_prof_tree_snapshot_core(int core, ic_prof_tree_node_t *out, int max_out);

#endif // ICACHE_PROF_H
