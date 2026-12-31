// difftest: runs instruction classes over pseudo-random operands and prints one hash per class, so the same
// image can be run on esp32emu and on a reference (QEMU's esp32 machine) and the output compared.
// Build: build.sh. Compare: tests/esp32/difftest/run.sh. With -DVERBOSE every result is printed.
#include <stdint.h>
extern int ets_printf(const char *fmt, ...);
typedef uint32_t u32;
#ifndef SEED
#define SEED 0x12345678u
#endif
static u32 rng = SEED;
static u32 rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
// operand mix: random, small, edge values
static u32 opnd(void)
{
    static const u32 e[] = { 0, 1, 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFF, 0x10000, 0x8000, 0xFFFF8000, 2, 31, 32 };
    u32 r = rnd();
    switch (r & 7) { case 0: return e[(r >> 8) % 12]; case 1: return (r >> 8) & 0xFF; case 2: return (u32)(int32_t)(int8_t)(r >> 8); default: return rnd(); }
}
static u32 h;
static inline void acc(u32 v) { h = (h ^ v) * 16777619u; }
static void begin(void) { h = 2166136261u; rng = SEED; }   // every class starts from the same operand stream
static void end(const char *n) { ets_printf("DT %s %08x\n", n, h); }
#ifdef VERBOSE
#define V(...) ets_printf(__VA_ARGS__)
#else
#define V(...) ((void)0)
#endif

