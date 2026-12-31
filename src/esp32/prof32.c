// Cycle profiler for the ESP32 emulator: cycles per instruction address (split by cost category),
// a call tree built from CALLn / RETW (inclusive time per function), and flame-graph stacks.
#include "esp32.h"
#include "x32_internal.h"
#include <stdlib.h>
#include <string.h>

typedef struct { uint32_t pc; uint32_t used; uint64_t exec, cycles; uint64_t cat[X32_C_N]; } line_t;
#define LINE_SLOTS (1u << 18)
typedef struct { uint32_t parent, func; uint64_t self, insns, calls; } node_t;
#define CH_SLOTS (1u << 18)
typedef struct { uint32_t node, ret; uint8_t exc; } frame_t;
#define MAX_DEPTH 512

// One profile per core. The SMP scheduler (smp32.c) calls x32_prof_set_core() on every switch, so everything below
// works on the running core's profile through `cx`; the dumps pick a core explicitly. The APP core's tables are only
// allocated once it runs while the profiler is on, so a single-core run costs what it did.
typedef struct {
    line_t *lines;
    uint64_t lines_dropped;
    node_t *nodes; uint32_t nnodes, cap_nodes;
    uint32_t *child;                    // hash (parent, func) -> node index + 1
    frame_t stack[MAX_DEPTH];
    int depth;
    uint32_t cur;                       // current node
    uint64_t unmatched_rets, cache_i[2], cache_d[2];
} prof_t;

bool x32_prof_on;
static prof_t pr[2];
static prof_t *cx = &pr[0];
int x32_prof_core_used(int core) { return pr[core ? 1 : 0].nnodes > 0; }   // before the macros below hide the member names
#define lines (cx->lines)
#define lines_dropped (cx->lines_dropped)
#define nodes (cx->nodes)
#define nnodes (cx->nnodes)
#define cap_nodes (cx->cap_nodes)
#define child (cx->child)
#define stack (cx->stack)
#define depth (cx->depth)
#define cur (cx->cur)
#define unmatched_rets (cx->unmatched_rets)
#define cache_i (cx->cache_i)
#define cache_d (cx->cache_d)

void x32_prof_cache(int data, int miss) { if (data) cache_d[miss]++; else cache_i[miss]++; }

static uint32_t node_get(uint32_t parent, uint32_t func)
{
    uint32_t h = ((parent * 2654435761u) ^ (func * 40503u)) & (CH_SLOTS - 1);
    for (uint32_t k = 0; k < CH_SLOTS; k++, h = (h + 1) & (CH_SLOTS - 1)) {
        uint32_t v = child[h];
        if (!v) break;
        if (nodes[v - 1].parent == parent && nodes[v - 1].func == func) return v - 1;
    }
    if (nnodes + 1 >= CH_SLOTS / 2) return parent;          // tree full: stay put
    if (nnodes == cap_nodes) { cap_nodes = cap_nodes ? cap_nodes * 2 : 4096; nodes = realloc(nodes, cap_nodes * sizeof *nodes); }
    node_t *n = &nodes[nnodes];
    memset(n, 0, sizeof *n); n->parent = parent; n->func = func;
    child[h] = ++nnodes;
    return nnodes - 1;
}

static void push(uint32_t func, uint32_t ret, int exc);

static int prof_alloc(void)
{
    if (!lines) {
        lines = calloc(LINE_SLOTS, sizeof *lines);
        child = calloc(CH_SLOTS, sizeof *child);
        nnodes = 0;
        if (lines && child) {
            node_get(0, 0);                 // root
            nodes[0].parent = UINT32_MAX;
            cur = 0; depth = 0;
        }
    }
    return lines && child;
}

void x32_prof_enable(bool on)
{
    if (on) prof_alloc();
    x32_prof_on = on && lines && child;
}

// Called on every core switch. The APP core gets its own tables the first time it runs with the profiler on; its
// entry point becomes the root function, as the PRO core's does.
void x32_prof_set_core(int core)
{
    cx = &pr[core ? 1 : 0];
    if (x32_prof_on && !lines && prof_alloc()) push(X.pc, 0, 0);
}

