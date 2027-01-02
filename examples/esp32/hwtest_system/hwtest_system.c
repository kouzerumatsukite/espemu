// hwtest_system (HWTEST24): the parts of the ESP32 timing that hwtest_cycles does not cover, measured with
// CCOUNT on a classic ESP32 and run unchanged in esp32emu. Bare metal, no ESP-IDF.
//
//   HWI <key> <value>                       chip identification and the registers that describe the cache / SPI flash
//   HWT <mhz> <name> <cycles x100> <raw>    cycles per operation (same format as hwtest_cycles)
//   HWC <mhz> <name> <n> <cold x100> <warm x100>   flash cache probes: average cycles per access, first and second pass
//   HWQ <mhz> <vector> <busy> <n> <min> <p50> <p90> <max> <mean>   CCOMPARE interrupt latency, CCOUNT cycles
//   HWK <mhz> <name> <value>                APP CPU contention, or "absent"
//
// Flash: esptool.py --chip esp32 write_flash 0x10000 hwtest_system.bin   (board with a bootloader). 115200 baud.
// Runs once at the bootloader's clock and once at 240 MHz, then prints "HWT end" and idles. Interrupts are
// only enabled inside the latency test, with this image's own VECBASE table (vectors.S).
#include <stdint.h>
#include <stddef.h>

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define IRAM __attribute__((section(".iram1"), noinline))

extern void ets_delay_us(uint32_t us);
extern void ets_update_cpu_frequency_rom(uint32_t mhz);
extern void rom_i2c_writeReg(uint8_t block, uint8_t host, uint8_t reg, uint8_t data);
extern uint32_t winchain(uint32_t depth);
extern uint8_t hwt_vectors[];

