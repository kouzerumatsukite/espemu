// Optional call-stack flash cache (icache) hit/miss profiler.
// Propagates hit/miss sums from peak call stack down to the root stack frame.
// Zero hot-path overhead when disabled (guarded by g_ic_prof_active).

#include "components/icache_prof.h"
#include "emu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IC_PROF_HIST_STEP 16384u
#define IC_PROF_TREE_HASH 4096u

typedef struct {
    uint32_t addr;
    uint32_t ret_addr;
    uint16_t node_idx;
} ic_frame_t;

typedef struct {
    uint32_t addr;
    uint64_t self_hits;
    uint64_t self_misses;
    uint64_t incl_hits;
    uint64_t incl_misses;
    uint32_t hist_hits[IC_PROF_HIST];
    uint32_t hist_misses[IC_PROF_HIST];
    uint8_t  used;
} ic_slot_t;

typedef struct {
    uint16_t parent;
    uint32_t addr;
    uint64_t calls;
    uint64_t cpu_self;
    uint64_t ic_self_hits;
    uint64_t ic_self_misses;
} ic_tree_slot_t;

bool g_ic_prof_active = false;
bool g_ic_prof_stack_active = false;
static bool g_ic_cpu_active = false;

static ic_frame_t g_stack[IC_PROF_STACK_MAX];
static int        g_sp = 0;

static ic_tree_slot_t g_tree[IC_PROF_TREE_MAX];
static int            g_tree_cnt = 1; // node 0 is <root>
static uint16_t       g_cur_node = 0;
static uint16_t       g_tree_hash[IC_PROF_TREE_HASH]; // 0 = empty slot

static ic_slot_t  g_slots[IC_PROF_SLOTS];
static uint64_t   g_total_hits = 0;
static uint64_t   g_total_misses = 0;
static uint64_t   g_total_data_misses = 0;
static uint64_t   g_hist_events = 0;
static int        g_hist_head = 0;
static uint32_t   g_global_hist_hits[IC_PROF_HIST];
static uint32_t   g_global_hist_misses[IC_PROF_HIST];

static void refresh_stack_active(void)
{
    g_ic_prof_stack_active = g_ic_prof_active || g_ic_cpu_active;
}

static uint16_t tree_get_child(uint16_t parent, uint32_t addr)
{
    uint32_t key = (addr - 0x40000000u < 0x10000u) ? addr : (addr & ~3u);
    uint32_t h = ((key * 2654435761u) ^ ((uint32_t)parent * 40503u)) & (IC_PROF_TREE_HASH - 1u);
    for (uint32_t k = 0; k < IC_PROF_TREE_HASH; k++) {
        uint32_t idx = (h + k) & (IC_PROF_TREE_HASH - 1u);
        uint16_t nid = g_tree_hash[idx];
        if (nid != 0) {
            if (g_tree[nid].parent == parent && g_tree[nid].addr == key) return nid;
            continue;
        }
        if (g_tree_cnt >= IC_PROF_TREE_MAX) return parent;
        uint16_t created = (uint16_t)g_tree_cnt++;
        g_tree[created].parent = parent;
        g_tree[created].addr = key;
        g_tree[created].calls = 0;
        g_tree[created].cpu_self = 0;
        g_tree[created].ic_self_hits = 0;
        g_tree[created].ic_self_misses = 0;
        g_tree_hash[idx] = created;
        return created;
    }
    return parent;
}

static void tree_clear(void)
{
    memset(g_tree, 0, sizeof g_tree[0]);
    g_tree_cnt = 1;
    g_cur_node = 0;
    memset(g_tree_hash, 0, sizeof g_tree_hash);
}

static void ic_flat_clear(void)
{
    memset(g_slots, 0, sizeof g_slots);
    g_total_hits = 0;
    g_total_misses = 0;
    g_total_data_misses = 0;
    g_hist_events = 0;
    g_hist_head = 0;
    memset(g_global_hist_hits, 0, sizeof g_global_hist_hits);
    memset(g_global_hist_misses, 0, sizeof g_global_hist_misses);
}

static void seed_root_if_empty(uint32_t pc)
{
    if (g_sp != 0 || pc < 0x40000000u || (pc >= 0x4000FC00u && pc < 0x40010000u)) return;
    uint32_t base = 0;
    const char *sn = emu_sym_lookup(pc, &base);
    if (sn && sn[0] && base >= 0x40000000u) {
        uint16_t nid = tree_get_child(0, base);
        g_stack[0].addr = base;
        g_stack[0].ret_addr = 0;
        g_stack[0].node_idx = nid;
        g_sp = 1;
        g_cur_node = nid;
    }
}