void x32_prof_insn(uint32_t pc, const uint32_t *cat, uint32_t total)
{
    uint32_t h = (pc * 2654435761u) >> 14;
    line_t *l = NULL;
    for (uint32_t k = 0; k < 32; k++) {
        line_t *c = &lines[(h + k) & (LINE_SLOTS - 1)];
        if (!c->used) { c->used = 1; c->pc = pc; l = c; break; }
        if (c->pc == pc) { l = c; break; }
    }
    if (l) {
        l->exec++; l->cycles += total;
        for (int i = 0; i < X32_C_N; i++) l->cat[i] += cat[i];
    } else lines_dropped++;
    nodes[cur].self += total;
    nodes[cur].insns++;
}

static void push(uint32_t func, uint32_t ret, int exc)
{
    if (depth == MAX_DEPTH) { memmove(stack, stack + 1, sizeof stack[0] * (MAX_DEPTH - 1)); depth--; }
    stack[depth].node = cur; stack[depth].ret = ret; stack[depth].exc = (uint8_t)exc; depth++;
    cur = node_get(cur, func);
    nodes[cur].calls++;
}

void x32_prof_call(uint32_t target, uint32_t ret) { if (lines) push(target, ret, 0); }
void x32_prof_exc(uint32_t vector, uint32_t resume) { if (lines) push(vector, resume, 1); }

void x32_prof_ret(uint32_t to)
{
    if (!lines) return;
    for (int d = depth - 1; d >= 0 && d >= depth - 16; d--) {
        if (!stack[d].exc && (stack[d].ret & 0x3FFFFFFFu) == (to & 0x3FFFFFFFu)) { cur = stack[d].node; depth = d; return; }
    }
    unmatched_rets++;
}

void x32_prof_exc_ret(void)
{
    if (!lines) return;
    for (int d = depth - 1; d >= 0 && d >= depth - 16; d--) if (stack[d].exc) { cur = stack[d].node; depth = d; return; }
}

// ---- reports ----
static const char *fname(uint32_t a, char *buf, size_t n)
{
    uint32_t st;
    const char *s = x32_sym_name(a, &st);
    if (s && st == a) return s;
    if (s) { snprintf(buf, n, "%s+0x%x", s, a - st); return buf; }
    const char *r = x32_rom_name(a);
    if (r) return r;
    snprintf(buf, n, "0x%08x", a);
    return buf;
}

typedef struct { uint32_t addr; uint64_t self, incl, insns, calls; uint64_t cat[X32_C_N]; int on_path; } fstat_t;
static fstat_t *fs; static size_t nfs;

static fstat_t *fstat_of(uint32_t addr)
{
    for (size_t i = 0; i < nfs; i++) if (fs[i].addr == addr) return &fs[i];
    fs = realloc(fs, (nfs + 1) * sizeof *fs);
    memset(&fs[nfs], 0, sizeof *fs); fs[nfs].addr = addr;
    return &fs[nfs++];
}

static uint32_t func_of(uint32_t pc)
{
    uint32_t st;
    if (x32_sym_name(pc, &st)) return st;
    if (pc - X32_ROM0_BASE < 0x400) return X32_ROM0_BASE + (pc - X32_ROM0_BASE) / 0x40 * 0x40;
    return pc;
}

static int cmp_self(const void *a, const void *b) { const fstat_t *x = a, *y = b; return x->self < y->self ? 1 : x->self > y->self ? -1 : 0; }