static void putc_(char c) { while (((REG32(0x3FF4001Cu) >> 16) & 0xFF) >= 120) {} REG32(0x3FF40000u) = (uint8_t)c; }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void putu(uint32_t v) { char b[11]; int n = 0; do { b[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) putc_(b[--n]); }
static void puth(uint32_t v) { puts_("0x"); for (int i = 28; i >= 0; i -= 4) putc_("0123456789abcdef"[(v >> i) & 15]); }
static void sp(void) { putc_(' '); }

static uint32_t mhz_now;
static uint32_t dram_buf[64] __attribute__((aligned(16)));
static const uint32_t flash_blob[65536] = { 1, 2, 3 };      // 256 KiB of flash data: 8 times the cache

static uint32_t cpu_mhz(void)
{
    uint32_t sel = (REG32(0x3FF48070u) >> 27) & 3;
    if (sel == 1) { uint32_t p = REG32(0x3FF0003Cu) & 3; return p == 2 ? 240 : p == 1 ? 160 : 80; }
    return 40 / ((REG32(0x3FF66000u) & 0x3FF) + 1);
}
static inline uint32_t ccount(void) { uint32_t c; __asm__ volatile("rsr.ccount %0" : "=a"(c)); return c; }

// ---------------------------------------------------------------------------------------------------------
// Per-operation timing: the op string runs 16 times inside a zero-overhead loop; time for 64 and 192
// iterations is differenced (removes loop and CCOUNT overhead). %3=x %4=y %5=z(0) %6=pointer.
#define MK(fname, OPS)                                                                                       \
    static uint32_t IRAM fname(uint32_t n, uint32_t *p) {                                                    \
        uint32_t t0, t1, x = *(volatile uint32_t *)p, y = 3, z = 0; uintptr_t q = (uintptr_t)p;   /* x = current word: stores rewrite what is there */                                    \
        __asm__ volatile("rsr.ccount %0\n loop %2, 2f\n .begin no-transform\n"                               \
                         ".rept 16\n" OPS "\n.endr\n .end no-transform\n 2:\n rsr.ccount %1\n"               \
                         : "=&a"(t0), "=&a"(t1), "+a"(n), "+a"(x), "+a"(y), "+a"(z), "+a"(q) :: "memory");  \
        return t1 - t0;                                                                                      \
    }
MK(op_ld, "l32i %3,%6,0\n add %4,%5,%5")
MK(op_ld_use, "l32i %3,%6,0\n add %4,%3,%3")
MK(op_ld_chase, "l32i %6,%6,0")
MK(op_ld2, "l32i %3,%6,0\n l32i %4,%6,4")
MK(op_st, "s32i %3,%6,0")
MK(op_st_memw, "s32i %3,%6,0\n memw")
MK(op_st_ld, "s32i %3,%6,0\n l32i %4,%6,0\n add %5,%4,%4")
MK(op_rsr_excsave, "rsr.excsave2 %3")
MK(op_wsr_excsave, "wsr.excsave2 %3")
MK(op_rsr_ps, "rsr.ps %3")
MK(op_wsr_intenable, "wsr.intenable %5")
MK(op_xsr_excsave, "xsr.excsave2 %3")
MK(op_rsil, "rsil %3,0")
MK(op_rur_thread, "rur.threadptr %3")
MK(op_wur_thread, "wur.threadptr %3")
MK(op_wsr_sar, "wsr.sar %3")
MK(op_ssl_sll, "ssl %4\n sll %3,%3")
MK(op_ssai_src, "ssai 5\n src %3,%3,%4")
MK(op_s32c1i_dram, "s32i %5,%6,8\n wsr.scompare1 %5\n s32c1i %5,%6,8")

typedef struct { const char *name; uint32_t (*fn)(uint32_t, uint32_t *); } op_t;
static const op_t sysops[] = {
    { "rsr_excsave", op_rsr_excsave }, { "wsr_excsave", op_wsr_excsave }, { "xsr_excsave", op_xsr_excsave },
    { "rsr_ps", op_rsr_ps }, { "wsr_intenable", op_wsr_intenable }, { "rsil", op_rsil },
    { "rur_threadptr", op_rur_thread }, { "wur_threadptr", op_wur_thread }, { "wsr_sar", op_wsr_sar },
    { "ssl_sll", op_ssl_sll }, { "ssai_src", op_ssai_src },
    { "s32c1i_with_setup", op_s32c1i_dram },
};

static uint32_t IRAM bench(uint32_t (*fn)(uint32_t, uint32_t *), uint32_t *p)
{
    uint32_t best = 0xFFFFFFFFu;
    for (int rep = 0; rep < 5; rep++) {
        uint32_t a = fn(64, p), b = fn(192, p);
        if (b < a) continue;
        uint32_t m = (uint32_t)(((uint64_t)(b - a) * 100) / (128u * 16u));
        if (m < best) best = m;
    }
    return best == 0xFFFFFFFFu ? 0 : best;
}

static void print_ht(const char *prefix, const char *name, uint32_t x100)
{
    puts_("HWT "); putu(mhz_now); sp(); puts_(prefix); puts_(name); sp(); putu(x100); sp(); putu(x100 / 100); puts_("\r\n");
}

typedef struct { const char *name; uint32_t addr; int store; int chase; } region_t;
static const region_t regions[] = {
    { "dram0", 0, 1, 1 },                       // address filled in at run time (dram_buf)
    { "dram_sram1_0x3ffe0000", 0x3FFE0100u, 0, 0 },
    { "iram_data_load", 0, 0, 0 },              // filled in: address of op_ld
    { "rtc_fast_0x3ff80000", 0x3FF80000u + 0x1F00u, 1, 0 },
    { "rtc_slow_0x50000000", 0x50000000u + 0x1F00u, 1, 0 },
    { "rom_data_0x3ff90000", 0x3FF90000u, 0, 0 },
    { "rom_code_0x40000000", 0x40000000u, 0, 0 },
    { "uart0_status", 0x3FF4001Cu, 0, 0 },
    { "timg0_t0lo", 0x3FF5F004u, 0, 0 },
    { "rtc_cntl_clk_conf", 0x3FF48070u, 1, 0 },
    { "efuse_blk0_rd0", 0x3FF5A000u, 0, 0 },
#ifdef BOARD_ONLY_REGIONS                       // not mapped in esp32emu (build.sh BOARD_ONLY=1)
    { "dport_ahb_0x600c003c", 0x600C003Cu, 1, 0 },
#endif
    { "spi1_ctrl", 0x3FF42008u, 1, 0 },
    { "i2s0_conf", 0x3FF4F008u, 1, 0 },
};

static void run_ops(void)
{
    for (size_t i = 0; i < sizeof sysops / sizeof sysops[0]; i++) print_ht("", sysops[i].name, bench(sysops[i].fn, dram_buf));
    for (size_t i = 0; i < sizeof regions / sizeof regions[0]; i++) {
        uint32_t *p = (uint32_t *)(uintptr_t)regions[i].addr;
        if (i == 0) p = dram_buf;
        if (i == 2) p = (uint32_t *)(uintptr_t)op_ld;
        print_ht("mem_ld_", regions[i].name, bench(op_ld, p));
        print_ht("mem_ld_use_", regions[i].name, bench(op_ld_use, p));
        print_ht("mem_ld2_", regions[i].name, bench(op_ld2, p));
        if (regions[i].chase) { p[0] = (uint32_t)(uintptr_t)p; print_ht("mem_chase_", regions[i].name, bench(op_ld_chase, p)); }
        if (regions[i].store) {
            // the store ops write x = the word they read first, so a register keeps its value
            uint32_t keep = p[0];
            print_ht("mem_st_", regions[i].name, bench(op_st, p));
            print_ht("mem_st_memw_", regions[i].name, bench(op_st_memw, p));
            print_ht("mem_st_ld_", regions[i].name, bench(op_st_ld, p));
            p[0] = keep;
        }
    }
}

// ---------------------------------------------------------------------------------------------------------
// Flash cache. Reads go through the data bus (0x3F4xxxxx) of the PRO CPU cache.
static void IRAM cache_flush(void)
{
    REG32(0x3FF00040u) &= ~(1u << 4);
    REG32(0x3FF00040u) |= (1u << 4);
    uint32_t t = ccount();
    while (!(REG32(0x3FF00040u) & (1u << 5)) && ccount() - t < 2000000u) {}   // FLUSH_DONE (the emulator never sets it)
    REG32(0x3FF00040u) &= ~(1u << 4);
    // The first board run showed flat probe rows (cold = warm) with the register flush alone, so also call the ROM's own
    // Cache_Flush(0) (esp32.rom.ld: 0x40009a14), which IDF uses.
    ((void (*)(int))0x40009a14u)(0);
}

static const volatile uint32_t *addrs[4096];

static void IRAM probe(const char *name, int n)
{
    uint32_t sink = 0, c1 = 0, c2 = 0;
    cache_flush();
    for (int pass = 0; pass < 2; pass++) {
        uint32_t sum = 0;
        for (int i = 0; i < n; i++) {
            uint32_t t0, t1, v;
            __asm__ volatile("memw\n rsr.ccount %0\n l32i %2,%4,0\n add %3,%3,%2\n rsr.ccount %1\n"
                             : "=&a"(t0), "=&a"(t1), "=&a"(v), "+a"(sink) : "a"(addrs[i]) : "memory");
            sum += t1 - t0;
        }
        if (pass == 0) c1 = sum; else c2 = sum;
    }
    puts_("HWC "); putu(mhz_now); sp(); puts_(name); sp(); putu((uint32_t)n); sp();
    putu((uint32_t)(((uint64_t)c1 * 100) / (uint32_t)n)); sp(); putu((uint32_t)(((uint64_t)c2 * 100) / (uint32_t)n));
    puts_("\r\n");
    (void)sink;
}

// The same measurement the HWTEST23 drom_stride row makes (zero-overhead loop, no per-access CCOUNT, no pointer table). The
// per-access probe above read 5 cycles for everything on the first board runs; this one shows whether that is the probe or the chip.
static void IRAM probe_lin(const char *name, int n, int stride)
{
    uint32_t c[2] = { 0, 0 }, sink = 0;
    cache_flush();
    for (int pass = 0; pass < 2; pass++) {
        const uint8_t *p = (const uint8_t *)flash_blob + 0x10000;
        uint32_t t0, t1, v;
        __asm__ volatile("memw\n rsr.ccount %0\n loop %4, 2f\n l32i %2, %1, 0\n add %3, %3, %2\n add %1, %1, %5\n 2: rsr.ccount %2\n"
                         : "=&a"(t0), "+a"(p), "=&a"(t1), "+a"(sink) : "a"(n), "a"(stride) : "memory");
        (void)v;
        c[pass] = t1 - t0;
    }
    puts_("HWC "); putu(mhz_now); sp(); puts_(name); sp(); putu((uint32_t)n); sp();
    putu((uint32_t)(((uint64_t)c[0] * 100) / (uint32_t)n)); sp(); putu((uint32_t)(((uint64_t)c[1] * 100) / (uint32_t)n));
    puts_("\r\n");
}

static char nbuf[48];
static const char *mkname(const char *a, int x, const char *b, int y)
{
    char *o = nbuf; while (*a) *o++ = *a++;
    char t[11]; int n = 0; uint32_t v = (uint32_t)x; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) *o++ = t[--n];
    if (b) { while (*b) *o++ = *b++; n = 0; v = (uint32_t)y; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) *o++ = t[--n]; }
    *o = 0; return nbuf;
}

