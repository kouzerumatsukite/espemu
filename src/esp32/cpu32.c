// Xtensa LX6 interpreter for the classic ESP32 PRO CPU, with a scoreboard cycle model.
//
// ISA options modelled (ESP32 core configuration): code density, loops (zero overhead), extended L32R,
// MUL16, MUL32 + MULUH/MULSH, DIV32, NSA/MIN/MAX/SEXT/CLAMPS, booleans, single-precision FPU
// (coprocessor 0), 64 windowed AR registers, S32C1I, thread pointer, 32 interrupts at levels 1..5,
// debug (6) and NMI (7), three CCOMPARE timers, MAC16 (ACC 40 bits, M0..M3).
//
// Timing: every instruction issues in 1 cycle; a register read waits until the register is ready
// (scoreboard per physical register), branches/jumps/calls/returns add a refetch penalty, flash
// fetches and loads go through the cache model in mem32.c, peripheral accesses wait for the APB.
// All numbers come from X32C (esp32.h) and are inferred until hwtest_cycles confirms them.
#include "esp32.h"
#include "x32_internal.h"
#include "dev32.h"
#include <setjmp.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>

x32_cpu_t X;
x32_emu_t XE;
x32_costs X32C;                    // the table in use: X32C_lo below 160 MHz, X32C_hi from 160 MHz (selected by x32_set_clock)
x32_costs X32C_lo, X32C_hi;
uint64_t x32_now;
int x32_quiet;

static jmp_buf insn_jb;
static uint32_t cc[X32_C_N];       // cycles of the current instruction, by category
uint64_t x32_ccomp_at[3];          // XE.cycles at which CCOUNT reaches CCOMPARE[i] (per core: swapped by smp32.c)
#define ccomp_at x32_ccomp_at

static const int32_t B4CONST[16]  = { -1, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 16, 32, 64, 128, 256 };
static const uint32_t B4CONSTU[16] = { 32768, 65536, 2, 3, 4, 5, 6, 7, 8, 10, 12, 16, 32, 64, 128, 256 };
// Interrupt levels of the ESP32's 32 CPU interrupts (ESP-IDF esp32 interrupt table).
static const uint8_t INT_LEVEL[32] = { 1,1,1,1,1,1,1,1,1,1,1,3,1,1,7,3, 5,1,1,2,2,2,3,3,4,4,5,3,4,3,4,5 };
static const uint32_t LEVEL_VEC[8] = { 0, 0, 0x180, 0x1C0, 0x200, 0x240, 0x280, 0x2C0 };
#define EXCMLEVEL 3

void x32_log(const char *fmt, ...)
{
    if (x32_quiet) return;
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "[esp32] ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

void x32_abort_insn(void) { longjmp(insn_jb, 1); }
void x32_decode_invalidate(void) {}

void x32_halt(const char *why)
{
    if (!XE.stop) { XE.stop = 1; XE.stop_why = why; }
}

uint32_t x32_ccount(void) { return (uint32_t)XE.cycles + X.ccount_adj; }

static void ccomp_resched(int i)
{
    uint32_t now = (uint32_t)XE.cycles + X.ccount_adj;
    uint32_t d = X.ccompare[i] - now;
    ccomp_at[i] = XE.cycles + (d ? d : 0x100000000ull);
}

void x32_set_clock(uint32_t cpu_mhz, uint32_t apb_mhz) { x32_set_clock_khz(cpu_mhz * 1000u, apb_mhz * 1000u); }

// Clocks below 40 MHz are not whole numbers of ticks per cycle (the tick is 1/480 us): 8.5 MHz RC is 56.47 ticks, XTAL / 3 is 36. The
// fractional part is carried in XE.tfrac (x32_ticks_of), so time stays exact.
void x32_set_clock_khz(uint32_t cpu_khz, uint32_t apb_khz)
{
    if (!cpu_khz) cpu_khz = 80000;
    if (!apb_khz) apb_khz = 80000;
    XE.cpu_khz = cpu_khz; XE.apb_khz = apb_khz;
    XE.cpu_mhz = (cpu_khz + 500) / 1000; if (!XE.cpu_mhz) XE.cpu_mhz = 1;
    XE.apb_mhz = (apb_khz + 500) / 1000; if (!XE.apb_mhz) XE.apb_mhz = 1;
    XE.tpc_fp = (uint32_t)(((uint64_t)480000u << 16) / cpu_khz);
    XE.tpc = XE.tpc_fp >> 16; if (!XE.tpc) XE.tpc = 1;
    X32C = cpu_khz >= 160000 ? X32C_hi : X32C_lo;
}

void x32_add_cycles(uint64_t n, int cat)
{
    XE.cycles += n;
    XE.tick += x32_ticks_of(n);
    XE.cat[cat] += n;
}

// Defaults come from the first real-board runs of hwtest_all (classic ESP32, 80 and 240 MHz, the same numbers in two runs; docs/ESP32.md,
// "Board measurements"). The two clocks are separate tables because several costs are not a fixed number of CPU cycles: a taken
// branch costs 3.5 extra cycles at 80 MHz and 6.8 at 240, a peripheral load 6 and 12, an IRAM data load 9 and 14. Fields the board
// did not measure keep their inferred value (marked "inferred" in docs/ESP32.md).
void x32_costs_default(x32_costs *c)
{
    memset(c, 0, sizeof *c);
    c->load_lat = 3;  c->mul_lat = 2;   c->mulh_lat = 2;  c->div_cycles = 12;       // div_cycles: large operands; small ones take 4 (not modelled)
    c->fp_lat = 4;    c->fp_load_lat = 1; c->fp_div_lat = 4;                         // fp_div_lat inferred
    c->taken_branch = 4; c->jump = 4; c->jumpx = 3; c->call = 4; c->callx = 4;
    c->loop_insn = 1; c->loop_back = 0; c->entry = 0; c->exc_entry = 6; c->rfe = 9; c->s32c1i = 4;   // loop_insn, loop_back inferred; exc_entry/rfe: syscall entry and round trip measured, the split is a guess
    c->iram_load = 7; c->dport_load = 1; c->periph_load_apb = 4; c->periph_store_apb = 6;
    c->cache_hit = 0; c->cache_hit_data = 0; c->cache_miss = 16; c->cache_size = 32768; c->cache_ways = 2; c->cache_line = 32;   // ways inferred
    c->rtcf_load = 0; c->rtcs_load_apb = 54; c->rom_load = 0;
    c->psram_mhz = 40; c->psram_miss = 8; c->psram_wb = 0;                           // PSRAM: not measured (no PSRAM board)
    c->rtc_load_ns = 600; c->rtc_store_ns = 500; c->memw_extra = 4; c->rsil_extra = 2;
    c->rom_call = 20; c->rom_printf_char = 30;                                       // rom_call inferred
}

// The 240 MHz table: the same, with what the board measured differently at that clock.
void x32_costs_default_hi(x32_costs *c)
{
    x32_costs_default(c);
    c->fp_lat = 5; c->fp_load_lat = 2;
    c->taken_branch = 7; c->jump = 6; c->jumpx = 5; c->call = 5; c->callx = 5; c->entry = 1;
    c->iram_load = 12; c->periph_load_apb = 3; c->periph_store_apb = 4; c->s32c1i = 6;
    c->cache_miss = 51;                                  // flash refill is the same time in ns, so the fixed part grows with the clock
    c->rtcf_load = 1; c->rtcs_load_apb = 47; c->exc_entry = 11; c->rfe = 15; c->memw_extra = 5; c->rsil_extra = 3;
}

#define COST_FIELDS(X_) X_(load_lat) X_(mul_lat) X_(mulh_lat) X_(div_cycles) X_(fp_lat) X_(fp_load_lat) X_(fp_div_lat) \
    X_(taken_branch) X_(jump) X_(jumpx) X_(call) X_(callx) X_(loop_insn) X_(loop_back) X_(entry) X_(exc_entry) X_(rfe) \
    X_(s32c1i) X_(iram_load) X_(dport_load) X_(periph_load_apb) X_(periph_store_apb) X_(cache_hit) X_(cache_hit_data) X_(cache_miss) \
    X_(cache_size) X_(cache_ways) X_(cache_line) X_(rtcf_load) X_(rtcs_load_apb) X_(rom_load) X_(rtc_load_ns) X_(rtc_store_ns) X_(memw_extra) X_(rsil_extra) X_(psram_mhz) X_(psram_miss) X_(psram_wb) X_(rom_call) X_(rom_printf_char)

void x32_costs_print(FILE *f, const x32_costs *c)
{
    (void)c;
    fprintf(f, "# esp32emu cycle model (CPU cycles unless *_apb), 80 MHz values; \"name@240\" lines differ at 240 MHz. Board-measured defaults, see docs/ESP32.md.\n");
#define P_(n) fprintf(f, "%-18s %u\n", #n, X32C_lo.n);
    COST_FIELDS(P_)
#undef P_
#define Q_(n) if (X32C_hi.n != X32C_lo.n) fprintf(f, "%-18s %u\n", #n "@240", X32C_hi.n);
    COST_FIELDS(Q_)
#undef Q_
}

// "name value" sets both tables, "name@240 value" only the 240 MHz one, "name@80 value" only the 80 MHz one.
int x32_costs_load(x32_costs *c, const char *path)
{
    (void)c;
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256];
    int ln = 0, bad = 0;
    while (fgets(line, sizeof line, f)) {
        ln++;
        char *h = strchr(line, '#'); if (h) *h = 0;
        char name[64]; unsigned v;
        if (sscanf(line, " %63s %u", name, &v) != 2) continue;
        int lo = 1, hi = 1;
        char *at = strchr(name, '@');
        if (at) { lo = !strcmp(at + 1, "80"); hi = !strcmp(at + 1, "240"); *at = 0; if (!lo && !hi) { fprintf(stderr, "%s:%d: bad clock suffix\n", path, ln); bad = 1; continue; } }
        int ok = 0;
#define S_(n) if (!strcmp(name, #n)) { if (lo) X32C_lo.n = v; if (hi) X32C_hi.n = v; ok = 1; }
        COST_FIELDS(S_)
#undef S_
        if (!ok) { fprintf(stderr, "%s:%d: unknown cycle-model field '%s'\n", path, ln, name); bad = 1; }
    }
    fclose(f);
    x32_costs *t[2] = { &X32C_lo, &X32C_hi };
    for (int i = 0; i < 2; i++)
        if (t[i]->cache_line < 4 || (t[i]->cache_line & (t[i]->cache_line - 1))) { fprintf(stderr, "%s: cache_line must be a power of two\n", path); bad = 1; }
    X32C = XE.cpu_khz >= 160000 ? X32C_hi : X32C_lo;
    return bad ? -1 : 0;
}

