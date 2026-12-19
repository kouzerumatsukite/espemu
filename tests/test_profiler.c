// Unit tests for call-tree profiler trie, balanced ROM/guest_call stack handling,
// recursion deduplication, partial resets, and symbol memory-region isolation.
#include "emu.h"
#include "components/icache_prof.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const ic_prof_tree_node_t *find_child(const ic_prof_tree_node_t *nodes, int n, uint16_t parent, uint32_t addr)
{
    for (int i = 1; i < n; i++) {
        if (nodes[i].parent == parent && nodes[i].addr == addr) return &nodes[i];
    }
    return NULL;
}

static void test_inactive_zero_overhead(void)
{
    ic_prof_set_active(false);
    ic_prof_set_cpu_active(false);
    emu_prof_set_active(false);
    ic_prof_reset();
    emu_prof_reset();

    assert(!g_ic_prof_active);
    assert(!g_ic_prof_stack_active);
    ic_prof_call(0x40201000u, 0x40200010u);
    ic_prof_cpu_hit(0x40201000u);
    ic_prof_hit(0);
    ic_prof_miss(0);

    static ic_prof_tree_node_t nodes[64];
    int n = ic_prof_tree_snapshot(nodes, 64);
    assert(n == 1);
    assert(nodes[0].id == 0 && nodes[0].parent == 0);
    assert(strcmp(nodes[0].name, "<root>") == 0);
    assert(nodes[0].cpu_incl == 0 && nodes[0].ic_incl_hits == 0 && nodes[0].ic_incl_misses == 0);
}

static void test_branching_call_paths(void)
{
    ic_prof_reset();
    emu_prof_reset();
    emu_sym_clear();

    const uint32_t MAIN = 0x40201000u;
    const uint32_t FN_A = 0x40201100u;
    const uint32_t FN_B = 0x40201200u;
    const uint32_t LEAF = 0x40201300u;

    ic_prof_set_active(true);
    ic_prof_set_cpu_active(true);
    assert(g_ic_prof_stack_active);

    // main -> A -> leaf
    ic_prof_call(MAIN, 0x4000FC0Cu);
    ic_prof_cpu_hit(MAIN);
    ic_prof_call(FN_A, MAIN + 0x10u);
    ic_prof_cpu_hit(FN_A);
    ic_prof_hit(0);
    ic_prof_call(LEAF, FN_A + 0x10u);
    ic_prof_cpu_hit(LEAF);
    ic_prof_cpu_hit(LEAF);
    ic_prof_miss(0);
    ic_prof_ret(FN_A + 0x10u);
    ic_prof_ret(MAIN + 0x10u);

    // main -> B -> leaf
    ic_prof_call(FN_B, MAIN + 0x20u);
    ic_prof_miss(0);
    ic_prof_call(LEAF, FN_B + 0x10u);
    ic_prof_cpu_hit(LEAF);
    ic_prof_hit(0);
    ic_prof_ret(FN_B + 0x10u);
    ic_prof_ret(MAIN + 0x20u);
    ic_prof_ret(0x4000FC0Cu);

    static ic_prof_tree_node_t nodes[64];
    int n = ic_prof_tree_snapshot(nodes, 64);
    assert(n == 6); // root, main, A, A->leaf, B, B->leaf

    const ic_prof_tree_node_t *m = find_child(nodes, n, 0, MAIN);
    assert(m && m->calls == 1 && m->cpu_self == 1 && m->cpu_incl == 5);
    assert(m->ic_incl_hits == 2 && m->ic_incl_misses == 2);

    const ic_prof_tree_node_t *a = find_child(nodes, n, m->id, FN_A);
    assert(a && a->calls == 1 && a->cpu_self == 1 && a->cpu_incl == 3);
    assert(a->ic_self_hits == 1 && a->ic_incl_hits == 1 && a->ic_incl_misses == 1);

    const ic_prof_tree_node_t *al = find_child(nodes, n, a->id, LEAF);
    assert(al && al->calls == 1 && al->cpu_self == 2 && al->cpu_incl == 2);
    assert(al->ic_self_misses == 1 && al->ic_self_hits == 0);

    const ic_prof_tree_node_t *b = find_child(nodes, n, m->id, FN_B);
    assert(b && b->calls == 1 && b->cpu_self == 0 && b->cpu_incl == 1);
    assert(b->ic_self_misses == 1 && b->ic_incl_misses == 1 && b->ic_incl_hits == 1);

    const ic_prof_tree_node_t *bl = find_child(nodes, n, b->id, LEAF);
    assert(bl && bl->calls == 1 && bl->cpu_self == 1 && bl->cpu_incl == 1);
    assert(bl->ic_self_hits == 1 && bl->ic_self_misses == 0);

    // Flat ic_prof_top aggregates both LEAF call sites
    ic_prof_entry_t top[16];
    ic_prof_summary_t sum;
    int nt = ic_prof_top(top, 16, &sum);
    assert(sum.total_hits == 2 && sum.total_misses == 2);
    bool found_leaf = false;
    for (int i = 0; i < nt; i++) {
        if (top[i].addr == LEAF) {
            assert(top[i].incl_hits == 1 && top[i].incl_misses == 1);
            assert(top[i].self_hits == 1 && top[i].self_misses == 1);
            found_leaf = true;
        }
    }
    assert(found_leaf);
}