static void IRAM first_access(void)
{
    // one load right after the flush and again: separates "the flush did nothing" from "the probe loop hides the misses"
    uint32_t t0, t1, t2, v;
    const volatile uint32_t *p = (const volatile uint32_t *)((const uint8_t *)flash_blob + 0x8000);
    cache_flush();
    __asm__ volatile("memw\n rsr.ccount %0\n l32i %3,%4,0\n add %3,%3,%3\n rsr.ccount %1\n l32i %3,%4,0\n add %3,%3,%3\n rsr.ccount %2\n"
                     : "=&a"(t0), "=&a"(t1), "=&a"(t2), "=&a"(v) : "a"(p) : "memory");
    puts_("HWC "); putu(mhz_now); puts_(" first_access_after_flush 1 "); putu((t1 - t0) * 100); sp(); putu((t2 - t1) * 100); puts_("\r\n");
}

static void run_cache(void)
{
    first_access();
    {   // linear probes after a flush: cold vs warm per access, x100
        static const int lstr[] = { 4, 32, 128, 4096 };
        for (unsigned i = 0; i < 4; i++) probe_lin(mkname("lin_stride_", lstr[i], 0, 0), lstr[i] == 4096 ? 48 : 256, lstr[i]);
        static const int lcap[] = { 256, 512, 768, 1024, 2048 };
        for (unsigned i = 0; i < 5; i++) probe_lin(mkname("lin_cap_lines_", lcap[i], 0, 0), lcap[i], 32);
    }
    static const int strides[] = { 4, 8, 16, 32, 64, 128, 256 };
    for (unsigned s = 0; s < sizeof strides / sizeof strides[0]; s++) {          // line size and refill cost
        int n = 1024; if (strides[s] * n > 256 * 1024) n = 256 * 1024 / strides[s];
        for (int i = 0; i < n; i++) addrs[i] = (const volatile uint32_t *)((const uint8_t *)flash_blob + (size_t)i * strides[s]);
        probe(mkname("stride_", strides[s], 0, 0), n);
    }
    static const int lines[] = { 32, 64, 128, 256, 384, 512, 640, 768, 1024, 1536, 2048 };
    for (unsigned s = 0; s < sizeof lines / sizeof lines[0]; s++) {              // capacity: second pass hits only if it fits
        for (int i = 0; i < lines[s]; i++) addrs[i] = (const volatile uint32_t *)((const uint8_t *)flash_blob + (size_t)i * 32);
        probe(mkname("capacity_lines_", lines[s], 0, 0), lines[s]);
    }
    static const int spaces[] = { 2048, 4096, 8192, 16384 };
    for (unsigned s = 0; s < sizeof spaces / sizeof spaces[0]; s++)              // associativity: K lines spaced S apart
        for (int k = 1; k <= 12; k++) {
            if ((size_t)spaces[s] * (size_t)k > 256 * 1024) break;
            int n = 0;
            for (int rep = 0; rep < 8; rep++) for (int i = 0; i < k; i++) addrs[n++] = (const volatile uint32_t *)((const uint8_t *)flash_blob + (size_t)i * spaces[s]);
            probe(mkname("assoc_S", spaces[s], "_K", k), n);
        }
}