static ic_slot_t *slot_get(uint32_t addr)
{
    uint32_t key = addr & ~3u;
    uint32_t h = (key * 2654435761u) & (IC_PROF_SLOTS - 1u);
    for (uint32_t k = 0; k < 16; k++) {
        uint32_t idx = (h + k) & (IC_PROF_SLOTS - 1u);
        if (g_slots[idx].used && g_slots[idx].addr == key) return &g_slots[idx];
        if (!g_slots[idx].used) {
            g_slots[idx].used = 1;
            g_slots[idx].addr = key;
            return &g_slots[idx];
        }
    }
    return NULL;
}

static void hist_tick(void)
{
    if (++g_hist_events >= IC_PROF_HIST_STEP) {
        g_hist_events = 0;
        g_hist_head = (g_hist_head + 1) % IC_PROF_HIST;
        g_global_hist_hits[g_hist_head] = 0;
        g_global_hist_misses[g_hist_head] = 0;
        for (int i = 0; i < IC_PROF_SLOTS; i++) {
            if (g_slots[i].used) {
                g_slots[i].hist_hits[g_hist_head] = 0;
                g_slots[i].hist_misses[g_hist_head] = 0;
            }
        }
    }
}

void ic_prof_set_active(bool on)
{
    g_ic_prof_active = on;
    refresh_stack_active();
}

void ic_prof_set_cpu_active(bool on)
{
    g_ic_cpu_active = on;
    refresh_stack_active();
}

bool ic_prof_is_active(void)
{
    return g_ic_prof_active;
}

int ic_prof_get_sp(void)
{
    return g_sp;
}

void ic_prof_trim_sp(int sp)
{
    if (sp >= 0 && g_sp > sp) {
        g_sp = sp;
        g_cur_node = (g_sp > 0) ? g_stack[g_sp - 1].node_idx : 0;
    }
}

void ic_prof_unwind_stack(void)
{
    g_sp = 0;
    g_cur_node = 0;
}

void ic_prof_reset(void)
{
    memset(g_stack, 0, sizeof g_stack);
    g_sp = 0;
    tree_clear();
    ic_flat_clear();
}

void ic_prof_reset_cpu(void)
{
    for (int i = 0; i < g_tree_cnt; i++) g_tree[i].cpu_self = 0;
    if (!g_ic_prof_active && g_total_hits == 0 && g_total_misses == 0) {
        memset(g_stack, 0, sizeof g_stack);
        g_sp = 0;
        tree_clear();
    }
}

void ic_prof_reset_icache(void)
{
    ic_flat_clear();
    for (int i = 0; i < g_tree_cnt; i++) {
        g_tree[i].ic_self_hits = 0;
        g_tree[i].ic_self_misses = 0;
    }
}

void ic_prof_call_slow(uint32_t target, uint32_t ret_addr)
{
    if (target >= 0x4000FC00u && target < 0x40010000u) return;
    if (g_sp == 0 && ret_addr >= 0x40000003u) seed_root_if_empty(ret_addr - 3u);
    if (g_sp < IC_PROF_STACK_MAX) {
        uint16_t nid = tree_get_child(g_cur_node, target);
        if (nid != 0) g_tree[nid].calls++;
        g_stack[g_sp].addr = target;
        g_stack[g_sp].ret_addr = ret_addr;
        g_stack[g_sp].node_idx = nid;
        g_sp++;
        g_cur_node = nid;
    } else {
        // Keep stack and tree depth bounded while preserving root frame
        uint16_t par = g_stack[IC_PROF_STACK_MAX - 2].node_idx;
        uint16_t nid = tree_get_child(par, target);
        if (nid != 0) g_tree[nid].calls++;
        g_stack[IC_PROF_STACK_MAX - 1].addr = target;
        g_stack[IC_PROF_STACK_MAX - 1].ret_addr = ret_addr;
        g_stack[IC_PROF_STACK_MAX - 1].node_idx = nid;
        g_cur_node = nid;
    }
}

