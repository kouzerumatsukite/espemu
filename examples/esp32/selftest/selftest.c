// selftest: checks emulated instruction results on the classic ESP32. Prints "ST PASS name" or
// "ST FAIL name got expected" per check and "ST DONE <failures>" at the end. Run by tests/test_esp32.py.
#include <stdint.h>
#include <string.h>
#include <math.h>

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
extern int ets_printf(const char *fmt, ...);
extern void *rom_memcpy(void *, const void *, size_t);
extern void *rom_memset(void *, int, size_t);
extern int depth4(int), depth12(int), loops(int), gtz(int);
extern uint32_t cas(uint32_t *, uint32_t, uint32_t);

static int fails;
int *__errno(void) { static int e; return &e; }   // newlib sqrtf sets errno for negative input
static void check(const char *name, uint32_t got, uint32_t want)
{
    if (got == want) ets_printf("ST PASS %s\n", name);
    else { ets_printf("ST FAIL %s %08x %08x\n", name, got, want); fails++; }
}
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

__attribute__((noinline)) int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
__attribute__((noinline)) float fdiv(float a, float b) { return a / b; }
__attribute__((noinline)) float fsqrt(float a) { return sqrtf(a); }
volatile int32_t vi[4] = { -2147483647 - 1, -1, 7, -7 };
volatile uint64_t vu[2] = { 0x123456789ABCDEF0ull, 1000003ull };
volatile float vf[6] = { 10.0f, 4.0f, 2.0f, 0.0f, -1.0f, 1e-40f };
static uint32_t buf[16];

void call_start_cpu0(void)
{
    uint32_t one = 1;
    __asm__ volatile("wsr.cpenable %0; rsync" :: "a"(one));
    ets_printf("ST BEGIN\n");
    check("fib25", (uint32_t)fib(25), 75025);
    check("call4_depth", (uint32_t)depth4(40), 40);
    check("call12_depth", (uint32_t)depth12(40), 40);
    check("loopnez_gtz_3", (uint32_t)loops(3), 6);
    check("loopnez_gtz_0", (uint32_t)loops(0), 0);
    check("loopgtz_neg", (uint32_t)gtz(-5), 0);
    check("loopgtz_7", (uint32_t)gtz(7), 7);
    check("quos_min_m1", (uint32_t)(vi[0] / vi[1]), 0x80000000u);
    check("rems_min_m1", (uint32_t)(vi[0] % vi[1]), 0);
    check("quos_neg", (uint32_t)(vi[3] / 2), (uint32_t)-3);
    check("rems_neg", (uint32_t)(vi[3] % 2), (uint32_t)-1);
    check("udivdi3", (uint32_t)(vu[0] / vu[1]), (uint32_t)(0x123456789ABCDEF0ull / 1000003ull));
    check("umoddi3", (uint32_t)(vu[0] % vu[1]), (uint32_t)(0x123456789ABCDEF0ull % 1000003ull));
    check("muldi3_hi", (uint32_t)((vu[0] * vu[1]) >> 32), (uint32_t)((0x123456789ABCDEF0ull * 1000003ull) >> 32));
    check("fdiv", fbits(fdiv(vf[0], vf[1])), fbits(2.5f));
    check("fdiv_third", fbits(fdiv(1.0f, 3.0f)), 0x3EAAAAABu);
    check("fdiv_zero", fbits(fdiv(vf[0], vf[3])), 0x7F800000u);
    check("fdiv_denorm", fbits(fdiv(vf[5], vf[2])), fbits(1e-40f / 2.0f));
    check("fsqrt2", fbits(fsqrt(vf[2])), 0x3FB504F3u);
    check("fsqrt_neg_nan", (fbits(fsqrt(vf[4])) & 0x7F800000u) == 0x7F800000u && (fbits(fsqrt(vf[4])) & 0x7FFFFF), 1);
    check("fmul", fbits(vf[0] * vf[1]), fbits(40.0f));
    check("fadd", fbits(vf[0] + vf[4]), fbits(9.0f));
    check("ftoi", (uint32_t)(int)(vf[0] / vf[1] * 3.0f), 7);
    check("itof", fbits((float)vi[2]), fbits(7.0f));
    check("fcmp_lt", vf[1] < vf[0], 1);
    check("fcmp_nan", (vf[3] / vf[3]) == (vf[3] / vf[3]), 0);
    buf[0] = 5;
    check("cas_hit_old", cas(&buf[0], 5, 9), 5);
    check("cas_hit_new", buf[0], 9);
    check("cas_miss_old", cas(&buf[0], 5, 1), 9);
    check("cas_miss_keep", buf[0], 9);
    rom_memset(buf, 0x5A, sizeof buf);
    check("rom_memset", buf[3], 0x5A5A5A5Au);
    static const uint32_t src[4] = { 1, 2, 3, 4 };
    rom_memcpy(&buf[4], src, sizeof src);
    check("rom_memcpy", buf[7], 4);
    uint32_t c0, c1;
    __asm__ volatile("rsr.ccount %0" : "=a"(c0));
    __asm__ volatile("rsr.ccount %0" : "=a"(c1));
    check("ccount_moves", c1 > c0 && c1 - c0 < 20, 1);
    ets_printf("ST fmt [%08x] [%-5d] [%5u] [%s] [%c]\n", 0xBEEFu, -42, 7u, "ok", 'Z');
    ets_printf("ST DONE %d\n", fails);
    for (;;) {}
}