// ---------------------------------------------------------------------------------------------------------
// Code executed from flash (through the cache): 512 NOPs, cold, then warm.
static uint32_t __attribute__((noinline)) flash_code(void)
{
    uint32_t t0, t1;
    __asm__ volatile("rsr.ccount %0\n .begin no-transform\n .rept 512\n nop\n .endr\n .end no-transform\n rsr.ccount %1\n"
                     : "=&a"(t0), "=&a"(t1));
    return t1 - t0;
}
static void IRAM run_exec(void)
{
    cache_flush();
    uint32_t c = flash_code(), w1 = flash_code(), w2 = flash_code();
    puts_("HWC "); putu(mhz_now); puts_(" exec_512_nops 512 "); putu(c * 100 / 512); sp(); putu(w2 * 100 / 512);
    puts_("\r\nHWK "); putu(mhz_now); puts_(" exec_512_nops_raw "); putu(c); sp(); putu(w1); sp(); putu(w2); puts_("\r\n");
}

// ---------------------------------------------------------------------------------------------------------
// Exceptions and interrupt latency (own VECBASE).
static uint32_t saved_vecbase;
static void IRAM set_vecbase(uint32_t v) { __asm__ volatile("wsr.vecbase %0\n rsync" :: "a"(v)); }
static uint32_t IRAM get_vecbase(void) { uint32_t v; __asm__ volatile("rsr.vecbase %0" : "=a"(v)); return v; }
static void IRAM set_ps(uint32_t v) { __asm__ volatile("wsr.ps %0\n rsync" :: "a"(v)); }
static uint32_t IRAM get_ps(void) { uint32_t v; __asm__ volatile("rsr.ps %0" : "=a"(v)); return v; }
static void IRAM int_set(uint32_t m) { __asm__ volatile("wsr.intenable %0\n rsync" :: "a"(m)); }