void ic_prof_ret_slow(uint32_t ret_pc)
{
    if (g_sp <= 0) {
        g_cur_node = 0;
        return;
    }
    // Match return address if possible (resilient to longjmp/exceptions)
    for (int i = g_sp - 1; i >= 0; i--) {
        if (g_stack[i].ret_addr != 0 && g_stack[i].ret_addr == ret_pc) {
            g_sp = i;
            g_cur_node = (g_sp > 0) ? g_stack[g_sp - 1].node_idx : 0;
            return;
        }
    }
    g_sp--;
    g_cur_node = (g_sp > 0) ? g_stack[g_sp - 1].node_idx : 0;
}

void ic_prof_after_rom_slow(uint32_t rom_pc, uint32_t prev_ra, uint32_t new_pc, uint32_t new_ra)
{
    if (new_ra == 0x4000FC0Cu && new_pc >= 0x40000000u) {
        ic_prof_unwind_stack();
        ic_prof_call_slow(new_pc, 0x4000FC0Cu);
    } else if (rom_pc == 0x4000FE00u && new_pc != 0x4000FE00u && new_ra == 0x4000FE00u) {
        ic_prof_unwind_stack();
        ic_prof_call_slow(new_pc, 0x4000FE00u);
    } else if (rom_pc < 0x4000FC00u && new_pc == prev_ra) {
        ic_prof_ret_slow(new_pc);
    }
}

void ic_prof_cpu_hit_slow(uint32_t pc)
{
    if (g_sp == 0) seed_root_if_empty(pc);
    g_tree[g_cur_node].cpu_self++;
}

static void record_event(int is_miss, int is_data)
{
    if (is_miss) {
        g_total_misses++;
        if (is_data) g_total_data_misses++;
        g_global_hist_misses[g_hist_head]++;
        g_tree[g_cur_node].ic_self_misses++;
    } else {
        g_total_hits++;
        g_global_hist_hits[g_hist_head]++;
        g_tree[g_cur_node].ic_self_hits++;
    }

    if (g_sp > 0) {
        // Propagate from peak call stack down to the root frame (dedupe recursive entries)
        uint32_t seen[IC_PROF_STACK_MAX];
        int nseen = 0;
        for (int i = g_sp - 1; i >= 0; i--) {
            uint32_t addr = g_stack[i].addr & ~3u;
            bool dup = false;
            for (int j = 0; j < nseen; j++) {
                if (seen[j] == addr) { dup = true; break; }
            }
            if (dup) continue;
            seen[nseen++] = addr;

            ic_slot_t *sl = slot_get(addr);
            if (!sl) continue;
            if (is_miss) {
                if (i == g_sp - 1) sl->self_misses++;
                sl->incl_misses++;
                sl->hist_misses[g_hist_head]++;
            } else {
                if (i == g_sp - 1) sl->self_hits++;
                sl->incl_hits++;
                sl->hist_hits[g_hist_head]++;
            }
        }
    }
    hist_tick();
}

void ic_prof_hit_slow(int data)
{
    record_event(0, data);
}

void ic_prof_miss_slow(int data)
{
    record_event(1, data);
}

static int cmp_slot(const void *a, const void *b)
{
    const ic_slot_t *sa = *(const ic_slot_t *const *)a;
    const ic_slot_t *sb = *(const ic_slot_t *const *)b;
    if (sb->incl_misses != sa->incl_misses)
        return (sb->incl_misses > sa->incl_misses) ? 1 : -1;
    uint64_t ta = sa->incl_hits + sa->incl_misses;
    uint64_t tb = sb->incl_hits + sb->incl_misses;
    if (tb != ta) return (tb > ta) ? 1 : -1;
    return 0;
}