static int dump_functions(const char *path)
{
    if (!lines) return -1;
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    free(fs); fs = NULL; nfs = 0;
    uint64_t total = 0, total_insns = 0;
    for (uint32_t i = 0; i < LINE_SLOTS; i++) {
        if (!lines[i].used) continue;
        total_insns += lines[i].exec;
        fstat_t *s = fstat_of(func_of(lines[i].pc));
        s->self += lines[i].cycles; s->insns += lines[i].exec;
        for (int c = 0; c < X32_C_N; c++) s->cat[c] += lines[i].cat[c];
        total += lines[i].cycles;
    }
    // Inclusive time: subtree totals of the call tree, counting a function once per path (recursion).
    uint64_t *sub = calloc(nnodes, sizeof *sub);
    for (uint32_t i = nnodes; i-- > 1; ) { sub[i] += nodes[i].self; if (nodes[i].parent != UINT32_MAX) sub[nodes[i].parent] += sub[i]; }
    for (uint32_t i = 1; i < nnodes; i++) {
        uint32_t fa = func_of(nodes[i].func);
        int again = 0;
        for (uint32_t p = nodes[i].parent; p && p != UINT32_MAX; p = nodes[p].parent) if (func_of(nodes[p].func) == fa) { again = 1; break; }
        fstat_t *s = fstat_of(fa);
        s->calls += nodes[i].calls;
        if (!again) s->incl += sub[i];
    }
    free(sub);
    qsort(fs, nfs, sizeof *fs, cmp_self);
    fprintf(f, "# esp32emu cycle profile: %llu cycles, %llu instructions profiled, CPU %u MHz at the end\n",
            (unsigned long long)total, (unsigned long long)total_insns, XE.cpu_mhz);
    fprintf(f, "# self%% self_cycles incl_cycles calls insns CPI | interlock branch ifetch dfetch periph div exc rom | function\n");
    for (size_t i = 0; i < nfs; i++) {
        char b[96];
        fstat_t *s = &fs[i];
        if (!s->self && !s->incl) continue;
        fprintf(f, "%6.2f %12llu %12llu %8llu %10llu %5.2f | %llu %llu %llu %llu %llu %llu %llu %llu | %s\n",
                total ? 100.0 * (double)s->self / (double)total : 0.0, (unsigned long long)s->self, (unsigned long long)s->incl,
                (unsigned long long)s->calls, (unsigned long long)s->insns, s->insns ? (double)s->self / (double)s->insns : 0.0,
                (unsigned long long)s->cat[X32_C_INTERLOCK], (unsigned long long)s->cat[X32_C_BRANCH], (unsigned long long)s->cat[X32_C_IFETCH],
                (unsigned long long)s->cat[X32_C_DFETCH], (unsigned long long)s->cat[X32_C_PERIPH], (unsigned long long)s->cat[X32_C_DIV],
                (unsigned long long)s->cat[X32_C_EXC], (unsigned long long)s->cat[X32_C_ROM], fname(s->addr, b, sizeof b));
    }
    if (lines_dropped || unmatched_rets) fprintf(f, "# %llu instructions not counted (table full), %llu returns without a matching call\n",
                                                 (unsigned long long)lines_dropped, (unsigned long long)unmatched_rets);
    fclose(f);
    return 0;
}

static int cmp_line(const void *a, const void *b) { const line_t *x = a, *y = b; return x->pc < y->pc ? -1 : x->pc > y->pc; }

static int dump_lines(const char *path)
{
    if (!lines) return -1;
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    size_t n = 0;
    line_t *v = malloc(LINE_SLOTS * sizeof *v);
    for (uint32_t i = 0; i < LINE_SLOTS; i++) if (lines[i].used) v[n++] = lines[i];
    qsort(v, n, sizeof *v, cmp_line);
    fprintf(f, "# addr exec cycles CPI issue interlock branch ifetch dfetch periph div exc rom symbol\n");
    for (size_t i = 0; i < n; i++) {
        char b[96];
        fprintf(f, "%08x %llu %llu %.2f", v[i].pc, (unsigned long long)v[i].exec, (unsigned long long)v[i].cycles,
                v[i].exec ? (double)v[i].cycles / (double)v[i].exec : 0.0);
        for (int c = 0; c < X32_C_N; c++) fprintf(f, " %llu", (unsigned long long)v[i].cat[c]);
        fprintf(f, " %s\n", fname(v[i].pc, b, sizeof b));
    }
    free(v);
    fclose(f);
    return 0;
}

static void path_name(FILE *f, uint32_t n)
{
    if (!n || n == UINT32_MAX) return;
    if (nodes[n].parent && nodes[n].parent != UINT32_MAX) { path_name(f, nodes[n].parent); fputc(';', f); }
    char b[96];
    fputs(fname(nodes[n].func, b, sizeof b), f);
}

static int dump_folded(const char *path)
{
    if (!lines) return -1;
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    for (uint32_t i = 0; i < nnodes; i++) {
        if (!nodes[i].self) continue;
        if (i == 0) fputs("(entry)", f); else path_name(f, i);
        fprintf(f, " %llu\n", (unsigned long long)nodes[i].self);
    }
    fclose(f);
    return 0;
}

// Reports for one core (0 PRO, 1 APP). The plain x32_prof_dump_*() write the PRO core, which is all a single-core run has.

#define DUMP_CORE(name) \
    int x32_prof_dump_##name##_core(const char *path, int core) \
    { \
        prof_t *saved = cx; \
        cx = &pr[core ? 1 : 0]; \
        int rc = dump_##name(path); \
        cx = saved; \
        return rc; \
    } \
    int x32_prof_dump_##name(const char *path) { return x32_prof_dump_##name##_core(path, 0); }
DUMP_CORE(functions)
DUMP_CORE(lines)
DUMP_CORE(folded)