enum { B_ADD, B_MULL, B_QUOU, B_FLASH, B_APB, B_STORES, B_MEMW, B_N };
static const char *busy_name[] = { "add", "mull_chain", "quou", "flash_miss", "apb_read", "dram_stores", "memw" };
static const struct { const char *name; int intnum, cc; } vecs[] = { { "ccompare0_l1", 6, 0 }, { "ccompare1_l3", 15, 1 }, { "ccompare2_l5", 16, 2 } };

static uint32_t IRAM irq_sample(int cc, int mode, uint32_t delay, uint32_t k)
{
    uint32_t x = 3, y = 5, t, cmp, r, sink = 0, fl = 0;
    __asm__ volatile("movi %0, 0\n wsr.excsave6 %0\n rsr.ccount %0" : "=a"(t));
    cmp = t + delay;
    if (cc == 0) __asm__ volatile("wsr.ccompare0 %0\n esync" :: "a"(cmp));
    else if (cc == 1) __asm__ volatile("wsr.ccompare1 %0\n esync" :: "a"(cmp));
    else __asm__ volatile("wsr.ccompare2 %0\n esync" :: "a"(cmp));
    for (;;) {
        switch (mode) {
        case B_ADD: x += y; y += x; break;
        case B_MULL: __asm__ volatile("mull %0,%0,%1" : "+a"(x) : "a"(y)); break;
        case B_QUOU: __asm__ volatile("quou %0,%1,%2" : "=a"(x) : "a"(x | 0x80000000u), "a"(y)); break;
        case B_FLASH: sink += flash_blob[((fl++ + k) * 8) & 0xFFFF]; break;
        case B_APB: sink += REG32(0x3FF4001Cu); break;
        case B_STORES: dram_buf[0] = x; dram_buf[1] = y; dram_buf[2] = x; dram_buf[3] = y; break;
        case B_MEMW: __asm__ volatile("memw"); break;
        }
        __asm__ volatile("rsr.excsave6 %0" : "=a"(r));
        if (r) break;
        t = ccount();
        if ((int32_t)(t - cmp) > 200000) return 0xFFFFFFFFu;
    }
    return r - cmp + (sink & 0);
}

static void IRAM exc_costs(void)
{
    uint32_t best_entry = 0xFFFFFFFFu, best_rt = 0xFFFFFFFFu;
    for (int i = 0; i < 20; i++) {
        uint32_t t0, t1, e;
        __asm__ volatile("movi %2, 0\n wsr.excsave6 %2\n memw\n rsr.ccount %0\n syscall\n rsr.ccount %1\n rsr.excsave6 %2"
                         : "=&a"(t0), "=&a"(t1), "=&a"(e) :: "memory");
        if (e - t0 < best_entry) best_entry = e - t0;
        if (t1 - t0 < best_rt) best_rt = t1 - t0;
    }
    puts_("HWT "); putu(mhz_now); puts_(" syscall_entry_to_vector "); putu(best_entry * 100); sp(); putu(best_entry); puts_("\r\n");
    puts_("HWT "); putu(mhz_now); puts_(" syscall_roundtrip "); putu(best_rt * 100); sp(); putu(best_rt); puts_("\r\n");
}

