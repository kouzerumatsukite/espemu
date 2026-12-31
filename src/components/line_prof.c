#include "line_prof.h"
#include "../emu.h"
#include "prof_core.h"
#include <stdlib.h>
#include <string.h>

line_prof_state_t g_line_prof;
// One table per core, each allocated on first use: 8 MB, kept out of .bss (the WASM build has a fixed memory size).
// ESP8266 only ever touches core 0, so a single chip pays for a single table.
static line_prof_row_t *tabs[PROF_CORES];
static uint32_t cur_pcs[PROF_CORES];   // address of the instruction being executed, per core
#define tab (tabs[g_prof_core])
#define cur_pc (cur_pcs[g_prof_core])

void line_prof_set_active(bool on)
{
    if (on) {
        // Allocate the core 0 table now and the others when a core first runs (see line_prof_exec_slow).
        if (!tabs[0]) {
            tabs[0] = calloc(LINE_PROF_SLOTS, sizeof *tabs[0]);
            if (!tabs[0]) return;
        }
    }
    g_line_prof.active = on;
}

void line_prof_reset(void)
{
    bool was = g_line_prof.active;
    for (int c = 0; c < PROF_CORES; c++) {
        if (tabs[c]) memset(tabs[c], 0, LINE_PROF_SLOTS * sizeof *tabs[c]);
    }
    memset(&g_line_prof, 0, sizeof g_line_prof);
    g_line_prof.active = was;
}

static line_prof_row_t *slot(uint32_t addr)
{
    if (!tab) return NULL;
    uint32_t h = (addr * 2654435761u) >> (32 - 18);
    for (uint32_t k = 0; k < 16; k++) {
        line_prof_row_t *r = &tab[(h + k) & (LINE_PROF_SLOTS - 1u)];
        if (!r->used) { r->used = 1; r->addr = addr; g_line_prof.used++; return r; }
        if (r->addr == addr) return r;
    }
    g_line_prof.dropped++;
    return NULL;
}

void line_prof_exec_slow(uint32_t pc)
{
    if (!tab) {
        tab = calloc(LINE_PROF_SLOTS, sizeof *tab);
        if (!tab) { g_line_prof.dropped++; return; }
    }
    cur_pc = pc;
    line_prof_row_t *r = slot(pc);
    if (r) r->exec++;
}
void line_prof_read_slow(uint32_t a)
{
    line_prof_row_t *r = slot(a);       if (r) r->read++;
    r = slot(cur_pc);                   if (r) r->loads++;
}
void line_prof_icache_slow(uint32_t a, int data, int miss)
{
    line_prof_row_t *r = slot(a);
    if (r) { if (!data) { if (miss) r->imiss++; } else if (miss) r->dmiss++; else r->dhit++; }
    if (data && miss) { r = slot(cur_pc); if (r) r->ldmiss++; }
}
void line_prof_cycles_slow(uint32_t n)
{
    line_prof_row_t *r = slot(cur_pc);
    if (r) { r->cycles += n; g_line_prof.have_cycles = true; }
}
void line_prof_write_slow(uint32_t a)
{
    line_prof_row_t *r = slot(a);       if (r) r->write++;
    r = slot(cur_pc);                   if (r) r->stores++;
}

void line_prof_get_core(int core, uint32_t addr, uint64_t *exec, uint64_t *read, uint64_t *write)
{
    uint64_t e = 0, rd = 0, w = 0;
    uint32_t h = (addr * 2654435761u) >> (32 - 18);
    const line_prof_row_t *t = (core >= 0 && core < PROF_CORES) ? tabs[core] : NULL;
    for (uint32_t k = 0; t && k < 16; k++) {
        const line_prof_row_t *r = &t[(h + k) & (LINE_PROF_SLOTS - 1u)];
        if (!r->used) break;
        if (r->addr == addr) { e = r->exec; rd = r->read; w = r->write; break; }
    }
    if (exec) *exec = e;
    if (read) *read = rd;
    if (write) *write = w;
}