void x32_cpu_reset(void)
{
    memset(&X, 0, sizeof X);
    X.ps = 0x1F;
    X.vecbase = X32_ROM0_BASE;
    X.ws = 1;
    X.pc = 0x40000400;
    memset(XE.rdy, 0, sizeof XE.rdy);
    memset(XE.frdy, 0, sizeof XE.frdy);
    XE.brdy = 0;
    for (int i = 0; i < 3; i++) ccomp_at[i] = UINT64_MAX;
}

// ---- Exceptions and interrupts ----
void x32_exception(uint32_t cause, uint32_t vaddr, uint32_t pc)
{
    X.waiting = 0;
    X.exccause = cause;
    X.excvaddr = vaddr;
    uint32_t vec;
    if (X.ps & X32_PS_EXCM) { X.depc = pc; vec = 0x3C0; }
    else { X.epc[1] = pc; X.ps |= X32_PS_EXCM; vec = (X.ps & X32_PS_UM) ? 0x340 : 0x300; }
    X.pc = X.vecbase + vec;
    cc[X32_C_EXC] += X32C.exc_entry;
    if (x32_prof_on) x32_prof_exc(X.pc, pc);
}

static void window_overflow(uint32_t pc, uint32_t ws_sh)
{
    uint32_t n = (uint32_t)__builtin_ctz(ws_sh) + 1;
    uint32_t owb = X.wb;
    X.wb = (X.wb + n) & 15;
    X.ps = (X.ps & ~X32_PS_OWB) | (owb << X32_PS_OWB_SH) | X32_PS_EXCM;
    X.epc[1] = pc;
    uint32_t gap = (uint32_t)__builtin_ctz((ws_sh >> n) | 0x10000u);
    X.pc = X.vecbase + (gap == 0 ? 0x00 : gap == 1 ? 0x80 : 0x100);
    cc[X32_C_EXC] += X32C.exc_entry;
    if (x32_prof_on) x32_prof_exc(X.pc, pc);
}

// WindowCheck: an instruction touching a(maxr) must not reach into a frame that is still live.
static inline int wchk(uint32_t pc, unsigned maxr)
{
    if (maxr < 4 || (X.ps & (X32_PS_WOE | X32_PS_EXCM)) != X32_PS_WOE) return 0;
    uint32_t ws_sh = ((X.ws | (X.ws << 16)) >> (X.wb + 1)) & 0xFFFF;
    if (!(ws_sh & ((1u << (maxr >> 2)) - 1))) return 0;
    window_overflow(pc, ws_sh);
    return 1;
}

static void take_interrupt(void)
{
    uint32_t pend = X.intpend & X.intenable;
    int best = 0, bl = 0;
    for (uint32_t m = pend; m; m &= m - 1) {
        int i = __builtin_ctz(m), l = INT_LEVEL[i];
        if (l > bl) { bl = l; best = i; }
    }
    (void)best;
    int cur = (int)(X.ps & X32_PS_INTLEVEL);
    if (bl <= cur && bl != 7) return;
    if (bl <= EXCMLEVEL && (X.ps & X32_PS_EXCM)) return;
    uint32_t pc = X.pc;
    X.waiting = 0;
    if (bl == 1) {
        X.epc[1] = pc; X.exccause = X32_EXC_LEVEL1_INT; X.ps |= X32_PS_EXCM;
        X.pc = X.vecbase + ((X.ps & X32_PS_UM) ? 0x340 : 0x300);
    } else {
        X.epc[bl] = pc; X.eps[bl] = X.ps;
        X.ps = (X.ps & ~X32_PS_INTLEVEL) | (uint32_t)bl | X32_PS_EXCM;
        X.pc = X.vecbase + LEVEL_VEC[bl];
    }
    x32_add_cycles(X32C.exc_entry, X32_C_EXC);
    if (x32_prof_on) x32_prof_exc(X.pc, pc);
}

// ---- Special registers ----
static uint32_t rsr(int sr)
{
    switch (sr) {
    case 0: return X.lbeg; case 1: return X.lend; case 2: return X.lcount;
    case 3: return X.sar; case 4: return X.br; case 5: return X.litbase; case 12: return X.scompare1;
    case 16: return X.acc_lo; case 17: return (uint32_t)(int32_t)(int8_t)X.acc_hi; case 32: case 33: case 34: case 35: return X.m[sr - 32];
    case 72: return X.wb; case 73: return X.ws; case 99: return X.atomctl;
    case 177: case 178: case 179: case 180: case 181: case 182: case 183: return X.epc[sr - 176];
    case 192: return X.depc;
    case 194: case 195: case 196: case 197: case 198: case 199: return X.eps[sr - 192];
    case 209: case 210: case 211: case 212: case 213: case 214: case 215: return X.excsave[sr - 208];
    case 224: return X.cpenable;
    case 226: return X.intpend;
    case 228: return X.intenable;
    case 230: return X.ps;
    case 231: return X.vecbase;
    case 232: return X.exccause;
    case 233: return X.debugcause;
    case 234: return (uint32_t)x32_now + X.ccount_adj;
    case 235: return XE.core ? 0xABABu : 0xCDCDu;   // PRID: PRO CPU 0xCDCD, APP CPU 0xABAB
    case 238: return X.excvaddr;
    case 240: case 241: case 242: return X.ccompare[sr - 240];
    case 244: case 245: case 246: case 247: return X.misc[sr - 244];
    default: return X.sr_other[sr & 255];
    }
}

