// hwtest_cycles: measures CPU cycles per instruction class on a classic ESP32 with CCOUNT, at the
// bootloader's clock and at 240 MHz, and prints one line per test. The same image runs in esp32emu;
// tools/esp32_cycle_compare.py lines the two logs up. Bare metal (no ESP-IDF, no FreeRTOS).
// Flash: esptool.py --chip esp32 write_flash 0x10000 hwtest_cycles.bin  (on a board that has a bootloader)
// Serial 115200 baud. Output lines: "HWT <cpu_mhz> <name> <cycles per op x100> <raw cycles>".
#include <stdint.h>
#include <stddef.h>

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define ITERS 256u

extern void ets_delay_us(uint32_t us);
extern void ets_update_cpu_frequency_rom(uint32_t mhz);
extern void rom_i2c_writeReg(uint8_t block, uint8_t host, uint8_t reg, uint8_t data);

static void putc_(char c) { while (((REG32(0x3FF4001Cu) >> 16) & 0xFF) >= 120) {} REG32(0x3FF40000u) = (uint8_t)c; }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void putu(uint32_t v) { char b[11]; int n = 0; do { b[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) putc_(b[--n]); }

static uint32_t dram_buf[64] __attribute__((aligned(16)));
static uint32_t iram_word __attribute__((section(".iram1.data"))) = 5;
static const uint32_t drom_buf[16384 + 64] = { 1, 2, 3 };   // 64 KiB of flash data: twice the cache

typedef uint32_t (*bench_fn)(uint32_t iters, uint32_t *dram, const uint32_t *iram, const uint32_t *drom);
#define B(n) extern uint32_t bench_##n(uint32_t, uint32_t *, const uint32_t *, const uint32_t *);
#define LIST(X) X(add_dep) X(add_indep) X(load_use) X(load_indep) X(load_chase) X(store) X(load8) X(mull_dep) X(mull_indep) \
    X(muluh_dep) X(mul16_dep) X(quou_small) X(quou_big) X(quos_dep) X(remu) X(br_taken) X(br_nottaken) X(bnez_taken) X(jump) \
    X(call0_ret) X(call8_retw) X(callx8_retw) X(l32r_iram) X(iram_load) X(drom_hit) X(drom_stride) X(flash_add) X(flash_call8) \
    X(gpio_read) X(gpio_write) X(gpio_wr_memw) X(dport_read) X(s32c1i) X(fadd_dep) X(fadd_indep) X(fmul_dep) X(fmadd_dep) \
    X(lsi_use) X(float_s) X(trunc_s)
B(empty)
LIST(B)
#define E(n) { #n, bench_##n },
static const struct { const char *name; bench_fn fn; } tests[] = { LIST(E) };

#ifdef HWT_COMBINED   // linked into examples/esp32/hwtest_all together with hwtest_system: that image runs these passes
#define HWT_API
#else
#define HWT_API static
#endif

HWT_API uint32_t cpu_mhz(void)
{
    uint32_t sel = (REG32(0x3FF48070u) >> 27) & 3;
    if (sel == 1) { uint32_t p = REG32(0x3FF0003Cu) & 3; return p == 2 ? 240 : p == 1 ? 160 : 80; }
    if (sel == 2) return 9;      // RC fast clock (about 8.5 MHz): label 9, so it does not collide with XTAL/5 = 8 MHz
    return 40 / ((REG32(0x3FF66000u) & 0x3FF) + 1);
}

static uint32_t run(bench_fn f)
{
    uint32_t best = 0xFFFFFFFFu;
    for (int k = 0; k < 3; k++) {             // the best of three: the first run warms the flash cache
        uint32_t c = f(ITERS, dram_buf, &iram_word, drom_buf);
        if (c < best) best = c;
    }
    return best;
}

HWT_API void pass(void)
{
    uint32_t mhz = cpu_mhz();
    uint32_t base = run(bench_empty) - 8 * ITERS;   // loop overhead (+ the closing nop.n), assuming nop.n = 1 cycle
    puts_("HWT "); putu(mhz); puts_(" empty 100 "); putu(base + 8 * ITERS); puts_("\r\n");
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        uint32_t c = run(tests[i].fn);
        uint32_t net = c > base ? c - base : 0;
        puts_("HWT "); putu(mhz); putc_(' '); puts_(tests[i].name); putc_(' ');
        putu((net * 100u + 4u * ITERS) / (8u * ITERS)); putc_(' '); putu(c); puts_("\r\n");
    }
}

// 240 MHz from a 40 MHz crystal: register sequence from Minespclone platforms/nosdk32/nosdk32_boot.c
// (nosdk32_set_cpu_pll, after ESP-IDF v4.4 rtc_clk.c).
HWT_API void set_240mhz(void)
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

#ifndef HWT_COMBINED
void call_start_cpu0(void)
{
    REG32(0x3FF480A4u) = 0x50D83AA1u; REG32(0x3FF4808Cu) = 0; REG32(0x3FF480A4u) = 0;   // RTC watchdog off
    REG32(0x3FF5F064u) = 0x50D83AA1u; REG32(0x3FF5F048u) = 0; REG32(0x3FF5F064u) = 0;   // TIMG0 watchdog off
    REG32(0x3FF60064u) = 0x50D83AA1u; REG32(0x3FF60048u) = 0; REG32(0x3FF60064u) = 0;   // TIMG1 watchdog off
    uint32_t one = 1;
    __asm__ volatile("wsr.cpenable %0; rsync" :: "a"(one));                              // FPU on for the float tests
    puts_("\r\nHWT begin hwtest_cycles v1 iters 256\r\n");
    pass();
    if (cpu_mhz() != 240) { set_240mhz(); pass(); }
    puts_("HWT end\r\n");
    for (;;) {}
}
#endif