// All cores together (a single core on an ESP8266).
void line_prof_get(uint32_t addr, uint64_t *exec, uint64_t *read, uint64_t *write)
{
    uint64_t e = 0, rd = 0, w = 0;
    for (int c = 0; c < PROF_CORES; c++) {
        uint64_t ce, cr, cw;
        line_prof_get_core(c, addr, &ce, &cr, &cw);
        e += ce; rd += cr; w += cw;
    }
    if (exec) *exec = e;
    if (read) *read = rd;
    if (write) *write = w;
}

static int cmp_addr(const void *a, const void *b)
{
    uint32_t x = ((const line_prof_row_t *)a)->addr, y = ((const line_prof_row_t *)b)->addr;
    return x < y ? -1 : x > y;
}

static void row_add(line_prof_row_t *d, const line_prof_row_t *r)
{
    d->exec += r->exec; d->read += r->read; d->write += r->write; d->loads += r->loads; d->stores += r->stores;
    d->dhit += r->dhit; d->dmiss += r->dmiss; d->imiss += r->imiss; d->ldmiss += r->ldmiss; d->cycles += r->cycles;
}

// core >= 0: that core only. core < 0: every core summed per address.
int line_prof_snapshot_core(int core, line_prof_row_t *out, int max_out)
{
    int n = 0;
    for (int c = 0; c < PROF_CORES; c++) {
        if (core >= 0 && c != core) continue;
        for (uint32_t i = 0; tabs[c] && i < LINE_PROF_SLOTS && n < max_out; i++)
            if (tabs[c][i].used) out[n++] = tabs[c][i];
    }
    qsort(out, (size_t)n, sizeof *out, cmp_addr);
    if (core < 0) {
        int w = 0;
        for (int i = 0; i < n; i++) {
            if (w && out[w - 1].addr == out[i].addr) row_add(&out[w - 1], &out[i]);
            else out[w++] = out[i];
        }
        n = w;
    }
    return n;
}

int line_prof_snapshot(line_prof_row_t *out, int max_out)
{
    return line_prof_snapshot_core(-1, out, max_out);
}

int line_prof_dump_core(const char *path, int core)
{
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    line_prof_row_t *rows = malloc(LINE_PROF_SLOTS * sizeof *rows);
    if (!rows) { fclose(f); return -1; }
    int n = line_prof_snapshot_core(core, rows, (int)LINE_PROF_SLOTS);
    fputs(g_line_prof.have_cycles ? "# addr exec read write loads stores dhit dmiss imiss ldmiss cycles [symbol]\n" : "# addr exec read write loads stores dhit dmiss imiss ldmiss [symbol]\n", f);
    fputs("# read/write/dhit/dmiss/imiss: accesses TO this address (dhit/dmiss: flash data reads that hit/missed the iCache; imiss: fetch misses)\n# loads/stores/ldmiss: accesses made BY the instruction at this address (ldmiss: its flash data reads that missed)\n", f);
    for (int i = 0; i < n; i++) {
        uint32_t sa = 0;
        const char *s = emu_sym_lookup(rows[i].addr, &sa);
        fprintf(f, "%08x %llu %llu %llu %llu %llu %llu %llu %llu %llu", rows[i].addr, (unsigned long long)rows[i].exec,
                (unsigned long long)rows[i].read, (unsigned long long)rows[i].write,
                (unsigned long long)rows[i].loads, (unsigned long long)rows[i].stores,
                (unsigned long long)rows[i].dhit, (unsigned long long)rows[i].dmiss,
                (unsigned long long)rows[i].imiss, (unsigned long long)rows[i].ldmiss);
        if (g_line_prof.have_cycles) fprintf(f, " %llu", (unsigned long long)rows[i].cycles);
        if (s && s[0]) {
            if (rows[i].addr > sa) fprintf(f, " %s+0x%x", s, rows[i].addr - sa);
            else fprintf(f, " %s", s);
        }
        fputc('\n', f);
    }
    if (g_line_prof.dropped) fprintf(f, "# dropped %llu accesses (table full)\n", (unsigned long long)g_line_prof.dropped);
    free(rows);
    fclose(f);
    return n;
}