static void test_direct_recursion_no_double_count(void)
{
    ic_prof_reset();
    ic_prof_set_active(true);
    ic_prof_set_cpu_active(true);

    const uint32_t REC = 0x40202000u;
    ic_prof_call(REC, 0x4000FC0Cu);
    ic_prof_cpu_hit(REC);
    ic_prof_miss(0);
    ic_prof_call(REC, REC + 0x10u);
    ic_prof_cpu_hit(REC);
    ic_prof_hit(0);
    ic_prof_call(REC, REC + 0x10u);
    ic_prof_cpu_hit(REC);
    ic_prof_miss(0);
    ic_prof_ret(REC + 0x10u);
    ic_prof_ret(REC + 0x10u);
    ic_prof_ret(0x4000FC0Cu);

    static ic_prof_tree_node_t nodes[32];
    int n = ic_prof_tree_snapshot(nodes, 32);
    assert(n == 4); // <root> -> REC -> REC -> REC
    assert(nodes[0].cpu_incl == 3);
    assert(nodes[0].ic_incl_hits == 1 && nodes[0].ic_incl_misses == 2);
    assert(nodes[1].parent == 0 && nodes[1].cpu_incl == 3 && nodes[1].cpu_self == 1);
    assert(nodes[2].parent == nodes[1].id && nodes[2].cpu_incl == 2 && nodes[2].cpu_self == 1);
    assert(nodes[3].parent == nodes[2].id && nodes[3].cpu_incl == 1 && nodes[3].cpu_self == 1);

    // Flat ic_prof_top must deduplicate recursive stack frames
    ic_prof_entry_t top[8];
    ic_prof_summary_t sum;
    int nt = ic_prof_top(top, 8, &sum);
    assert(nt == 1);
    assert(top[0].addr == REC);
    assert(top[0].incl_hits == 1 && top[0].incl_misses == 2);
    assert(top[0].self_hits == 1 && top[0].self_misses == 2);
}

static void test_longjmp_rom_and_guest_call_balance(void)
{
    ic_prof_reset();
    ic_prof_set_active(true);
    ic_prof_set_cpu_active(true);

    const uint32_t ROOT_TASK = 0x40203000u;
    const uint32_t MID       = 0x40203100u;
    const uint32_t DEEP      = 0x40203200u;
    const uint32_t ROM_DIV   = 0x4000DC88u; // __divsi3
    const uint32_t ISR       = 0x40100100u;

    // ETS_RUN_LOOP dispatch seeds root task
    ic_prof_after_rom(0x4000FE00u, 0, ROOT_TASK, 0x4000FE00u);
    assert(ic_prof_get_sp() == 1);

    // Normal nested calls + ROM subroutine return
    ic_prof_call(MID, ROOT_TASK + 0x10u);
    ic_prof_call(DEEP, MID + 0x10u);
    assert(ic_prof_get_sp() == 3);

    ic_prof_call(ROM_DIV, DEEP + 0x10u);
    assert(ic_prof_get_sp() == 4);
    ic_prof_cpu_hit(ROM_DIV);
    // Normal ROM return: new_pc == prev_ra
    ic_prof_after_rom(ROM_DIV, DEEP + 0x10u, DEEP + 0x10u, DEEP + 0x10u);
    assert(ic_prof_get_sp() == 3);

    // guest_call ISR balance (even if ISR does extra unmatched calls/rets)
    int saved_sp = ic_prof_get_sp();
    ic_prof_call(ISR, 0x4000FD00u);
    ic_prof_call(0x40203300u, ISR + 0x08u);
    ic_prof_cpu_hit(0x40203300u);
    ic_prof_trim_sp(saved_sp);
    assert(ic_prof_get_sp() == 3);

    // longjmp-like unwind jumping directly back to ROOT_TASK + 0x10u
    ic_prof_ret(ROOT_TASK + 0x10u);
    assert(ic_prof_get_sp() == 1);

    // Subsequent ETS_RUN_LOOP dispatch resets stack cleanly
    ic_prof_after_rom(0x4000FE00u, 0, 0x40203400u, 0x4000FE00u);
    assert(ic_prof_get_sp() == 1);

    static ic_prof_tree_node_t nodes[32];
    int n = ic_prof_tree_snapshot(nodes, 32);
    assert(n >= 2);
    assert(nodes[0].cpu_incl == 2);
    for (int i = 1; i < n; i++) assert(nodes[i].parent < nodes[i].id);
}

