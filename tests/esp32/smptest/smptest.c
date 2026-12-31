// smptest: both cores run; the PRO CPU starts the APP CPU through the ROM / DPORT registers, then both hammer shared
// memory with S32C1I. Output must be identical on esp32emu and on QEMU's esp32 machine (run.sh).
#include <stdint.h>
extern int ets_printf(const char *fmt, ...);
extern void ets_set_appcpu_boot_addr(uint32_t addr);
#define REG(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define N 500

volatile uint32_t counter, lock, shared_plain, app_done, app_prid, pro_prid, app_ccount_ok;
uint32_t app_stack[512] __attribute__((aligned(16)));

static inline uint32_t prid(void) { uint32_t v; __asm__ volatile("rsr.prid %0" : "=a"(v)); return v; }
static inline uint32_t cas(volatile uint32_t *p, uint32_t cmp, uint32_t nv)
{
    __asm__ volatile("wsr.scompare1 %1\n s32c1i %0,%2,0" : "+a"(nv) : "a"(cmp), "a"(p) : "memory");
    return nv;
}
static void atomic_inc(volatile uint32_t *p) { for (;;) { uint32_t o = *p; if (cas(p, o, o + 1) == o) return; } }
static void lock_acquire(void) { while (cas(&lock, 0, 1) != 0) ; }
static void lock_release(void) { __asm__ volatile("memw" ::: "memory"); lock = 0; }

void app_main(void)
{
    app_prid = prid();
    for (int i = 0; i < N; i++) { atomic_inc(&counter); lock_acquire(); uint32_t v = shared_plain; shared_plain = v + 1; lock_release(); }
    app_done = 1;
    for (;;) ;
}
__asm__(".section .text\n .align 4\n .global app_entry\n app_entry:\n"
        " movi a2, 0x40020\n wsr.ps a2\n rsync\n"        // WOE, INTLEVEL 0, EXCM 0
        " movi a1, app_stack+2000\n movi a0, 0\n call4 app_main\n 1: j 1b\n");
extern void app_entry(void);

void call_start_cpu0(void)
{
    ets_printf("SMP BEGIN\n");
    pro_prid = prid();
    ets_set_appcpu_boot_addr((uint32_t)app_entry);
    REG(0x3FF00030) |= 1;           // APPCPU_CTRL_B: CLKGATE_EN
    REG(0x3FF00034) &= ~1u;         // APPCPU_CTRL_C: RUNSTALL off
    REG(0x3FF0002C) |= 1;           // APPCPU_CTRL_A: RESETTING
    REG(0x3FF0002C) &= ~1u;
    for (int i = 0; i < N; i++) { atomic_inc(&counter); lock_acquire(); uint32_t v = shared_plain; shared_plain = v + 1; lock_release(); }
    while (!app_done) ;
    ets_printf("SMP prid %x %x\n", pro_prid, app_prid);
    ets_printf("SMP counter %u plain %u\n", counter, shared_plain);
    ets_printf("SMP END\n");
    for (;;) ;
}