static void IRAM win_costs(void)
{
    static const int depths[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 16, 24 };
    for (unsigned i = 0; i < sizeof depths / sizeof depths[0]; i++) {
        uint32_t best = 0xFFFFFFFFu;
        for (int rep = 0; rep < 5; rep++) {
            uint32_t t0 = ccount();
            winchain((uint32_t)depths[i]);
            uint32_t d = ccount() - t0;
            if (d < best) best = d;
        }
        puts_("HWT "); putu(mhz_now); puts_(" winchain_depth_"); putu((uint32_t)depths[i]); sp(); putu(best * 100 / (uint32_t)(depths[i] + 1)); sp(); putu(best); puts_("\r\n");
    }
}

static void run_irq(void)
{
    uint32_t old_ps = get_ps();
    saved_vecbase = get_vecbase();
    set_vecbase((uint32_t)(uintptr_t)hwt_vectors);
    set_ps((old_ps & ~0x1Fu) | (1u << 5) | (1u << 18));       // UM = 1, WOE = 1, INTLEVEL = 0, EXCM = 0
    exc_costs();
    win_costs();
    for (int v = 0; v < 3; v++) {
        for (int m = 0; m < B_N; m++) {
            uint32_t s[64]; int n = 0;
            int_set(1u << vecs[v].intnum);
            for (int i = 0; i < 64; i++) {
                int_set(1u << vecs[v].intnum);          /* the level-3 handler clears INTENABLE */
                uint32_t lat = irq_sample(vecs[v].cc, m, 400 + (uint32_t)((i * 13) % 61), (uint32_t)i * 977);
                if (lat != 0xFFFFFFFFu) s[n++] = lat;
            }
            int_set(0);
            puts_("HWQ "); putu(mhz_now); sp(); puts_(vecs[v].name); sp(); puts_(busy_name[m]); sp(); putu((uint32_t)n);
            if (!n) { puts_(" never_fired\r\n"); continue; }
            for (int i = 1; i < n; i++) { uint32_t x = s[i]; int j = i - 1; while (j >= 0 && s[j] > x) { s[j + 1] = s[j]; j--; } s[j + 1] = x; }
            uint64_t sum = 0; for (int i = 0; i < n; i++) sum += s[i];
            sp(); putu(s[0]); sp(); putu(s[n / 2]); sp(); putu(s[n * 9 / 10]); sp(); putu(s[n - 1]); sp(); putu((uint32_t)(sum / (uint32_t)n)); puts_("\r\n");
        }
    }
    set_ps(old_ps);
    set_vecbase(saved_vecbase);
}

// ---------------------------------------------------------------------------------------------------------
// APP CPU contention. The second core runs a tiny IRAM loop (core1_main in vectors.S) selected by c1_mode:
// 1 DRAM store/load, 2 APB reads (UART0 status), 3 DPORT reads. esp32emu has no APP CPU: it prints "absent".
volatile uint32_t c1_mode, c1_alive;
uint32_t c1_scratch[4] __attribute__((aligned(16)));
extern void core1_main(void);

static int start_appcpu(void)
{
    c1_alive = 0; c1_mode = 0;
    REG32(0x3FF00038u) = (uint32_t)(uintptr_t)core1_main;      // DPORT_APPCPU_CTRL_D: boot address (ets_set_appcpu_boot_addr)
    REG32(0x3FF00030u) |= 1;                                    // CTRL_B: clock gate enable
    REG32(0x3FF00034u) &= ~1u;                                  // CTRL_C: clear RUNSTALL
    REG32(0x3FF0002Cu) |= 1;                                    // CTRL_A: RESETTING
    REG32(0x3FF0002Cu) &= ~1u;
    uint32_t t = ccount();
    while (!c1_alive && ccount() - t < 40u * 1000u * 1000u) {}
    return (int)c1_alive;
}