static void wsr(int sr, uint32_t v)
{
    switch (sr) {
    case 0: X.lbeg = v; break; case 1: X.lend = v; break; case 2: X.lcount = v; break;
    case 3: X.sar = v & 63; break; case 4: X.br = v & 0xFFFF; break; case 5: X.litbase = v; break;
    case 12: X.scompare1 = v; break;
    case 16: X.acc_lo = v; break; case 17: X.acc_hi = v & 0xFF; break;
    case 32: case 33: case 34: case 35: X.m[sr - 32] = v; break;
    case 72: X.wb = v & 15; break; case 73: X.ws = v & 0xFFFF; break; case 99: X.atomctl = v; break;
    case 177: case 178: case 179: case 180: case 181: case 182: case 183: X.epc[sr - 176] = v; break;
    case 192: X.depc = v; break;
    case 194: case 195: case 196: case 197: case 198: case 199: X.eps[sr - 192] = v; break;
    case 209: case 210: case 211: case 212: case 213: case 214: case 215: X.excsave[sr - 208] = v; break;
    case 224: X.cpenable = v & 0xFF; break;
    case 226: X.intpend |= v & ((1u << 7) | (1u << 29)); break;                 // INTSET: software interrupts
    case 227: X.intpend &= ~(v & ((1u << 7) | (1u << 29) | (1u << 10) | (1u << 22) | (1u << 28) | (1u << 30))); break;
    case 228: X.intenable = v; break;
    case 230: X.ps = v; break;
    case 231: X.vecbase = v; break;
    case 232: X.exccause = v; break;
    case 233: X.debugcause = v; break;
    case 234: X.ccount_adj = v - (uint32_t)x32_now; for (int i = 0; i < 3; i++) ccomp_resched(i); break;
    case 238: X.excvaddr = v; break;
    case 240: case 241: case 242: {
        int i = sr - 240;
        X.ccompare[i] = v;
        X.intpend &= ~(1u << (i == 0 ? 6 : i == 1 ? 15 : 16));
        ccomp_resched(i);
        break;
    }
    case 244: case 245: case 246: case 247: X.misc[sr - 244] = v; break;
    default: X.sr_other[sr & 255] = v; break;
    }
}