#define BIN(name, ...) \
    static void t_##name(void) { begin(); for (int i = 0; i < 200; i++) { u32 a = opnd(), b = opnd(), r = 0; \
        __asm__ volatile(__VA_ARGS__ : "=a"(r) : "a"(a), "a"(b)); acc(r); V("DV " #name " %08x %08x -> %08x\n", a, b, r); } end(#name); }
BIN(add,    "add %0,%1,%2")
BIN(addx2,  "addx2 %0,%1,%2")
BIN(addx4,  "addx4 %0,%1,%2")
BIN(addx8,  "addx8 %0,%1,%2")
BIN(sub,    "sub %0,%1,%2")
BIN(subx2,  "subx2 %0,%1,%2")
BIN(subx4,  "subx4 %0,%1,%2")
BIN(subx8,  "subx8 %0,%1,%2")
BIN(and,    "and %0,%1,%2")
BIN(or,     "or %0,%1,%2")
BIN(xor,    "xor %0,%1,%2")
BIN(mull,   "mull %0,%1,%2")
BIN(muluh,  "muluh %0,%1,%2")
BIN(mulsh,  "mulsh %0,%1,%2")
BIN(mul16u, "mul16u %0,%1,%2")
BIN(mul16s, "mul16s %0,%1,%2")
BIN(min,    "min %0,%1,%2")
BIN(max,    "max %0,%1,%2")
BIN(minu,   "minu %0,%1,%2")
BIN(maxu,   "maxu %0,%1,%2")
BIN(src,    "ssr %2\n src %0,%1,%1")
BIN(sll,    "ssl %2\n sll %0,%1")
BIN(srl,    "ssr %2\n srl %0,%1")
BIN(sra,    "ssr %2\n sra %0,%1")
BIN(ssa8l,  "ssa8l %2\n src %0,%1,%1")
BIN(ssa8b,  "ssa8b %2\n src %0,%1,%1")
BIN(nsa,    "nsa %0,%1\n add %0,%0,%2")
BIN(nsau,   "nsau %0,%1\n add %0,%0,%2")
BIN(neg,    "neg %0,%1")
BIN(abs,    "abs %0,%1")
BIN(sext7,  "sext %0,%1,7")
BIN(sext15, "sext %0,%1,15")
BIN(clamps, "clamps %0,%1,11")
BIN(slli5,  "slli %0,%1,5")
BIN(slli31, "slli %0,%1,31")
BIN(srli7,  "srli %0,%1,7")
BIN(srai9,  "srai %0,%1,9")
BIN(srai25, "srai %0,%1,25")
BIN(extui,  "extui %0,%1,5,9")
BIN(extui2, "extui %0,%1,0,16")
BIN(moveqz, "mov %0,%2\n moveqz %0,%1,%2")
BIN(movnez, "mov %0,%2\n movnez %0,%1,%2")
BIN(movltz, "mov %0,%2\n movltz %0,%1,%2")
BIN(movgez, "mov %0,%2\n movgez %0,%1,%2")
BIN(quou,   "or %2,%2,%2\n movi a15,1\n moveqz %2,a15,%2\n quou %0,%1,%2")
BIN(quos,   "movi a15,1\n moveqz %2,a15,%2\n quos %0,%1,%2")
BIN(remu,   "movi a15,1\n moveqz %2,a15,%2\n remu %0,%1,%2")
BIN(rems,   "movi a15,1\n moveqz %2,a15,%2\n rems %0,%1,%2")

// MAC16: accumulators and the four M registers
#define MACINIT() u32 a = opnd(), b = opnd(), m0 = opnd(), m1 = opnd(), m2 = opnd(), m3 = opnd(), lo = opnd(), hi = opnd() & 0xFF
#define MACLOAD  "wsr.acclo %5\n wsr.acchi %6\n wsr.m0 %7\n wsr.m1 %8\n wsr.m2 %9\n wsr.m3 %10\n"
#define MACREAD  "\n rsr.acclo %0\n rsr.acchi %1\n"
#define MAC(name, insn) \
    static void t_##name(void) { begin(); for (int i = 0; i < 100; i++) { MACINIT(); u32 rl, rh; \
        __asm__ volatile(MACLOAD insn MACREAD : "=a"(rl), "=a"(rh) : "a"(a), "a"(b), "a"(lo), "a"(hi), "a"(m0), "a"(m1), "a"(m2), "a"(m3) ); \
        acc(rl); acc(rh); V("DV " #name " %08x %08x m %08x %08x %08x %08x acc %02x%08x -> %02x%08x\n", a, b, m0, m1, m2, m3, hi, lo, rh, rl); } end(#name); }
// operand numbering above: %0 rl %1 rh %2 a %3 b %4 lo %5 hi ... shifted: MACLOAD uses %4.. so redefine below
#undef MACLOAD
#define MACLOAD  "wsr.acclo %4\n wsr.acchi %5\n wsr.m0 %6\n wsr.m1 %7\n wsr.m2 %8\n wsr.m3 %9\n"
#define MACX(name, insn) MAC(name, insn)
#define FOURS(op, form, args) \
    MACX(op##_##form##_ll, #op "." #form ".ll " args) MACX(op##_##form##_hl, #op "." #form ".hl " args) \
    MACX(op##_##form##_lh, #op "." #form ".lh " args) MACX(op##_##form##_hh, #op "." #form ".hh " args)
FOURS(umul, aa, "%2,%3")
FOURS(mul,  aa, "%2,%3")
FOURS(mul,  ad, "%2,m2")
FOURS(mul,  da, "m1,%3")
FOURS(mul,  dd, "m1,m2")
FOURS(mula, aa, "%2,%3")
FOURS(mula, ad, "%2,m3")
FOURS(mula, da, "m0,%3")
FOURS(mula, dd, "m0,m3")
FOURS(muls, aa, "%2,%3")
FOURS(muls, ad, "%2,m2")
FOURS(muls, da, "m1,%3")
FOURS(muls, dd, "m1,m3")

static u32 scratch[8];
// MAC16 loads: LDINC/LDDEC and the MULA forms with a load. Each starts with the pointer at scratch[4]; the loaded M register
// (m2) and the pointer change go into the hash, so the address used and the order of load and update are checked.
#define LDT(name, insn) \
    static void t_##name(void) { begin(); for (int i = 0; i < 20; i++) { MACINIT(); for (int k = 0; k < 8; k++) scratch[k] = rnd() | 1; \
        u32 *p = &scratch[4], rl, rh, rp, mw; \
        __asm__ volatile(MACLOAD "mov a14,%11\n " insn "\n mov %2,a14\n rsr.m2 %3\n rsr.acclo %0\n rsr.acchi %1\n" \
                         : "=&a"(rl), "=&a"(rh), "=&a"(rp), "=&a"(mw) : "a"(lo), "a"(hi), "a"(m0), "a"(m1), "a"(m2), "a"(m3), "a"(b), "a"(p) : "a14"); \
        acc(rl); acc(rh); acc((u32)(rp - (u32)p)); acc(mw); \
        V("DV " #name " %08x %08x -> %08x %08x %d %08x s3-5 %08x %08x %08x\n", a, b, rl, rh, (int)(rp - (u32)p), mw, scratch[3], scratch[4], scratch[5]); } end(#name); }
LDT(ldinc,     "ldinc m2,a14")
LDT(lddec,     "lddec m2,a14")
LDT(mula_da_ll_ldinc, "mula.da.ll.ldinc m2,a14,m0,%10")
LDT(mula_da_hh_lddec, "mula.da.hh.lddec m2,a14,m1,%10")
LDT(mula_dd_ll_ldinc, "mula.dd.ll.ldinc m2,a14,m0,m3")
LDT(mula_dd_lh_lddec, "mula.dd.lh.lddec m2,a14,m1,m2")
LDT(mula_dd_hl_ldinc_self, "mula.dd.hl.ldinc m2,a14,m0,m2")


// ---- single-precision FPU: results as raw bits (NaN payloads and signs of zero included) ----
static u32 fopnd(void)
{
    static const u32 e[] = { 0, 0x80000000, 0x3F800000, 0xBF800000, 0x7F800000, 0xFF800000, 0x7FC00000, 0x7F800001, 0x00000001, 0x007FFFFF,
                             0x00800000, 0x7F7FFFFF, 0x40490FDB, 0x3F000000, 0x4B000000, 0xCB000000, 0x4F000000, 0xCF000000, 0x4F800000 };
    u32 r = rnd();
    switch (r & 7) { case 0: return e[(r >> 8) % 19]; case 1: return 0x3F000000u + ((r >> 8) & 0x7FFFFF) * 3 / 2; case 2: return (rnd() & 0x80000000u) | ((r >> 8) & 0x7FFFFFu) | 0x3F800000u; default: return rnd(); }
}
#define FENABLE() __asm__ volatile("movi a14,1\n wsr.cpenable a14\n rsync" ::: "a14")
#define FBIN(name, insn) \
    static void t_f##name(void) { FENABLE(); begin(); for (int i = 0; i < 150; i++) { u32 a = fopnd(), b = fopnd(), c = fopnd(), r; \
        __asm__ volatile("wfr f1,%1\n wfr f2,%2\n wfr f3,%3\n " insn "\n rfr %0,f3" : "=a"(r) : "a"(a), "a"(b), "a"(c)); acc(r); V("DV f" #name " %08x %08x %08x -> %08x\n", a, b, c, r); } end("f" #name); }
FBIN(add,  "add.s f3,f1,f2")
FBIN(sub,  "sub.s f3,f1,f2")
FBIN(mul,  "mul.s f3,f1,f2")
FBIN(madd, "madd.s f3,f1,f2")
FBIN(msub, "msub.s f3,f1,f2")
FBIN(neg,  "neg.s f3,f1")
FBIN(abs,  "abs.s f3,f1")
FBIN(mov,  "mov.s f3,f1")
#define FCVT(name, insn) \
    static void t_f##name(void) { FENABLE(); begin(); for (int i = 0; i < 150; i++) { u32 a = fopnd(), r; \
        __asm__ volatile("wfr f1,%1\n " insn "\n" : "=a"(r) : "a"(a)); acc(r); V("DV f" #name " %08x -> %08x\n", a, r); } end("f" #name); }
FCVT(round0, "round.s %0,f1,0")
FCVT(round5, "round.s %0,f1,5")
FCVT(trunc0, "trunc.s %0,f1,0")
FCVT(trunc3, "trunc.s %0,f1,3")
FCVT(floor0, "floor.s %0,f1,0")
FCVT(ceil0,  "ceil.s %0,f1,0")
FCVT(utrunc0, "utrunc.s %0,f1,0")
FCVT(utrunc4, "utrunc.s %0,f1,4")
#define FFROM(name, insn) \
    static void t_f##name(void) { FENABLE(); begin(); for (int i = 0; i < 150; i++) { u32 a = opnd(), r; \
        __asm__ volatile(insn "\n rfr %0,f3" : "=a"(r) : "a"(a)); acc(r); V("DV f" #name " %08x -> %08x\n", a, r); } end("f" #name); }
FFROM(float0, "float.s f3,%1,0")
FFROM(float6, "float.s f3,%1,6")
FFROM(ufloat0, "ufloat.s f3,%1,0")
FFROM(ufloat3, "ufloat.s f3,%1,3")
#define FCMP(name, insn) \
    static void t_f##name(void) { FENABLE(); begin(); for (int i = 0; i < 150; i++) { u32 a = fopnd(), b = (rnd() & 3) ? fopnd() : a, r = 0; \
        __asm__ volatile("wfr f1,%1\n wfr f2,%2\n " insn " b3,f1,f2\n movi %0,0\n movi a14,1\n movt %0,a14,b3" : "=&a"(r) : "a"(a), "a"(b) : "a14"); acc(r); V("DV f" #name " %08x %08x -> %u\n", a, b, r); } end("f" #name); }
FCMP(un,  "un.s")
FCMP(oeq, "oeq.s")
FCMP(ueq, "ueq.s")
FCMP(olt, "olt.s")
FCMP(ult, "ult.s")
FCMP(ole, "ole.s")
FCMP(ule, "ule.s")
#define FMOVC(name, insn) \
    static void t_f##name(void) { FENABLE(); begin(); for (int i = 0; i < 150; i++) { u32 a = fopnd(), b = fopnd(), c = opnd(), r; \
        __asm__ volatile("wfr f1,%1\n wfr f3,%2\n " insn "\n rfr %0,f3" : "=a"(r) : "a"(a), "a"(b), "a"(c)); acc(r); V("DV f" #name " %08x %08x %08x -> %08x\n", a, b, c, r); } end("f" #name); }
FMOVC(moveqz, "moveqz.s f3,f1,%3")
FMOVC(movnez, "movnez.s f3,f1,%3")
FMOVC(movltz, "movltz.s f3,f1,%3")
FMOVC(movgez, "movgez.s f3,f1,%3")
FMOVC(movf, "movi a14,0xA\n wsr.br a14\n movf.s f3,f1,b0\n movt.s f3,f1,b1")
// libgcc soft sequences built on DIV0.S etc.: divide, sqrt
__attribute__((noinline)) static u32 fdivb(u32 a, u32 b) { union { float f; u32 u; } x, y; x.u = a; y.u = b; x.f = x.f / y.f; return x.u; }
static void t_fdiv(void) { FENABLE(); begin(); for (int i = 0; i < 100; i++) { u32 a = fopnd(), b = fopnd(), r = fdivb(a, b); acc(r); V("DV fdiv %08x %08x -> %08x\n", a, b, r); } end("fdiv"); }

// ---- zero-overhead loops, windows, S32C1I, branches, memory ----
extern u32 loopsum(u32 n), loopnest(u32 n), looptail(u32 n);
extern u32 callchain(u32 n), call8chain(u32 n), call12chain(u32 n), movsp_test(u32 n);
static u32 cas_mem;
static void t_loops(void) { begin(); for (u32 i = 0; i < 12; i++) { acc(loopsum(i)); acc(loopnest(i)); acc(looptail(i)); V("DV loops %u -> %08x %08x %08x\n", i, loopsum(i), loopnest(i), looptail(i)); } end("loops"); }
#define WINT(name, fn) static void t_##name(void) { begin(); for (u32 i = 0; i < 70; i += 3) { u32 r = fn(i); acc(r); V("DV " #name " %u -> %08x\n", i, r); } end(#name); }
WINT(call4, callchain) WINT(call8, call8chain) WINT(call12, call12chain)
static void t_s32c1i(void)
{
    begin();
    for (int i = 0; i < 100; i++) {
        u32 cmp = opnd(), mem = (rnd() & 1) ? cmp : opnd(), nv = opnd(), r;
        cas_mem = mem;
        __asm__ volatile("wsr.scompare1 %1\n s32c1i %0,%3,0" : "=a"(r) : "a"(cmp), "0"(nv), "a"(&cas_mem) : "memory");
        acc(r); acc(cas_mem); V("DV s32c1i %08x %08x %08x -> %08x %08x\n", cmp, mem, nv, r, cas_mem);
    }
    end("s32c1i");
}
static void t_branches(void)
{
    begin();
    for (int i = 0; i < 300; i++) {
        u32 a = opnd(), b = opnd(), r = 0;
        __asm__ volatile(
            "beq %1,%2,1f\n slli %0,%0,1\n addi %0,%0,1\n1: bne %1,%2,2f\n slli %0,%0,1\n addi %0,%0,1\n2: blt %1,%2,3f\n slli %0,%0,1\n addi %0,%0,1\n3: bltu %1,%2,4f\n slli %0,%0,1\n addi %0,%0,1\n4:"
            "bge %1,%2,5f\n slli %0,%0,1\n addi %0,%0,1\n5: bgeu %1,%2,6f\n slli %0,%0,1\n addi %0,%0,1\n6: bany %1,%2,7f\n slli %0,%0,1\n addi %0,%0,1\n7: ball %1,%2,8f\n slli %0,%0,1\n addi %0,%0,1\n8:"
            "bnone %1,%2,9f\n slli %0,%0,1\n addi %0,%0,1\n9: bnall %1,%2,10f\n slli %0,%0,1\n addi %0,%0,1\n10: bbc %1,%2,11f\n slli %0,%0,1\n addi %0,%0,1\n11: bbs %1,%2,12f\n slli %0,%0,1\n addi %0,%0,1\n12:"
            "bbci %1,13,13f\n slli %0,%0,1\n addi %0,%0,1\n13: bbsi %1,30,14f\n slli %0,%0,1\n addi %0,%0,1\n14: beqz %1,15f\n slli %0,%0,1\n addi %0,%0,1\n15: bltz %1,16f\n slli %0,%0,1\n addi %0,%0,1\n16:"
            "bgez %1,17f\n slli %0,%0,1\n addi %0,%0,1\n17: beqi %1,5,18f\n slli %0,%0,1\n addi %0,%0,1\n18: blti %1,-1,19f\n slli %0,%0,1\n addi %0,%0,1\n19: bgeui %1,64,20f\n slli %0,%0,1\n addi %0,%0,1\n20: bltui %1,32768,21f\n slli %0,%0,1\n addi %0,%0,1\n21:"
            : "+a"(r) : "a"(a), "a"(b));
        acc(r); V("DV branches %08x %08x -> %08x\n", a, b, r);
    }
    end("branches");
}
static u32 mem8[4];
static void t_loadstore(void)
{
    begin();
    for (int i = 0; i < 100; i++) {
        mem8[0] = rnd(); mem8[1] = rnd(); mem8[2] = rnd();
        u32 r1, r2, r3, r4, r5;
        char *p = (char *)mem8;
        __asm__ volatile("l8ui %0,%5,3\n l16ui %1,%5,2\n l16si %2,%5,6\n l32i %3,%5,4\n movi %4,0x7ff"
                         : "=a"(r1), "=a"(r2), "=a"(r3), "=a"(r4), "=a"(r5) : "a"(p));
        acc(r1); acc(r2); acc(r3); acc(r4); acc(r5);
        __asm__ volatile("s8i %1,%0,9\n s16i %1,%0,10\n s8i %1,%0,13\n" :: "a"(p), "a"(r4) : "memory");
        acc(mem8[2]); acc(mem8[3]);
        V("DV loadstore %08x %08x %08x %08x %08x %08x %08x\n", r1, r2, r3, r4, r5, mem8[2], mem8[3]);
    }
    end("loadstore");
}

// ---- exceptions and interrupts, with the vectors of vec.S ----
extern u32 exlog[64][4], exidx, exskip;
extern char dt_vectors[];
#define SETVEC() __asm__ volatile("wsr.vecbase %0\n rsync" :: "a"(dt_vectors))
#define ROMVEC() __asm__ volatile("movi a14, 0x40000000\n wsr.vecbase a14\n rsync" ::: "a14")
static void exc_begin(u32 skip) { exidx = 0; exskip = skip; for (int i = 0; i < 64; i++) exlog[i][0] = exlog[i][1] = exlog[i][2] = exlog[i][3] = 0; SETVEC(); }
static void exc_end(const char *name)
{
    ROMVEC();
    ets_printf("DT exc %s n=%u", name, exidx);
    for (u32 i = 0; i < exidx && i < 8; i++) ets_printf(" [%x %x %x %x]", exlog[i][0], exlog[i][1], exlog[i][2], exlog[i][3] & ~0xF00u);   /* PS.OWB depends on window events inside the real ROM printf */
    ets_printf("\n");
}
#define EXC1(name, skip, code, ...) \
    static void t_exc_##name(void) { exc_begin(skip); __asm__ volatile(code :: __VA_ARGS__ : "memory", "a14", "a15"); exc_end(#name); }
// (Accesses to unmapped or ROM addresses and unaligned loads/stores are not compared: QEMU's esp32 core reports TLB-miss causes
// or none where the real chip reports LoadProhibited / LoadStoreAlignment.)
// (Unaligned loads/stores are not compared: the real ESP32 raises LoadStoreAlignment, QEMU's esp32 core does not trap.)
EXC1(illegal, 1, ".byte 0,0,0", "a"(0))
EXC1(syscall, 1, "syscall", "a"(0))
EXC1(div0, 1, "movi a14,0\n quou a15,%0,a14", "a"(5))
EXC1(rem0, 1, "movi a14,0\n rems a15,%0,a14", "a"(5))
EXC1(load0, 1, "l32i a14,%0,0", "a"(0))
EXC1(store0, 1, "s32i a14,%0,0", "a"(0))
EXC1(cp0, 1, "movi a14,0\n wsr.cpenable a14\n rsync\n add.s f1,f2,f3", "a"(0))
EXC1(double, 1, "rsr.ps a14\n movi a15,0x10\n or a14,a14,a15\n wsr.ps a14\n rsync\n .byte 0,0,0\n rsr.ps a14\n movi a15,0xffffffef\n and a14,a14,a15\n wsr.ps a14\n rsync", "a"(0))
static void t_exc_alloca(void)
{
    exc_begin(1);
    __asm__ volatile("movi a14,0x40020\n wsr.ps a14\n rsync" ::: "a14");
    // two windowed frames live (this function's and its caller's): MOVSP must raise Alloca
    extern u32 movsp_probe(u32);
    u32 r = movsp_probe(1);
    exc_end("alloca");
    ets_printf("DT exc alloca_r %x\n", r);
}
#define INT1(name, intbit, setcode) \
    static void t_exc_##name(void) { exc_begin(0); u32 on = 1u << (intbit), t0; \
        __asm__ volatile("wsr.intenable %1\n rsil %0,1\n " setcode "\n rsync\n rsil %0,0\n nop\n nop" : "=&a"(t0) : "a"(on), "a"(0) : "memory", "a14", "a15"); exc_end(#name); }
INT1(soft7, 7, "movi a15,0x80\n wsr.intset a15")
INT1(soft29, 29, "movi a15,1\n slli a15,a15,29\n wsr.intset a15")
static void t_exc_two(void)
{
    exc_begin(0); u32 on = (1u << 7) | (1u << 29), t0;
    __asm__ volatile("wsr.intenable %1\n rsil %0,1\n movi a15,0x80\n wsr.intset a15\n movi a15,1\n slli a15,a15,29\n wsr.intset a15\n rsync\n rsil %0,0\n nop\n nop"
                     : "=&a"(t0) : "a"(on) : "memory", "a15");
    exc_end("two");
}
static void t_exc_masked(void)       /* a level-3 interrupt stays pending under INTLEVEL 3, and is taken when it drops to 2 */
{
    exc_begin(0); u32 on = 1u << 29, t0;
    __asm__ volatile("wsr.intenable %1\n rsil %0,3\n movi a15,1\n slli a15,a15,29\n wsr.intset a15\n rsync\n nop\n nop\n rsil %0,2\n nop\n nop\n rsil %0,0\n nop\n nop"
                     : "=&a"(t0) : "a"(on) : "memory", "a15");
    exc_end("masked");
}
#define TIMER(name, n, intbit) \
    static void t_exc_##name(void) { exc_begin(0); u32 on = 1u << (intbit), t0, cc; \
        __asm__ volatile("wsr.intenable %2\n rsr.ccount %1\n movi %0,3000\n add %1,%1,%0\n wsr.ccompare" #n " %1\n rsil %0,0\n waiti 0\n nop\n nop" : "=&a"(t0), "=&a"(cc) : "a"(on) : "memory"); exc_end(#name); }
TIMER(timer0, 0, 6)
TIMER(timer1, 1, 15)
TIMER(timer2, 2, 16)
static void t_exc_rsil(void)
{
    u32 r0, r1, r2, r3;
    __asm__ volatile("rsr.ps a14\n movi a15,0xfffffff0\n and a14,a14,a15\n wsr.ps a14\n rsil %0,3\n rsil %1,5\n rsil %2,0\n rsr.ps %3\n" : "=a"(r0), "=a"(r1), "=a"(r2), "=a"(r3) :: "a14", "a15");
    ets_printf("DT exc rsil %x %x %x %x\n", r0 & 0x3f, r1 & 0x3f, r2 & 0x3f, r3 & 0x3f);
}
void call_start_cpu0(void)
{
    ets_printf("DT BEGIN\n");
#ifdef ONLY
    ONLY(); ets_printf("DT END\n"); for (;;) ;
#endif
    t_add(); t_addx2(); t_addx4(); t_addx8(); t_sub(); t_subx2(); t_subx4(); t_subx8(); t_and(); t_or(); t_xor();
    t_mull(); t_muluh(); t_mulsh(); t_mul16u(); t_mul16s(); t_min(); t_max(); t_minu(); t_maxu();
    t_src(); t_sll(); t_srl(); t_sra(); t_ssa8l(); t_ssa8b(); t_nsa(); t_nsau(); t_neg(); t_abs();
    t_sext7(); t_sext15(); t_clamps(); t_slli5(); t_slli31(); t_srli7(); t_srai9(); t_srai25(); t_extui(); t_extui2();
    t_moveqz(); t_movnez(); t_movltz(); t_movgez(); t_quou(); t_quos(); t_remu(); t_rems();
#define RUN4(op, form) t_##op##_##form##_ll(); t_##op##_##form##_hl(); t_##op##_##form##_lh(); t_##op##_##form##_hh();
    RUN4(umul, aa) RUN4(mul, aa) RUN4(mul, ad) RUN4(mul, da) RUN4(mul, dd)
    RUN4(mula, aa) RUN4(mula, ad) RUN4(mula, da) RUN4(mula, dd)
    RUN4(muls, aa) RUN4(muls, ad) RUN4(muls, da) RUN4(muls, dd)
    t_branches(); t_loadstore(); t_s32c1i(); t_loops(); t_call4(); t_call8(); t_call12();
    t_fadd(); t_fsub(); t_fmul(); t_fmadd(); t_fmsub(); t_fneg(); t_fabs(); t_fmov(); t_fround0(); t_fround5(); t_ftrunc0(); t_ftrunc3(); t_ffloor0(); t_fceil0();
    t_futrunc0(); t_futrunc4(); t_ffloat0(); t_ffloat6(); t_fufloat0(); t_fufloat3(); t_fun(); t_foeq(); t_fueq(); t_folt(); t_fult(); t_fole(); t_fule();
    t_fmoveqz(); t_fmovnez(); t_fmovltz(); t_fmovgez(); t_fmovf(); t_fdiv();
    t_exc_illegal(); t_exc_syscall(); t_exc_div0(); t_exc_rem0(); t_exc_load0();
    t_exc_store0(); t_exc_cp0(); t_exc_double(); t_exc_alloca();
    t_exc_soft7(); t_exc_soft29(); t_exc_two(); t_exc_masked(); t_exc_timer0(); t_exc_timer1(); t_exc_timer2(); t_exc_rsil();
    t_ldinc(); t_lddec(); t_mula_da_ll_ldinc(); t_mula_da_hh_lddec(); t_mula_dd_ll_ldinc(); t_mula_dd_lh_lddec(); t_mula_dd_hl_ldinc_self();
    ets_printf("DT END\n");
    for (;;) ;
}