typedef struct { uint32_t sym; char name[64]; uint64_t exec, read, write, loads, stores, dhit, dmiss, imiss, ldmiss, cycles; uint32_t addrs; } sym_total_t;

static int cmp_sym_total(const void *a, const void *b)
{
    const sym_total_t *x = a, *y = b;
    if (x->exec != y->exec) return x->exec > y->exec ? -1 : 1;
    uint64_t xa = x->read + x->write, ya = y->read + y->write;
    return xa == ya ? 0 : (xa > ya ? -1 : 1);
}

int line_prof_dump_symbols_core(const char *path, int core)
{
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    line_prof_row_t *rows = malloc(LINE_PROF_SLOTS * sizeof *rows);
    if (!rows) { fclose(f); return -1; }
    int n = line_prof_snapshot_core(core, rows, (int)LINE_PROF_SLOTS);
    // rows are sorted by address and symbols are monotonic in address, so equal symbols are adjacent per region;
    // use a growing array keyed by (sym addr) with a linear scan of the last entry first, then a full search.
    int cap = 1024, cnt = 0;
    sym_total_t *t = malloc((size_t)cap * sizeof *t);
    sym_total_t none; memset(&none, 0, sizeof none);
    snprintf(none.name, sizeof none.name, "(no symbol)");
    if (!t) { free(rows); fclose(f); return -1; }
    for (int i = 0; i < n; i++) {
        uint32_t sa = 0;
        const char *s = emu_sym_lookup(rows[i].addr, &sa);
        sym_total_t *e = NULL;
        if (!s || !s[0]) e = &none;
        else {
            if (cnt && t[cnt - 1].sym == sa && !strcmp(t[cnt - 1].name, s)) e = &t[cnt - 1];
            else for (int k = 0; k < cnt; k++) if (t[k].sym == sa && !strcmp(t[k].name, s)) { e = &t[k]; break; }
            if (!e) {
                if (cnt == cap) {
                    cap *= 2;
                    sym_total_t *nt = realloc(t, (size_t)cap * sizeof *t);
                    if (!nt) { free(t); free(rows); fclose(f); return -1; }
                    t = nt;
                }
                e = &t[cnt++];
                memset(e, 0, sizeof *e);
                e->sym = sa;
                snprintf(e->name, sizeof e->name, "%s", s);
            }
        }
        e->exec += rows[i].exec; e->read += rows[i].read; e->write += rows[i].write; e->loads += rows[i].loads; e->stores += rows[i].stores; e->dhit += rows[i].dhit; e->dmiss += rows[i].dmiss; e->imiss += rows[i].imiss; e->ldmiss += rows[i].ldmiss; e->cycles += rows[i].cycles; e->addrs++;
    }
    if (none.addrs) {
        if (cnt == cap) { cap++; t = realloc(t, (size_t)cap * sizeof *t); }
        t[cnt++] = none;
    }
    qsort(t, (size_t)cnt, sizeof *t, cmp_sym_total);
    fputs(g_line_prof.have_cycles ? "# exec read write loads stores dhit dmiss imiss ldmiss cycles addrs symbol\n" : "# exec read write loads stores dhit dmiss imiss ldmiss addrs symbol\n", f);
    for (int i = 0; i < cnt; i++) {
        fprintf(f, "%llu %llu %llu %llu %llu %llu %llu %llu %llu", (unsigned long long)t[i].exec, (unsigned long long)t[i].read,
                (unsigned long long)t[i].write, (unsigned long long)t[i].loads, (unsigned long long)t[i].stores,
                (unsigned long long)t[i].dhit, (unsigned long long)t[i].dmiss, (unsigned long long)t[i].imiss,
                (unsigned long long)t[i].ldmiss);
        if (g_line_prof.have_cycles) fprintf(f, " %llu", (unsigned long long)t[i].cycles);
        fprintf(f, " %u %s\n", t[i].addrs, t[i].name);
    }
    free(t);
    free(rows);
    fclose(f);
    return cnt;
}

int line_prof_dump(const char *path)               { return line_prof_dump_core(path, -1); }
int line_prof_dump_symbols(const char *path)       { return line_prof_dump_symbols_core(path, -1); }