int ic_prof_top(ic_prof_entry_t *out, int max_out, ic_prof_summary_t *sum_out)
{
    if (sum_out) {
        sum_out->total_hits = g_total_hits;
        sum_out->total_misses = g_total_misses;
        sum_out->total_data_misses = g_total_data_misses;
        sum_out->stack_depth = g_sp;
        sum_out->hist_head = g_hist_head;
        for (int b = 0; b < IC_PROF_HIST; b++) {
            int idx = (g_hist_head + 1 + b) % IC_PROF_HIST;
            sum_out->global_hist_hits[b] = g_global_hist_hits[idx];
            sum_out->global_hist_misses[b] = g_global_hist_misses[idx];
        }
    }
    if (!out || max_out <= 0) return 0;

    const ic_slot_t *ptrs[IC_PROF_SLOTS];
    int n = 0;
    for (int i = 0; i < IC_PROF_SLOTS; i++) {
        if (g_slots[i].used && (g_slots[i].incl_hits || g_slots[i].incl_misses))
            ptrs[n++] = &g_slots[i];
    }
    if (n > 1) qsort(ptrs, (size_t)n, sizeof(ptrs[0]), cmp_slot);
    if (n > max_out) n = max_out;

    for (int i = 0; i < n; i++) {
        const ic_slot_t *s = ptrs[i];
        out[i].addr = s->addr;
        out[i].self_hits = s->self_hits;
        out[i].self_misses = s->self_misses;
        out[i].incl_hits = s->incl_hits;
        out[i].incl_misses = s->incl_misses;
        for (int b = 0; b < IC_PROF_HIST; b++) {
            int idx = (g_hist_head + 1 + b) % IC_PROF_HIST;
            out[i].hist_hits[b] = s->hist_hits[idx];
            out[i].hist_misses[b] = s->hist_misses[idx];
        }
        uint32_t base = 0;
        const char *sym = emu_sym_lookup(s->addr, &base);
        if (sym && sym[0]) {
            if (s->addr > base) snprintf(out[i].name, sizeof out[i].name, "%s+0x%x", sym, s->addr - base);
            else snprintf(out[i].name, sizeof out[i].name, "%s", sym);
        } else {
            snprintf(out[i].name, sizeof out[i].name, "0x%08x", s->addr);
        }
    }
    return n;
}

int ic_prof_tree_snapshot(ic_prof_tree_node_t *out, int max_out)
{
    if (!out || max_out <= 0) return 0;

    static uint64_t cpu_inc[IC_PROF_TREE_MAX];
    static uint64_t ih_inc[IC_PROF_TREE_MAX];
    static uint64_t im_inc[IC_PROF_TREE_MAX];
    static int16_t  remap[IC_PROF_TREE_MAX];

    int cnt = g_tree_cnt;
    if (cnt < 1) cnt = 1;
    if (cnt > IC_PROF_TREE_MAX) cnt = IC_PROF_TREE_MAX;

    for (int i = 0; i < cnt; i++) {
        cpu_inc[i] = g_tree[i].cpu_self;
        ih_inc[i] = g_tree[i].ic_self_hits;
        im_inc[i] = g_tree[i].ic_self_misses;
        remap[i] = -1;
    }
    // Bottom-up accumulation is valid because parent < i is guaranteed by allocation order
    for (int i = cnt - 1; i >= 1; i--) {
        uint16_t p = g_tree[i].parent;
        if (p < (uint16_t)i) {
            cpu_inc[p] += cpu_inc[i];
            ih_inc[p] += ih_inc[i];
            im_inc[p] += im_inc[i];
        }
    }

    int w = 0;
    out[w].id = 0;
    out[w].parent = 0;
    out[w].addr = 0;
    out[w].calls = 0;
    out[w].cpu_self = g_tree[0].cpu_self;
    out[w].cpu_incl = cpu_inc[0];
    out[w].ic_self_hits = g_tree[0].ic_self_hits;
    out[w].ic_self_misses = g_tree[0].ic_self_misses;
    out[w].ic_incl_hits = ih_inc[0];
    out[w].ic_incl_misses = im_inc[0];
    snprintf(out[w].name, sizeof out[w].name, "<root>");
    remap[0] = 0;
    w++;

    for (int i = 1; i < cnt && w < max_out; i++) {
        if (g_tree[i].calls == 0 && cpu_inc[i] == 0 && ih_inc[i] == 0 && im_inc[i] == 0) continue;
        int16_t pid = remap[g_tree[i].parent];
        if (pid < 0) continue;

        uint32_t addr = g_tree[i].addr;
        out[w].id = (uint16_t)w;
        out[w].parent = (uint16_t)pid;
        out[w].addr = addr;
        out[w].calls = g_tree[i].calls;
        out[w].cpu_self = g_tree[i].cpu_self;
        out[w].cpu_incl = cpu_inc[i];
        out[w].ic_self_hits = g_tree[i].ic_self_hits;
        out[w].ic_self_misses = g_tree[i].ic_self_misses;
        out[w].ic_incl_hits = ih_inc[i];
        out[w].ic_incl_misses = im_inc[i];

        uint32_t base = 0;
        const char *sym = emu_sym_lookup(addr, &base);
        if (sym && sym[0]) {
            if (addr > base) snprintf(out[w].name, sizeof out[w].name, "%s+0x%x", sym, addr - base);
            else snprintf(out[w].name, sizeof out[w].name, "%s", sym);
        } else {
            out[w].name[0] = '\0';
        }
        remap[i] = (int16_t)w;
        w++;
    }
    return w;
}