// ---- Floating point helpers ----
static inline float f_(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline uint32_t b_(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

static uint32_t f2i(float v, int mode, int is_unsigned)   // mode: 0 nearest even, 1 trunc, 2 floor, 3 ceil
{
    if (v != v) return is_unsigned ? 0xFFFFFFFFu : 0x7FFFFFFFu;   // NaN (inferred: positive saturation)
    double d = v;
    d = mode == 0 ? nearbyint(d) : mode == 1 ? trunc(d) : mode == 2 ? floor(d) : ceil(d);
    if (is_unsigned && !(d < 0)) {                                // negative values take the signed path (as Espressif's QEMU does)
        if (d >= 4294967295.0) return 0xFFFFFFFFu;
        return (uint32_t)d;
    }
    if (d >= 2147483647.0) return 0x7FFFFFFFu;
    if (d <= -2147483648.0) return 0x80000000u;
    return (uint32_t)(int32_t)d;
}

// DIV0.S ... DIVN.S implement the division / square-root sequences that libgcc uses (__divsf3,
// __ieee754_sqrtf). Their exact per-step bit results are not public; the intermediate registers here
// hold close approximations, and the final DIVN.S of a sequence returns the IEEE result of the
// operands that MKDADJ.S / MKSADJ.S saw. Instruction count and latency are those of the real sequence.
static struct { int kind; float a, b; } fpseq;   // kind: 0 none, 1 divide a/b, 2 sqrt a

static float fnorm01(float x)   // |x| scaled into [1,2), negated
{
    if (x == 0 || x != x || isinf(x)) return -1.0f;
    int e; float m = frexpf(fabsf(x), &e);
    return -(m * 2.0f);
}

static inline uint32_t sext(uint32_t v, int bits) { return (uint32_t)((int32_t)(v << (32 - bits)) >> (32 - bits)); }
static inline uint32_t nsau(uint32_t x) { return x ? (uint32_t)__builtin_clz(x) : 32; }
static inline uint32_t nsa(uint32_t x) { uint32_t y = (int32_t)x < 0 ? ~x : x; return y ? (uint32_t)__builtin_clz(y) - 1 : 31; }

// ---- The interpreter ----
#define PHYS(n) ((X.wb * 4 + (n)) & 63)
#define A(n)    X.ar[PHYS(n)]
#define SRC(n)  do { uint64_t r_ = XE.rdy[PHYS(n)]; if (r_ > x32_now) { cc[X32_C_INTERLOCK] += (uint32_t)(r_ - x32_now); x32_now = r_; } } while (0)
#define FSRC(n) do { uint64_t r_ = XE.frdy[(n)]; if (r_ > x32_now) { cc[X32_C_INTERLOCK] += (uint32_t)(r_ - x32_now); x32_now = r_; } } while (0)
#define BSRC()  do { if (XE.brdy > x32_now) { cc[X32_C_INTERLOCK] += (uint32_t)(XE.brdy - x32_now); x32_now = XE.brdy; } } while (0)
#define DST(n, lat) do { XE.rdy[PHYS(n)] = x32_now + (lat); } while (0)
#define FDST(n, lat) do { XE.frdy[(n)] = x32_now + (lat); } while (0)
#define WC(m)   do { if (wchk(pc, (m))) goto done; } while (0)
#define ILLEGAL() do { x32_log("illegal instruction %06x at %08x", insn, pc); x32_exception(X32_EXC_ILLEGAL, 0, pc); goto done; } while (0)
#define FPCHK() do { if (!(X.cpenable & 1)) { x32_exception(X32_EXC_CP0_DISABLED, 0, pc); goto done; } } while (0)
#define TAKEN(tg) do { npc = (tg); seq = 0; cc[X32_C_BRANCH] += X32C.taken_branch; } while (0)
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define MAX3(a, b, c) MAX2(MAX2(a, b), c)

// Data access with the cost charged to the right category.
static inline uint32_t ld(uint32_t a, int size, uint32_t pc, uint32_t *mc)
{
    uint32_t c = 0;
    uint32_t v = x32_load(a, size, pc, &c);
    if (c) {
        int cat = (a - X32_PERI_BASE < X32_PERI_SIZE || a - X32_AHB_BASE < X32_AHB_SIZE) ? X32_C_PERIPH : X32_C_DFETCH;
        cc[cat] += c;
    }
    *mc = c;
    return v;
}
static inline void st(uint32_t a, uint32_t v, int size, uint32_t pc)
{
    uint32_t c = 0;
    x32_store(a, v, size, pc, &c);
    cc[X32_C_PERIPH] += c;
}

static inline void do_call(uint32_t pc, uint32_t target, unsigned n)
{
    if (n) { A(n * 4) = (n << 30) | ((pc + 3) & 0x3FFFFFFFu); X.ps = (X.ps & ~X32_PS_CALLINC) | (n << X32_PS_CALLINC_SH); }
    else A(0) = pc + 3;
    if (x32_prof_on) x32_prof_call(target, pc + 3);
}

static void exec_insn(uint32_t pc, const uint8_t *p);

void x32_step(void)
{
    memset(cc, 0, sizeof cc);
    if (X.intpend & X.intenable) take_interrupt();
    const uint32_t pc = X.pc;
    const uint64_t start = XE.cycles;

    if (pc - X32_ROM0_BASE < X32_ROM0_SIZE && pc >= X32_ROM0_BASE + 0x180) {   // past the window vectors: C ROM
        x32_now = XE.cycles;
        if (x32_rom_call(pc)) {
            XE.insns++;
            uint32_t tot = 0;
            for (int i = 0; i < X32_C_N; i++) { XE.cat[i] += cc[i]; tot += cc[i]; }
            XE.cycles += tot; XE.tick += x32_ticks_of(tot);
            return;
        }
    }

    uint32_t fc = 0;
    const uint8_t *p = x32_fetch_ptr(pc, &fc);
    if (!p) {
        x32_log("instruction fetch from %08x (unmapped or cache off)", pc);
        x32_now = XE.cycles;
        x32_exception(X32_EXC_IFETCH_PROHIB, pc, pc);
        uint32_t tot = 1 + cc[X32_C_EXC];
        XE.cycles += tot; XE.tick += x32_ticks_of(tot); XE.cat[X32_C_EXC] += tot;
        return;
    }
    cc[X32_C_IFETCH] = fc;
    x32_now = XE.cycles + fc;
    cc[X32_C_ISSUE] = 1;
    x32_fault = 0;
    if (!setjmp(insn_jb)) exec_insn(pc, p);

    uint64_t end = x32_now + cc[X32_C_ISSUE] + cc[X32_C_BRANCH] + cc[X32_C_DFETCH] + cc[X32_C_PERIPH] + cc[X32_C_DIV] + cc[X32_C_EXC] + cc[X32_C_ROM];
    uint32_t tot = (uint32_t)(end - start);
    XE.cycles = end;
    XE.tick += x32_ticks_of(tot);
    XE.insns++;
    for (int i = 0; i < X32_C_N; i++) XE.cat[i] += cc[i];
    if (x32_prof_on) x32_prof_insn(pc, cc, tot);

    for (int i = 0; i < 3; i++) {
        if (__builtin_expect(XE.cycles >= ccomp_at[i], 0)) {
            X.intpend |= 1u << (i == 0 ? 6 : i == 1 ? 15 : 16);
            ccomp_at[i] += 0x100000000ull;
        }
    }
}

static void exec_insn(uint32_t pc, const uint8_t *p)
{
    uint32_t insn = p[0] | (p[1] << 8) | ((uint32_t)p[2] << 16);
    uint32_t op0 = insn & 15;
    uint32_t t = (insn >> 4) & 15, s = (insn >> 8) & 15, r = (insn >> 12) & 15;
    uint32_t npc, mc = 0;
    int seq = 1;                    // 1: next pc is sequential (zero-overhead loop may jump back)

    if (XE.trace && XE.trace_left) {
        XE.trace_left--;
        fprintf(stderr, "%10llu %08x %06x a0=%08x a1=%08x a2=%08x a3=%08x wb=%u ws=%04x\n", (unsigned long long)XE.cycles, pc,
                op0 >= 8 ? insn & 0xFFFF : insn, A(0), A(1), A(2), A(3), X.wb, X.ws);
    }

    if (op0 >= 8) {                 // 16-bit code density instructions
        npc = pc + 2;
        switch (op0) {
        case 8:  WC(MAX2(s, t)); SRC(s); A(t) = ld(A(s) + (r << 2), 4, pc, &mc); DST(t, mc + X32C.load_lat); break;   // L32I.N
        case 9:  WC(MAX2(s, t)); SRC(s); SRC(t); st(A(s) + (r << 2), A(t), 4, pc); break;                              // S32I.N
        case 10: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = A(s) + A(t); break;                                           // ADD.N
        case 11: WC(MAX2(r, s)); SRC(s); A(r) = A(s) + (t ? t : (uint32_t)-1); break;                                    // ADDI.N
        case 12:
            WC(s);
            if (!(t & 8)) {                                                                                               // MOVI.N
                int32_t imm = (int32_t)(((t & 7) << 4) | r);
                if ((imm & 0x60) == 0x60) imm -= 128;
                A(s) = (uint32_t)imm;
            } else {                                                                                                      // BEQZ.N / BNEZ.N
                SRC(s);
                uint32_t imm6 = ((t & 3) << 4) | r;
                int take = (t & 4) ? (A(s) != 0) : (A(s) == 0);
                if (take) TAKEN(pc + 4 + imm6);
            }
            break;
        case 13:
            if (r == 0) { WC(MAX2(s, t)); SRC(s); A(t) = A(s); break; }                                                   // MOV.N
            if (r == 15) {
                switch (t) {
                case 0: SRC(0); npc = A(0); seq = 0; cc[X32_C_BRANCH] += X32C.jumpx; if (x32_prof_on) x32_prof_ret(npc); break;   // RET.N
                case 1: goto retw;                                                                                        // RETW.N
                case 2: X.debugcause = 1u << 4; X.epc[6] = pc + 2; X.eps[6] = X.ps;                                       // BREAK.N
                        X.ps = (X.ps & ~X32_PS_INTLEVEL) | 6 | X32_PS_EXCM; npc = X.vecbase + 0x280; seq = 0; break;
                case 3: break;                                                                                            // NOP.N
                default: ILLEGAL();                                                                                       // ILL.N
                }
                break;
            }
            ILLEGAL();
        default: ILLEGAL();
        }
        goto commit;
    }

    npc = pc + 3;
    uint32_t op1 = (insn >> 16) & 15, op2 = (insn >> 20) & 15;
    switch (op0) {
    case 0:  // QRST
        switch (op1) {
        case 0:  // RST0
            switch (op2) {
            case 0:  // ST0
                switch (r) {
                case 0: {  // SNM0
                    uint32_t m = (insn >> 6) & 3, n = (insn >> 4) & 3;
                    if (m == 2 && n == 0) { SRC(0); npc = A(0); seq = 0; cc[X32_C_BRANCH] += X32C.jumpx; if (x32_prof_on) x32_prof_ret(npc); break; }  // RET
                    if (m == 2 && n == 1) goto retw;                                                                     // RETW
                    if (m == 2 && n == 2) { WC(s); SRC(s); npc = A(s); seq = 0; cc[X32_C_BRANCH] += X32C.jumpx; break; }   // JX
                    if (m == 3) {                                                                                         // CALLX0/4/8/12
                        WC(MAX2(s, n * 4)); SRC(s);
                        uint32_t tg = A(s);
                        do_call(pc, tg, n);
                        npc = tg; seq = 0; cc[X32_C_BRANCH] += X32C.callx;
                        break;
                    }
                    ILLEGAL();
                }
                case 1: {  // MOVSP
                    WC(MAX2(s, t)); SRC(s);
                    uint32_t live = 0;
                    for (int k = 1; k <= 3; k++) live |= (X.ws >> ((X.wb - k) & 15)) & 1;
                    if (!live) { x32_exception(X32_EXC_ALLOCA, 0, pc); goto done; }
                    A(t) = A(s);
                    break;
                }
                case 2: break;                     // ISYNC RSYNC ESYNC DSYNC EXCW MEMW EXTW NOP: MEMW drains below
                case 3:  // RFEI
                    if (t == 0) {
                        switch (s) {
                        case 0: X.ps &= ~X32_PS_EXCM; npc = X.epc[1]; break;                                             // RFE
                        case 2: npc = X.depc; break;                                                                      // RFDE
                        case 4: X.ws &= ~(1u << X.wb); X.wb = (X.ps & X32_PS_OWB) >> X32_PS_OWB_SH; X.ps &= ~X32_PS_EXCM; npc = X.epc[1]; break; // RFWO
                        case 5: X.ws |= 1u << X.wb; X.wb = (X.ps & X32_PS_OWB) >> X32_PS_OWB_SH; X.ps &= ~X32_PS_EXCM; npc = X.epc[1]; break;  // RFWU
                        default: ILLEGAL();
                        }
                        seq = 0; cc[X32_C_BRANCH] += X32C.rfe;
                        if (x32_prof_on) x32_prof_exc_ret();
                        break;
                    }
                    if (t == 1 && s >= 1 && s <= 7) { X.ps = X.eps[s]; npc = X.epc[s]; seq = 0; cc[X32_C_BRANCH] += X32C.rfe; if (x32_prof_on) x32_prof_exc_ret(); break; } // RFI
                    ILLEGAL();
                case 4:  // BREAK
                    X.debugcause = 1u << 3; X.epc[6] = pc + 3; X.eps[6] = X.ps;
                    X.ps = (X.ps & ~X32_PS_INTLEVEL) | 6 | X32_PS_EXCM; npc = X.vecbase + 0x280; seq = 0;
                    break;
                case 5:  // SYSCALL / SIMCALL
                    if (s == 0) { x32_exception(X32_EXC_SYSCALL, 0, pc); goto done; }
                    break;
                case 6:  { WC(t); uint32_t old = X.ps; X.ps = (X.ps & ~X32_PS_INTLEVEL) | s; A(t) = old; cc[X32_C_INTERLOCK] += X32C.rsil_extra; break; }   // RSIL
                case 7:  X.ps = (X.ps & ~X32_PS_INTLEVEL) | s; X.waiting = 1; break;                                   // WAITI
                case 8: case 9: case 10: case 11: {                                                                       // ANY4 ALL4 ANY8 ALL8
                    BSRC();
                    uint32_t w = r < 10 ? 4 : 8, msk = ((1u << w) - 1) << s, b = X.br & msk;
                    int v = (r & 1) ? b == msk : b != 0;
                    X.br = (X.br & ~(1u << t)) | ((uint32_t)v << t);
                    break;
                }
                default: ILLEGAL();
                }
                if (r == 2 && t == 12) { uint32_t w = x32_drain(); cc[X32_C_PERIPH] += w ? w : X32C.memw_extra; }   // MEMW
                break;
            case 1: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = A(s) & A(t); break;                                       // AND
            case 2: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = A(s) | A(t); break;                                       // OR
            case 3: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = A(s) ^ A(t); break;                                       // XOR
            case 4:  // ST1
                switch (r) {
                case 0: WC(s); SRC(s); X.sar = A(s) & 31; break;                       // SSR
                case 1: WC(s); SRC(s); X.sar = 32 - (A(s) & 31); break;                // SSL
                case 2: WC(s); SRC(s); X.sar = (A(s) & 3) * 8; break;                  // SSA8L
                case 3: WC(s); SRC(s); X.sar = 32 - (A(s) & 3) * 8; break;             // SSA8B
                case 4: X.sar = s | ((t & 1) << 4); break;                             // SSAI
                case 6: WC(MAX2(s, t)); SRC(s); A(t) = x32_peri_read(A(s), pc); break; // RER
                case 7: WC(MAX2(s, t)); SRC(s); SRC(t); x32_peri_write(A(s), A(t), pc); break;  // WER
                case 8: X.wb = (X.wb + sext(t, 4)) & 15; break;                       // ROTW
                case 14: WC(MAX2(s, t)); SRC(s); A(t) = nsa(A(s)); break;              // NSA
                case 15: WC(MAX2(s, t)); SRC(s); A(t) = nsau(A(s)); break;             // NSAU
                default: ILLEGAL();
                }
                break;
            case 5: break;                                                              // TLB ops: no MMU modelled
            case 6:  // RT0
                WC(MAX2(r, t)); SRC(t);
                if (s == 0) { A(r) = 0u - A(t); break; }                                // NEG
                if (s == 1) { int32_t v = (int32_t)A(t); A(r) = v < 0 ? 0u - A(t) : A(t); break; }   // ABS
                ILLEGAL();
            case 8:  WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = A(s) + A(t); break;                      // ADD
            case 9:  WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (A(s) << 1) + A(t); break;               // ADDX2
            case 10: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (A(s) << 2) + A(t); break;               // ADDX4
            case 11: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (A(s) << 3) + A(t); break;               // ADDX8
            case 12: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = A(s) - A(t); break;                      // SUB
            case 13: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (A(s) << 1) - A(t); break;               // SUBX2
            case 14: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (A(s) << 2) - A(t); break;               // SUBX4
            case 15: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (A(s) << 3) - A(t); break;               // SUBX8
            default: ILLEGAL();
            }
            break;
        case 1:  // RST1
            switch (op2) {
            case 0: case 1: { WC(MAX2(r, s)); SRC(s); uint32_t sh = 32 - (((op2 & 1) << 4) | t); A(r) = sh >= 32 ? 0 : A(s) << sh; break; }   // SLLI
            case 2: case 3: WC(MAX2(r, t)); SRC(t); A(r) = (uint32_t)((int32_t)A(t) >> (((op2 & 1) << 4) | s)); break;   // SRAI
            case 4:  WC(MAX2(r, t)); SRC(t); A(r) = A(t) >> s; break;                                                     // SRLI
            case 6: { WC(t); SRC(t); int sr = (int)((r << 4) | s); uint32_t tmp = A(t); A(t) = rsr(sr); wsr(sr, tmp); break; }   // XSR
            case 8:  WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (uint32_t)((((uint64_t)A(s) << 32) | A(t)) >> (X.sar & 63)); break;   // SRC
            case 9:  WC(MAX2(r, t)); SRC(t); A(r) = (uint32_t)((uint64_t)A(t) >> (X.sar & 63)); break;                    // SRL
            case 10: WC(MAX2(r, s)); SRC(s); A(r) = (uint32_t)((uint64_t)A(s) << ((32 - X.sar) & 63)); break;             // SLL
            case 11: WC(MAX2(r, t)); SRC(t); A(r) = (uint32_t)((int64_t)(int32_t)A(t) >> (X.sar & 63)); break;            // SRA
            case 12: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (A(s) & 0xFFFF) * (A(t) & 0xFFFF); DST(r, X32C.mul_lat); break;   // MUL16U
            case 13: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (uint32_t)((int32_t)(int16_t)A(s) * (int32_t)(int16_t)A(t)); DST(r, X32C.mul_lat); break;   // MUL16S
            case 15: break;                                                                                               // LICT/SICT etc.: not modelled
            default: ILLEGAL();
            }
            break;
        case 2:  // RST2
            switch (op2) {
            case 0: case 1: case 2: case 3: case 4: {                                   // ANDB ANDBC ORB ORBC XORB
                BSRC();
                uint32_t bs = (X.br >> s) & 1, bt = (X.br >> t) & 1, v;
                v = op2 == 0 ? (bs & bt) : op2 == 1 ? (bs & !bt) : op2 == 2 ? (bs | bt) : op2 == 3 ? (bs | !bt) : (bs ^ bt);
                X.br = (X.br & ~(1u << r)) | (v << r);
                break;
            }
            case 8:  WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = A(s) * A(t); DST(r, X32C.mul_lat); break;                        // MULL
            case 10: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (uint32_t)(((uint64_t)A(s) * A(t)) >> 32); DST(r, X32C.mulh_lat); break;   // MULUH
            case 11: WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (uint32_t)(((int64_t)(int32_t)A(s) * (int32_t)A(t)) >> 32); DST(r, X32C.mulh_lat); break;   // MULSH
            case 12: case 13: case 14: case 15:
                WC(MAX3(r, s, t)); SRC(s); SRC(t);
                if (A(t) == 0) { x32_exception(X32_EXC_DIV0, 0, pc); goto done; }
                cc[X32_C_DIV] += X32C.div_cycles > 1 ? X32C.div_cycles - 1 : 0;
                if (op2 == 12) A(r) = A(s) / A(t);
                else if (op2 == 14) A(r) = A(s) % A(t);
                else {
                    int32_t a = (int32_t)A(s), b = (int32_t)A(t);
                    if (a == INT32_MIN && b == -1) A(r) = op2 == 13 ? (uint32_t)a : 0;
                    else A(r) = (uint32_t)(op2 == 13 ? a / b : a % b);
                }
                break;
            default: ILLEGAL();
            }
            break;
        case 3:  // RST3
            switch (op2) {
            case 0: WC(t); { int sr_ = (int)((r << 4) | s); if ((sr_ == 16 || sr_ == 17) && XE.accrdy > x32_now) { cc[X32_C_INTERLOCK] += (uint32_t)(XE.accrdy - x32_now); x32_now = XE.accrdy; } A(t) = rsr(sr_); } break;                                                   // RSR
            case 1: WC(t); SRC(t); wsr((int)((r << 4) | s), A(t)); break;                                            // WSR
            case 2: WC(MAX2(r, s)); SRC(s); A(r) = sext(A(s), (int)t + 8); break;                                    // SEXT
            case 3: {                                                                                                  // CLAMPS
                WC(MAX2(r, s)); SRC(s);
                int32_t v = (int32_t)A(s), hi = (1 << (t + 7)) - 1, lo = -(1 << (t + 7));
                A(r) = (uint32_t)(v > hi ? hi : v < lo ? lo : v);
                break;
            }
            case 4:  WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (int32_t)A(s) < (int32_t)A(t) ? A(s) : A(t); break;   // MIN
            case 5:  WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = (int32_t)A(s) > (int32_t)A(t) ? A(s) : A(t); break;   // MAX
            case 6:  WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = A(s) < A(t) ? A(s) : A(t); break;                     // MINU
            case 7:  WC(MAX3(r, s, t)); SRC(s); SRC(t); A(r) = A(s) > A(t) ? A(s) : A(t); break;                     // MAXU
            case 8:  WC(MAX3(r, s, t)); SRC(s); SRC(t); SRC(r); if (A(t) == 0) A(r) = A(s); break;                   // MOVEQZ
            case 9:  WC(MAX3(r, s, t)); SRC(s); SRC(t); SRC(r); if (A(t) != 0) A(r) = A(s); break;                   // MOVNEZ
            case 10: WC(MAX3(r, s, t)); SRC(s); SRC(t); SRC(r); if ((int32_t)A(t) < 0) A(r) = A(s); break;           // MOVLTZ
            case 11: WC(MAX3(r, s, t)); SRC(s); SRC(t); SRC(r); if ((int32_t)A(t) >= 0) A(r) = A(s); break;          // MOVGEZ
            case 12: WC(MAX2(r, s)); SRC(s); BSRC(); if (!((X.br >> t) & 1)) A(r) = A(s); break;                     // MOVF
            case 13: WC(MAX2(r, s)); SRC(s); BSRC(); if ((X.br >> t) & 1) A(r) = A(s); break;                        // MOVT
            case 14: {                                                                                                 // RUR
                WC(r);
                uint32_t ur = (s << 4) | t;
                if (ur == 231) A(r) = X.threadptr;
                else if (ur == 232) { FPCHK(); A(r) = X.fcr; }
                else if (ur == 233) { FPCHK(); A(r) = X.fsr; }
                else A(r) = 0;
                break;
            }
            case 15: {                                                                                                 // WUR
                WC(t); SRC(t);
                uint32_t ur = (r << 4) | s;
                if (ur == 231) X.threadptr = A(t);
                else if (ur == 232) { FPCHK(); X.fcr = A(t) & 0xFFFFF07Fu; }
                else if (ur == 233) { FPCHK(); X.fsr = A(t) & 0xF80u; }
                break;
            }
            default: ILLEGAL();
            }
            break;
        case 4: case 5: {                                                               // EXTUI
            WC(MAX2(r, t)); SRC(t);
            uint32_t sh = ((op1 & 1) << 4) | s, bits = op2 + 1;
            A(r) = (A(t) >> sh) & (bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1));
            break;
        }
        case 8: {                                                                       // LSCX: LSX LSXP SSX SSXP
            FPCHK(); WC(MAX2(s, t)); SRC(s); SRC(t);
            uint32_t ad = A(s) + A(t);
            uint32_t ea = (op2 & 1) ? A(s) + A(t) : ad;
            if (op2 == 0 || op2 == 1) { X.fr[r] = ld(ea, 4, pc, &mc); FDST(r, mc + X32C.fp_load_lat); }
            else if (op2 == 4 || op2 == 5) { FSRC(r); st(ea, X.fr[r], 4, pc); }
            else ILLEGAL();
            if (op2 & 1) A(s) = ad;
            break;
        }
        case 9:  // LSC4: L32E S32E S32NB
            if (op2 == 0) { SRC(s); A(t) = ld(A(s) + ((r << 2) - 64), 4, pc, &mc); DST(t, mc + X32C.load_lat); break; }   // L32E
            if (op2 == 4) { SRC(s); SRC(t); st(A(s) + ((r << 2) - 64), A(t), 4, pc); break; }                            // S32E
            if (op2 == 5) { WC(MAX2(s, t)); SRC(s); SRC(t); st(A(s) + (r << 2), A(t), 4, pc); uint32_t w = x32_drain(); cc[X32_C_PERIPH] += w; break; }  // S32NB
            ILLEGAL();
        case 10: {  // FP0
            FPCHK();
            float fs = f_(X.fr[s]), ft = f_(X.fr[t]), fr = f_(X.fr[r]);
            switch (op2) {
            case 0: FSRC(s); FSRC(t); X.fr[r] = b_(fs + ft); FDST(r, X32C.fp_lat); break;                    // ADD.S
            case 1: FSRC(s); FSRC(t); X.fr[r] = b_(fs - ft); FDST(r, X32C.fp_lat); break;                    // SUB.S
            case 2: FSRC(s); FSRC(t); X.fr[r] = b_(fs * ft); FDST(r, X32C.fp_lat); break;                    // MUL.S
            case 4: FSRC(s); FSRC(t); FSRC(r); X.fr[r] = b_(fmaf(fs, ft, fr)); FDST(r, X32C.fp_lat); break;  // MADD.S
            case 5: FSRC(s); FSRC(t); FSRC(r); X.fr[r] = b_(fmaf(fs != fs ? fs : -fs, ft, fr)); FDST(r, X32C.fp_lat); break; // MSUB.S
            case 6: FSRC(s); FSRC(t); FSRC(r); X.fr[r] = b_(fmaf(fs, ft, fr)); FDST(r, X32C.fp_div_lat); break;   // MADDN.S
            case 7:                                                                                           // DIVN.S
                FSRC(s); FSRC(t); FSRC(r);
                if (fpseq.kind == 1) X.fr[r] = b_(fpseq.a / fpseq.b);
                else if (fpseq.kind == 2) X.fr[r] = b_(sqrtf(fpseq.a));
                else X.fr[r] = b_(fmaf(fs, ft, fr));
                fpseq.kind = 0;
                FDST(r, X32C.fp_div_lat);
                break;
            case 8: case 9: case 10: case 11: case 14: {                                                       // ROUND TRUNC FLOOR CEIL UTRUNC .S
                WC(r); FSRC(s);
                float v = ldexpf(fs, (int)t);
                int mode = op2 == 8 ? 0 : op2 == 9 || op2 == 14 ? 1 : op2 == 10 ? 2 : 3;
                A(r) = f2i(v, mode, op2 == 14);
                DST(r, X32C.fp_lat);
                break;
            }
            case 12: WC(s); SRC(s); X.fr[r] = b_(ldexpf((float)(int32_t)A(s), -(int)t)); FDST(r, X32C.fp_lat); break;   // FLOAT.S
            case 13: WC(s); SRC(s); X.fr[r] = b_(ldexpf((float)A(s), -(int)t)); FDST(r, X32C.fp_lat); break;            // UFLOAT.S
            case 15:  // FP1OP
                switch (t) {
                case 0: FSRC(s); X.fr[r] = X.fr[s]; break;                                    // MOV.S
                case 1: FSRC(s); X.fr[r] = X.fr[s] & 0x7FFFFFFFu; break;                      // ABS.S
                case 3: {                                                                     // CONST.S (values inferred)
                    static const float k[16] = { 0.0f, 1.0f, 2.0f, 0.5f };
                    X.fr[r] = b_(k[s]);
                    break;
                }
                case 4: WC(r); FSRC(s); A(r) = X.fr[s]; break;                                // RFR
                case 5: WC(s); SRC(s); X.fr[r] = A(s); break;                                 // WFR
                case 6: FSRC(s); X.fr[r] = X.fr[s] ^ 0x80000000u; break;                      // NEG.S
                case 7: case 8: FSRC(s); X.fr[r] = b_(1.0f / -fnorm01(fs)); FDST(r, X32C.fp_div_lat); break;   // DIV0.S RECIP0.S
                case 9: case 10: FSRC(s); X.fr[r] = b_(1.0f / sqrtf(-fnorm01(fs))); FDST(r, X32C.fp_div_lat); break;   // SQRT0.S RSQRT0.S
                case 11: FSRC(s); X.fr[r] = b_(fnorm01(fs)); FDST(r, X32C.fp_div_lat); break; // NEXP01.S
                case 12: FSRC(s); fpseq.kind = 2; fpseq.a = fs; X.fr[r] = b_(1.0f); break;    // MKSADJ.S
                case 13: FSRC(s); FSRC(r); fpseq.kind = 1; fpseq.a = fs; fpseq.b = fr; X.fr[r] = b_(1.0f); break;   // MKDADJ.S
                case 14: case 15: FSRC(s); FSRC(r); break;                                    // ADDEXP.S ADDEXPM.S
                default: ILLEGAL();
                }
                break;
            default: ILLEGAL();
            }
            break;
        }
        case 11: {  // FP1
            FPCHK();
            float fs = f_(X.fr[s]), ft = f_(X.fr[t]);
            int un = fs != fs || ft != ft;
            if (op2 >= 1 && op2 <= 7) {
                FSRC(s); FSRC(t);
                int v = op2 == 1 ? un : op2 == 2 ? (!un && fs == ft) : op2 == 3 ? (un || fs == ft) : op2 == 4 ? (!un && fs < ft)
                      : op2 == 5 ? (un || fs < ft) : op2 == 6 ? (!un && fs <= ft) : (un || fs <= ft);
                X.br = (X.br & ~(1u << r)) | ((uint32_t)v << r);
                XE.brdy = x32_now + X32C.fp_lat;
                break;
            }
            switch (op2) {
            case 8:  WC(t); SRC(t); FSRC(s); if (A(t) == 0) X.fr[r] = X.fr[s]; break;               // MOVEQZ.S
            case 9:  WC(t); SRC(t); FSRC(s); if (A(t) != 0) X.fr[r] = X.fr[s]; break;               // MOVNEZ.S
            case 10: WC(t); SRC(t); FSRC(s); if ((int32_t)A(t) < 0) X.fr[r] = X.fr[s]; break;       // MOVLTZ.S
            case 11: WC(t); SRC(t); FSRC(s); if ((int32_t)A(t) >= 0) X.fr[r] = X.fr[s]; break;      // MOVGEZ.S
            case 12: BSRC(); FSRC(s); if (!((X.br >> t) & 1)) X.fr[r] = X.fr[s]; break;              // MOVF.S
            case 13: BSRC(); FSRC(s); if ((X.br >> t) & 1) X.fr[r] = X.fr[s]; break;                 // MOVT.S
            default: ILLEGAL();
            }
            break;
        }
        default: ILLEGAL();
        }
        break;

    case 1: {                                                                           // L32R
        WC(t);
        uint32_t off = (0xFFFF0000u | (insn >> 8)) << 2;
        uint32_t base = (X.litbase & 1) ? (X.litbase & 0xFFFFF000u) : ((pc + 3) & ~3u);
        uint32_t la = base + off;
        // A literal in IRAM comes over the instruction bus with the fetch itself: the board measures l32r from IRAM at the
        // plain load cost, while a data load (l32i) from IRAM costs several cycles more (iram_load).
        if (la - X32_SRAM0_BASE < X32_SRAM0_SIZE || la - X32_SRAM1_IBASE < X32_SRAM1_SIZE) { uint32_t ign = 0; A(t) = x32_load(la, 4, pc, &ign); mc = 0; }
        else A(t) = ld(la, 4, pc, &mc);
        DST(t, mc + X32C.load_lat);
        break;
    }

    case 2: {  // LSAI
        uint32_t imm8 = insn >> 16;
        switch (r) {
        case 0:  WC(MAX2(s, t)); SRC(s); A(t) = ld(A(s) + imm8, 1, pc, &mc); DST(t, mc + X32C.load_lat); break;          // L8UI
        case 1:  WC(MAX2(s, t)); SRC(s); A(t) = ld(A(s) + (imm8 << 1), 2, pc, &mc); DST(t, mc + X32C.load_lat); break;   // L16UI
        case 2:  WC(MAX2(s, t)); SRC(s); A(t) = ld(A(s) + (imm8 << 2), 4, pc, &mc); DST(t, mc + X32C.load_lat); break;   // L32I
        case 4:  WC(MAX2(s, t)); SRC(s); SRC(t); st(A(s) + imm8, A(t), 1, pc); break;                                    // S8I
        case 5:  WC(MAX2(s, t)); SRC(s); SRC(t); st(A(s) + (imm8 << 1), A(t), 2, pc); break;                             // S16I
        case 6:  WC(MAX2(s, t)); SRC(s); SRC(t); st(A(s) + (imm8 << 2), A(t), 4, pc); break;                             // S32I
        case 7:  break;                                                                                                   // cache ops
        case 9:  WC(MAX2(s, t)); SRC(s); A(t) = sext(ld(A(s) + (imm8 << 1), 2, pc, &mc), 16); DST(t, mc + X32C.load_lat); break;   // L16SI
        case 10: WC(t); A(t) = sext((s << 8) | imm8, 12); break;                                                         // MOVI
        case 11: WC(MAX2(s, t)); SRC(s); A(t) = ld(A(s) + (imm8 << 2), 4, pc, &mc); DST(t, mc + X32C.load_lat); break;   // L32AI
        case 12: WC(MAX2(s, t)); SRC(s); A(t) = A(s) + sext(imm8, 8); break;                                             // ADDI
        case 13: WC(MAX2(s, t)); SRC(s); A(t) = A(s) + (sext(imm8, 8) << 8); break;                                      // ADDMI
        case 14: {                                                                                                        // S32C1I
            WC(MAX2(s, t)); SRC(s); SRC(t);
            uint32_t ad = A(s) + (imm8 << 2), old = ld(ad, 4, pc, &mc);
            if (old == X.scompare1) st(ad, A(t), 4, pc);
            A(t) = old;
            cc[X32_C_ISSUE] += X32C.s32c1i;
            DST(t, mc + X32C.load_lat);
            break;
        }
        case 15: WC(MAX2(s, t)); SRC(s); SRC(t); st(A(s) + (imm8 << 2), A(t), 4, pc); break;                             // S32RI
        default: ILLEGAL();
        }
        break;
    }

    case 3: {  // LSCI: LSI SSI LSIP SSIP
        FPCHK(); WC(s); SRC(s);
        uint32_t off = (insn >> 16) << 2;
        uint32_t ea = (r & 8) ? A(s) : A(s) + off;
        if (r == 0 || r == 8) { X.fr[t] = ld(ea, 4, pc, &mc); FDST(t, mc + X32C.fp_load_lat); }
        else if (r == 4 || r == 12) { FSRC(t); st(ea, X.fr[t], 4, pc); }
        else ILLEGAL();
        if (r & 8) A(s) = A(s) + off;
        break;
    }

    case 5: {  // CALLN
        uint32_t n = (insn >> 4) & 3;
        WC(n * 4);
        uint32_t off = sext(insn >> 6, 18);
        uint32_t tg = (pc & ~3u) + (off << 2) + 4;
        do_call(pc, tg, n);
        npc = tg; seq = 0; cc[X32_C_BRANCH] += X32C.call;
        break;
    }

    case 6: {  // SI
        uint32_t n = (insn >> 4) & 3, m = (insn >> 6) & 3;
        switch (n) {
        case 0: npc = pc + 4 + sext(insn >> 6, 18); seq = 0; cc[X32_C_BRANCH] += X32C.jump; break;   // J
        case 1: {                                                                                     // BZ
            WC(s); SRC(s);
            int32_t v = (int32_t)A(s);
            int take = m == 0 ? v == 0 : m == 1 ? v != 0 : m == 2 ? v < 0 : v >= 0;
            if (take) TAKEN(pc + 4 + sext(insn >> 12, 12));
            break;
        }
        case 2: {                                                                                     // BI0
            WC(s); SRC(s);
            int32_t v = (int32_t)A(s), c = B4CONST[r];
            int take = m == 0 ? v == c : m == 1 ? v != c : m == 2 ? v < c : v >= c;
            if (take) TAKEN(pc + 4 + sext(insn >> 16, 8));
            break;
        }
        case 3:                                                                                       // BI1
            if (m == 0) {                                                                             // ENTRY
                if (s > 3 || (X.ps & (X32_PS_WOE | X32_PS_EXCM)) != X32_PS_WOE) ILLEGAL();
                uint32_t callinc = (X.ps & X32_PS_CALLINC) >> X32_PS_CALLINC_SH;
                uint32_t ws_sh = ((X.ws | (X.ws << 16)) >> (X.wb + 1)) & 0xFFFF;
                if (ws_sh & ((1u << callinc) - 1)) { window_overflow(pc, ws_sh); goto done; }
                SRC(s);
                uint32_t v = A(s) - ((insn >> 12) << 3);
                X.ar[((X.wb + callinc) * 4 + s) & 63] = v;
                X.wb = (X.wb + callinc) & 15;
                X.ws |= 1u << X.wb;
                cc[X32_C_ISSUE] += X32C.entry;
                break;
            }
            if (m == 1) {
                if (r == 0 || r == 1) {                                                               // BF / BT
                    BSRC();
                    int b = (X.br >> s) & 1;
                    if (b == (int)r) TAKEN(pc + 4 + sext(insn >> 16, 8));
                    break;
                }
                if (r >= 8 && r <= 10) {                                                              // LOOP LOOPNEZ LOOPGTZ
                    WC(s); SRC(s);
                    uint32_t as = A(s);
                    X.lcount = as - 1;
                    X.lbeg = pc + 3;
                    X.lend = pc + 4 + (insn >> 16);
                    cc[X32_C_ISSUE] += X32C.loop_insn;
                    if ((r == 9 && as == 0) || (r == 10 && (int32_t)as <= 0)) TAKEN(X.lend);
                    break;
                }
                ILLEGAL();
            }
            if (m == 2) { WC(s); SRC(s); if (A(s) < B4CONSTU[r]) TAKEN(pc + 4 + sext(insn >> 16, 8)); break; }   // BLTUI
            WC(s); SRC(s); if (A(s) >= B4CONSTU[r]) TAKEN(pc + 4 + sext(insn >> 16, 8));                            // BGEUI
            break;
        }
        break;
    }

    case 7: {  // B (RRI8)
        WC(MAX2(s, t)); SRC(s); SRC(t);
        uint32_t as = A(s), at = A(t);
        int take;
        switch (r) {
        case 0:  take = (as & at) == 0; break;                                 // BNONE
        case 1:  take = as == at; break;                                       // BEQ
        case 2:  take = (int32_t)as < (int32_t)at; break;                      // BLT
        case 3:  take = as < at; break;                                        // BLTU
        case 4:  take = (~as & at) == 0; break;                                // BALL
        case 5:  take = !((as >> (at & 31)) & 1); break;                       // BBC
        case 6: case 7: take = !((as >> (((r & 1) << 4) | t)) & 1); break;     // BBCI
        case 8:  take = (as & at) != 0; break;                                 // BANY
        case 9:  take = as != at; break;                                       // BNE
        case 10: take = (int32_t)as >= (int32_t)at; break;                     // BGE
        case 11: take = as >= at; break;                                       // BGEU
        case 12: take = (~as & at) != 0; break;                                // BNALL
        case 13: take = (as >> (at & 31)) & 1; break;                          // BBS
        default: take = (as >> (((r & 1) << 4) | t)) & 1; break;               // BBSI
        }
        if (take) TAKEN(pc + 4 + sext(insn >> 16, 8));
        break;
    }

    case 4: {  // MAC16 (op2 = form, op1 = type and half select; verified against QEMU's esp32 core by tests/esp32/difftest)
        uint32_t o1 = (insn >> 16) & 15, o2 = (insn >> 20) & 15;
        if (o1 == 0 && (o2 == 8 || o2 == 9)) {                                          // LDINC / LDDEC mw, as
            WC(s); SRC(s);
            uint32_t ad = A(s) + (o2 == 9 ? -4u : 4u);       // pre-update, as the reference core does
            X.m[r & 3] = ld(ad, 4, pc, &mc);
            A(s) = ad;
            break;
        }
        int kind = (int)(o1 >> 2), ldf = (kind == 2 && (o2 == 0 || o2 == 1 || o2 == 4 || o2 == 5));
        int a_first = ldf ? 0 : (int)(o2 & 1), a_second = (int)((o2 >> 2) & 1);
        if (!ldf && o2 != 7 && o2 != 3 && o2 != 6 && o2 != 2) ILLEGAL();
        if (kind == 0 && o2 != 7) ILLEGAL();                                             // UMUL exists only as .AA
        if (a_first || a_second) WC(MAX2(a_first ? s : 0, a_second ? t : 0));
        uint32_t x1, x2;
        if (a_first) { SRC(s); x1 = A(s); } else x1 = X.m[(r >> 2) & 1];
        if (a_second) { SRC(t); x2 = A(t); } else x2 = X.m[2 + ((t >> 2) & 1)];
        if (ldf) { WC(s); SRC(s); if (a_second) {} }
        if (o1 & 1) x1 >>= 16; else x1 &= 0xFFFF;
        if (o1 & 2) x2 >>= 16; else x2 &= 0xFFFF;
        int64_t prod = kind == 0 ? (int64_t)((uint64_t)x1 * x2) : (int64_t)((int32_t)(int16_t)x1 * (int32_t)(int16_t)x2);
        int64_t accv = (int64_t)((((uint64_t)X.acc_hi << 32) | X.acc_lo) << 24) >> 24;
        accv = kind <= 1 ? prod : kind == 2 ? accv + prod : accv - prod;
        X.acc_lo = (uint32_t)accv; X.acc_hi = (uint32_t)(accv >> 32) & 0xFF;
        XE.accrdy = x32_now + X32C.mul_lat;
        if (ldf) {                                                                       // load the next operand, update the pointer
            uint32_t ad = A(s) + ((o2 & 1) ? -4u : 4u);
            X.m[r & 3] = ld(ad, 4, pc, &mc);
            A(s) = ad;
        }
        break;
    }

    default: ILLEGAL();                                                        // reserved
    }
    goto commit;

retw: {
        SRC(0);
        uint32_t a0 = A(0), n = a0 >> 30;
        if (n == 0) ILLEGAL();
        uint32_t ret = (pc & 0xC0000000u) | (a0 & 0x3FFFFFFFu);
        uint32_t owb = X.wb;
        X.wb = (X.wb - n) & 15;
        cc[X32_C_BRANCH] += X32C.jumpx;
        seq = 0;
        if (X.ws & (1u << X.wb)) {
            X.ws &= ~(1u << owb);
            npc = ret;
            if (x32_prof_on) x32_prof_ret(ret);
        } else {
            X.ps = (X.ps & ~X32_PS_OWB) | (owb << X32_PS_OWB_SH) | X32_PS_EXCM;
            X.epc[1] = pc;
            npc = X.vecbase + (n == 1 ? 0x40 : n == 2 ? 0xC0 : 0x140);
            cc[X32_C_EXC] += X32C.exc_entry;
            if (x32_prof_on) x32_prof_exc(npc, pc);
        }
        goto commit;
    }

commit:
    // Zero-overhead loop: the sequential successor of the instruction ending at LEND goes back to LBEG.
    if (seq && npc == X.lend && X.lcount != 0 && !(X.ps & X32_PS_EXCM)) {
        X.lcount--;
        npc = X.lbeg;
        cc[X32_C_BRANCH] += X32C.loop_back;
    }
    X.pc = npc;
done: ;
}

void x32_run(uint64_t max_cycles)
{
    while (!XE.stop && XE.cycles < max_cycles) {
        if (__builtin_expect(XE.tick >= x32_dev_due, 0)) x32_dev_poll();
        if (__builtin_expect(X.waiting, 0)) {
            // WAITI: sleep until an enabled interrupt arrives. Only the CCOMPARE timers can wake us here.
            uint64_t wake = UINT64_MAX;
            for (int i = 0; i < 3; i++) {
                uint32_t bit = 1u << (i == 0 ? 6 : i == 1 ? 15 : 16);
                if ((X.intenable & bit) && ccomp_at[i] < wake) wake = ccomp_at[i];
            }
            if (X.intpend & X.intenable) { X.waiting = 0; continue; }
            if (wake == UINT64_MAX && XE.smp) {                           // the other core may raise an interrupt: sleep to the slice end
                if (max_cycles > XE.cycles) x32_add_cycles(max_cycles - XE.cycles, X32_C_ISSUE);
                break;
            }
            if (wake == UINT64_MAX) { x32_halt("WAITI with no interrupt that can wake the CPU"); break; }
            if (x32_dev_due != UINT64_MAX) { uint64_t dc = XE.cycles + (x32_dev_due > XE.tick ? (((x32_dev_due - XE.tick) << 16) + XE.tpc_fp - 1) / XE.tpc_fp : 0); if (dc < wake) wake = dc; }
            if (wake > max_cycles) wake = max_cycles;
            x32_add_cycles(wake - XE.cycles, X32_C_ISSUE);
            for (int i = 0; i < 3; i++) if (XE.cycles >= ccomp_at[i]) { X.intpend |= 1u << (i == 0 ? 6 : i == 1 ? 15 : 16); ccomp_at[i] += 0x100000000ull; }
            continue;
        }
        x32_step();
    }
}