static void run_contention(void)
{
    static const char *mode_name[] = { "idle", "core1_dram_loadstore", "core1_apb_reads", "core1_dport_reads" };
    int alive = start_appcpu();
    puts_("HWK "); putu(mhz_now); puts_(alive ? " appcpu started\r\n" : " appcpu absent\r\n");
    if (!alive) return;
    for (uint32_t m = 0; m < 4; m++) {
        c1_mode = m;
        ets_delay_us(50);
        print_ht("contention_dram_ld_use_vs_", mode_name[m], bench(op_ld_use, dram_buf));
        print_ht("contention_dram_st_vs_", mode_name[m], bench(op_st, dram_buf));
        print_ht("contention_apb_ld_vs_", mode_name[m], bench(op_ld, (uint32_t *)0x3FF4001Cu));
        print_ht("contention_flash_hit_vs_", mode_name[m], bench(op_ld, (uint32_t *)(uintptr_t)flash_blob));
    }
    c1_mode = 0;
}

// ---------------------------------------------------------------------------------------------------------
static void info(void)
{
    static const struct { const char *k; uint32_t a; } regs[] = {
        { "efuse_rd0", 0x3FF5A000u }, { "efuse_rd1_mac_lo", 0x3FF5A004u }, { "efuse_rd2_mac_hi", 0x3FF5A008u },
        { "efuse_rd3_pkg_rev1_dis_app", 0x3FF5A00Cu }, { "efuse_rd4", 0x3FF5A010u }, { "efuse_rd5_rev2_vref", 0x3FF5A014u },
        { "efuse_rd6", 0x3FF5A018u }, { "dport_pro_cache_ctrl", 0x3FF00040u }, { "dport_pro_cache_ctrl1", 0x3FF00044u },
        { "dport_app_cache_ctrl", 0x3FF0005Cu }, { "dport_cpu_per_conf", 0x3FF0003Cu }, { "dport_perip_clk_en", 0x3FF000C0u },
        { "spi1_ctrl", 0x3FF42008u }, { "spi1_clock", 0x3FF42018u }, { "spi0_ctrl", 0x3FF43008u }, { "spi0_clock", 0x3FF43018u },
        { "spi0_ctrl2", 0x3FF43014u }, { "spi0_user", 0x3FF4301Cu }, { "rtc_clk_conf", 0x3FF48070u }, { "rtc_cntl_options0", 0x3FF48000u },
        { "uart0_clkdiv", 0x3FF40014u }, { "reset_reason_rtc", 0x3FF48038u },
    };
    for (size_t i = 0; i < sizeof regs / sizeof regs[0]; i++) { puts_("HWI "); puts_(regs[i].k); sp(); puth(REG32(regs[i].a)); puts_("\r\n"); }
    puts_("HWI vecbase_reset "); puth(get_vecbase()); puts_("\r\nHWI ps_entry "); puth(get_ps()); puts_("\r\n");
    uint32_t id; __asm__ volatile("rsr.prid %0" : "=a"(id));
    puts_("HWI prid "); puth(id); puts_("\r\n");
}

#ifdef HWT_COMBINED
extern void hwt23_pass(void);                   // examples/esp32/hwtest_cycles (renamed by build.sh)
extern void hwt23_set_240mhz(void);
extern void hwt26_clocks(void);                 // examples/esp32/hwtest_system/hwtest_clocks.c
#endif

// helpers for hwtest_periph.c
void hwt_puts(const char *t) { puts_(t); }
void hwt_putu(uint32_t v) { putu(v); }
void hwt_sp(void) { sp(); }
uint32_t hwt_mhz(void) { return mhz_now; }
void hwt_int_set(uint32_t m) { int_set(m); }
static uint32_t vb_ps, vb_vec;
void hwt_vec_begin(void)      // own vector table + PS (UM, WOE, INTLEVEL 0) while a peripheral interrupt is tested
{
    vb_ps = get_ps(); vb_vec = get_vecbase();
    set_vecbase((uint32_t)(uintptr_t)hwt_vectors);
    set_ps((vb_ps & ~0x1Fu) | (1u << 5) | (1u << 18));
}
void hwt_vec_end(void) { int_set(0); set_ps(vb_ps); set_vecbase(vb_vec); }
extern void hwt25_run(void);
extern void hwt27_wired(void);
extern void hwt28_extra(void);