static void test_sym_region_isolation(void)
{
    const char *path = "/tmp/test_prof_regions.map";
    FILE *f = fopen(path, "w");
    assert(f != NULL);
    fputs("                0x3ffffff0                __stack\n", f);
    fputs("                0x40201000                flash_fn\n", f);
    fclose(f);

    char err[128] = "";
    int cnt = emu_sym_load_map(path, err, sizeof err);
    remove(path);
    assert(cnt == 2);

    uint32_t base = 0;
    // DRAM __stack (0x3FFFFFF0) is < 0x10000 below ROM 0x4000DC88, must NOT match!
    const char *rom_sym = emu_sym_lookup(0x4000DC88u, &base);
    assert(rom_sym && strcmp(rom_sym, "__divsi3") == 0);
    // Unmapped ROM address without ROM table entry must also NOT match __stack
    const char *rom_unknown = emu_sym_lookup(0x4000F124u, &base);
    assert(rom_unknown == NULL);
    // Flash symbol inside same region matches normally
    const char *fl = emu_sym_lookup(0x40201014u, &base);
    assert(fl && strcmp(fl, "flash_fn") == 0 && base == 0x40201000u);
    // DRAM symbol matches DRAM
    const char *dr = emu_sym_lookup(0x3FFFFFF4u, &base);
    assert(dr && strcmp(dr, "__stack") == 0 && base == 0x3FFFFFF0u);

    emu_sym_clear();
}

static void test_partial_resets(void)
{
    ic_prof_reset();
    emu_prof_reset();
    ic_prof_set_active(true);
    ic_prof_set_cpu_active(true);

    const uint32_t FN = 0x40204000u;
    ic_prof_call(FN, 0x4000FC0Cu);
    ic_prof_cpu_hit(FN);
    ic_prof_cpu_hit(FN);
    ic_prof_hit(0);
    ic_prof_miss(0);
    ic_prof_ret(0x4000FC0Cu);

    // Reset CPU only -> iCache data stays
    ic_prof_reset_cpu();
    static ic_prof_tree_node_t nodes[16];
    int n = ic_prof_tree_snapshot(nodes, 16);
    assert(n == 2);
    assert(nodes[0].cpu_incl == 0);
    assert(nodes[0].ic_incl_hits == 1 && nodes[0].ic_incl_misses == 1);

    // Re-add CPU hits, then reset iCache only -> CPU data stays
    ic_prof_call(FN, 0x4000FC0Cu);
    ic_prof_cpu_hit(FN);
    ic_prof_ret(0x4000FC0Cu);
    ic_prof_reset_icache();
    n = ic_prof_tree_snapshot(nodes, 16);
    assert(n == 2);
    assert(nodes[0].cpu_incl == 1);
    assert(nodes[0].ic_incl_hits == 0 && nodes[0].ic_incl_misses == 0);

    ic_prof_set_active(false);
    ic_prof_set_cpu_active(false);
    ic_prof_reset();
}

int main(void)
{
    test_inactive_zero_overhead();
    test_branching_call_paths();
    test_direct_recursion_no_double_count();
    test_longjmp_rom_and_guest_call_balance();
    test_sym_region_isolation();
    test_partial_resets();
    printf("test-profiler: all assertions passed\n");
    return 0;
}