static void pass(void)
{
    mhz_now = cpu_mhz();
#ifdef HWT_COMBINED
    hwt23_pass();                                   // HWTEST23 first, same clock
#endif
    puts_("HWI cpu_mhz "); putu(mhz_now); puts_("\r\n");
    run_ops();
    run_cache();
    run_exec();
    run_irq();
    run_contention();
    hwt25_run();            // HWTEST25: SPI, I2S, ROM calls, UART, TIMG; touches the most peripherals
    hwt27_wired();          // HWTEST27: UART1 DMA timing, pin patterns for a logic analyzer, register dumps
    hwt28_extra();          // HWTEST28: LEDC, GPIO interrupt, I2C probe, RNG and ROM SPIRead timing (ESP32fun's classic-chip code paths)
}

#ifndef HWT_COMBINED
// 240 MHz from a 40 MHz crystal: same register sequence as examples/esp32/hwtest_cycles (nosdk32_set_cpu_pll).
static void set_240mhz(void)
{
    volatile uint32_t *rtc = &REG32(0x3FF4807Cu), *clk = &REG32(0x3FF48070u);
    while (((REG32(0x3FF4001Cu) >> 16) & 0xFF) != 0) {}
    ets_delay_us(200);
    uint32_t hp = 7 - ((REG32(0x3FF5A014u) >> 22) & 3);
    ets_update_cpu_frequency_rom(40);
    REG32(0x3FF66000u) &= ~0x3FFu;
    REG32(0x3FF66004u) = 39;
    *clk = (*clk & ~(3u << 27));
    REG32(0x3FF480B4u) = ((40000000u >> 12) | ((40000000u >> 12) << 16));
    *rtc = (*rtc & ~(7u << 11)) | (4u << 11);
    ets_delay_us(20);
    REG32(0x3FF48000u) |= (1u << 6) | (1u << 10) | (1u << 8);
    REG32(0x3FF48000u) &= ~((1u << 18) | (1u << 6) | (1u << 10) | (1u << 8));
    rom_i2c_writeReg(0x66, 4, 0, 0x18); rom_i2c_writeReg(0x66, 4, 1, 0x20); rom_i2c_writeReg(0x66, 4, 4, 0x9A);
    rom_i2c_writeReg(0x66, 4, 10, 0x00); rom_i2c_writeReg(0x66, 4, 12, 0x00);
    ets_delay_us(20);
    *rtc = (*rtc & ~(7u << 11)) | (hp << 11);
    ets_delay_us(3);
    rom_i2c_writeReg(0x66, 4, 11, 0xC3); rom_i2c_writeReg(0x66, 4, 9, 0x74);
    rom_i2c_writeReg(0x66, 4, 2, 0); rom_i2c_writeReg(0x66, 4, 3, 28); rom_i2c_writeReg(0x66, 4, 5, (3 << 6) | 6);
    ets_delay_us(160);
    REG32(0x3FF0003Cu) = 2;
    *clk = (*clk & ~(3u << 27)) | (1u << 27);
    REG32(0x3FF480B4u) = ((80000000u >> 12) | ((80000000u >> 12) << 16));
    ets_update_cpu_frequency_rom(240);
    ets_delay_us(20);
}
#else
#define set_240mhz hwt23_set_240mhz
#endif

void call_start_cpu0(void)
{
    REG32(0x3FF480A4u) = 0x50D83AA1u; REG32(0x3FF4808Cu) = 0; REG32(0x3FF480A4u) = 0;   // RTC watchdog off
    REG32(0x3FF5F064u) = 0x50D83AA1u; REG32(0x3FF5F048u) = 0; REG32(0x3FF5F064u) = 0;   // TIMG0 watchdog off
    REG32(0x3FF60064u) = 0x50D83AA1u; REG32(0x3FF60048u) = 0; REG32(0x3FF60064u) = 0;   // TIMG1 watchdog off
    uint32_t one = 1;
    __asm__ volatile("wsr.cpenable %0; rsync" :: "a"(one));
    #ifdef HWT_COMBINED
    puts_("\r\nHWT begin hwtest_all v6 (HWTEST23 + 24 + 25 + 26 + 27 + 28)\r\n");
#else
    puts_("\r\nHWT begin hwtest_system v1\r\n");
#endif
    info();
    pass();
    if (cpu_mhz() != 240) { set_240mhz(); pass(); }
#ifdef HWT_COMBINED
    hwt26_clocks();                 // HWTEST26: low CPU clocks (XTAL/2, /4, /5, RC fast clock); last, it changes the clock and the console divider
#endif
    puts_("HWT end\r\n");
    for (;;) {}
}
