// SPI0 flash command model: status register, write enable, protection, read modes, USR path, QE.
#include "../src/components/clock.h"
#include "../src/components/spi_flash_chip.h"
#include "emu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #e); failures++; } } while (0)
#define R(o) mem_ld32(0x60000200u + (o))
#define W(o, v) mem_st32(0x60000200u + (o), (v))
enum { CMD = 0, ADDR = 4, CTRL = 8, RDST = 0x10, USER = 0x1C, USER1 = 0x20, USER2 = 0x24, WRST = 0x28, W0 = 0x40 };
#define BIT(n) (1u << (n))

static void reset(uint8_t mode, bool strict)
{
    free(E.flash);
    memset(&E, 0, sizeof E);
    E.tpc = 2; E.tpc_fp = 2u<<16; E.cpu_khz = E.apb_khz = 80000; E.cpu_mhz = 80;
    E.slice_end = E.ccomp_tick = UINT64_MAX;
    E.flash_size = 0x100000;
    E.flash = malloc(E.flash_size);
    memset(E.flash, 0xFF, E.flash_size);
    E.flash[0] = 0xE9; E.flash[2] = mode; E.flash[3] = 0x00;
    E.flash_mhz = 40;                               // explicit 40 MHz: a bare header-40m image defaults to APB/4 (measured on hardware)
    E.flash_id = 0x1640EF;
    E.flash_qe_strict = strict;
    for (int i = 0; i < 256; i++) E.flash[0x2000 + i] = (uint8_t)i;
    cpu_reset(); clock_set_reset_khz(80000); soc_power_on();
}

// Run one USR transaction: op, 24-bit address (0 = none), dummy clocks, MISO byte count, extra user flags.
static void usr(uint8_t op, int has_addr, uint32_t addr, int dummy, int nmiso, uint32_t user_extra, uint32_t ctrl)
{
    W(CTRL, ctrl);
    uint32_t user = BIT(31) | user_extra;
    uint32_t user1 = 0;
    if (has_addr) { user |= BIT(30); user1 |= 23u << 26; W(ADDR, addr << 8); }
    if (dummy) { user |= BIT(29); user1 |= (uint32_t)(dummy - 1); }
    if (nmiso) { user |= BIT(28); user1 |= (uint32_t)(nmiso * 8 - 1) << 8; }
    W(USER, user); W(USER1, user1); W(USER2, (7u << 28) | op);
    W(CMD, BIT(18));
    CHECK(R(CMD) == 0);
}

static void test_ram_garbage(void)
{
    // Real RAM is not cleared by a reset: garbage by default (seeded), constant on request.
    uint8_t first[256], second[256];
    reset(2, false); E.dram_fill = -1; E.ram_seed = 7; soc_reset(false);
    memcpy(first, mem_dram, sizeof first);
    int nonzero = 0; for (int i = 0; i < 256; i++) nonzero += first[i] != 0;
    CHECK(nonzero > 128);
    soc_reset(false); memcpy(second, mem_dram, sizeof second);
    CHECK(memcmp(first, second, sizeof first) != 0);     // a new reset leaves different leftovers
    reset(2, false); E.dram_fill = -1; E.ram_seed = 7; soc_reset(false);
    CHECK(!memcmp(first, mem_dram, sizeof first));       // same seed, same garbage
    reset(2, false); E.dram_fill = 0xA5; soc_reset(false);
    CHECK(mem_dram[0] == 0xA5 && mem_dram[0x13fff] == 0xA5 && mem_iram[0] == 0xA5);
    reset(2, false);                                      // the test harness default stays zero
    CHECK(mem_dram[5] == 0 && mem_iram[5] == 0);
}

// Erase time grows with the programmed pages left in the flash (HWTEST18/20/21).
static uint64_t erase_ticks(uint32_t sector)
{
    C.a[2] = sector; uint64_t start = E.tick; rom_hle(0x40004a00);
    return E.tick - start + cyc_to_ticks(16);
}
static void test_erase_model(void)
{
    rom_init();
    reset(2, false); E.flash_latency = 1;
    memset(E.flash + 0x4000, 0xFF, 0x1000);
    // Blank flash, blank sector: 27.8 ms (HWTEST20 step 1: 27.82 ms).
    memset(E.flash, 0xFF, E.flash_size); flash_pages_invalidate();
    uint64_t t = erase_ticks(10);
    CHECK(t >= 27700u * 160u && t <= 27900u * 160u);
    // A lone fully programmed sector is faster than blank (HWTEST21 phase A: ~22.6 ms).
    memset(E.flash + 0x10000, 0, 0x1000); flash_pages_invalidate();
    t = erase_ticks(0x10);
    CHECK(t >= 22000u * 160u && t <= 24000u * 160u);
    // Time rises with the programmed pages left: mean over 32 erases of fully programmed 00 sectors
    // (W falls 3584 -> 3072 pages: HWTEST21 pooled mean 47.8 ms, mostly slow group).
    memset(E.flash, 0, 0xE0000); flash_pages_invalidate();
    E.erase_dither = 0;
    uint64_t sum = 0, slow = 0;
    for (uint32_t i = 0; i < 32; ++i) { t = erase_ticks(i); sum += t; slow += t >= 40000u * 160u; }
    CHECK(sum / 32 >= 43000u * 160u && sum / 32 <= 53000u * 160u && slow >= 24);
    CHECK(flash_programmed_pages() == 3584u - 32u * 16u);      // each erase released its 16 pages
    // Later erases (W < 2000 pages) are mostly fast: mean about 36 ms and falling.
    memset(E.flash, 0xFF, E.flash_size); memset(E.flash, 0, 0x80000); flash_pages_invalidate();    // W = 2048
    t = 0; for (uint32_t i = 0; i < 16; ++i) t += erase_ticks(i);
    CHECK(t / 16 >= 28000u * 160u && t / 16 <= 46000u * 160u);
    // Deterministic: the same state and dither give the same time again.
    reset(2, false); E.flash_latency = 1; memset(E.flash, 0, 0xE0000); flash_pages_invalidate(); E.erase_dither = 0;
    uint64_t a = erase_ticks(0), b = erase_ticks(1);
    reset(2, false); E.flash_latency = 1; memset(E.flash, 0, 0xE0000); flash_pages_invalidate(); E.erase_dither = 0;
    CHECK(erase_ticks(0) == a && erase_ticks(1) == b);
    // Off: instant.
    E.flash_latency = 0; t = erase_ticks(2); CHECK(t == cyc_to_ticks(16) || t < 1000u);
}

// Block erase through the ROM and direct SPI0 commands are timed too, and the chip reports WIP while busy.
static uint32_t rdsr(void) { W(CMD, BIT(27)); return R(RDST) & 0xFF; }
static void test_flash_paths(void)
{
    rom_init();
    reset(2, false); E.flash_latency = 1;
    memset(E.flash, 0xFF, E.flash_size); flash_pages_invalidate();
    // ROM block erase takes longer than a sector erase and still erases.
    memset(E.flash + 0x10000, 0x00, 0x2000);
    C.a[2] = 1; uint64_t start = E.tick; rom_hle(0x400049b4);
    uint64_t t = E.tick - start + cyc_to_ticks(16);
    CHECK(t > 180000u * 160u && t < 195000u * 160u);          // 2 of 16 sectors all-00: 195.5 - 70 * 1/8 ms
    CHECK(E.flash[0x10000] == 0xFF && E.flash[0x11000] == 0xFF);
    // HWTEST22: blank block 195.5 ms, all-00 block 125.5 ms.
    t = flash_block_erase_ns(0x40, 0x10000); CHECK(t >= 195000000u && t <= 196000000u);
    memset(E.flash + 0x40000, 0, 0x10000); flash_pages_invalidate();
    t = flash_block_erase_ns(0x40, 0x10000); CHECK(t >= 125000000u && t <= 126000000u);
    memset(E.flash + 0x40000, 0xAA, 0x10000); flash_pages_invalidate();
    t = flash_block_erase_ns(0x40, 0x10000); CHECK(t >= 195000000u && t <= 196000000u);
    memset(E.flash + 0x40000, 0xFF, 0x10000); flash_pages_invalidate();
    {   // direct 64-byte page program: 67 us all FF, 134 us otherwise (HWTEST22)
        uint8_t ff[64], z[64]; memset(ff, 0xFF, 64); memset(z, 0, 64);
        t = flash_direct_program_ns(ff, 64); CHECK(t >= 66000u && t <= 68000u);
        t = flash_direct_program_ns(z, 64); CHECK(t >= 133000u && t <= 135000u);
    }
    // Direct sector erase: WIP stays set for the model's time, a second erase while busy is ignored.
    memset(E.flash + 0x20000, 0x00, 0x1000); flash_pages_invalidate();
    W(CMD, BIT(30)); CHECK(rdsr() == 0x02);                                  // WEL, not busy
    W(ADDR, 0x20000); W(CMD, BIT(24));                                       // SE
    CHECK(E.flash[0x20000] == 0xFF);
    CHECK(rdsr() & 1);
    memset(E.flash + 0x30000, 0x00, 0x1000);
    W(CMD, BIT(30)); W(ADDR, 0x30000); W(CMD, BIT(24));                      // ignored while busy
    CHECK(E.flash[0x30000] == 0x00);
    uint64_t tick0 = E.tick; unsigned guard = 0;
    while (rdsr() & 1) { E.tick += 160u * 100u; if (++guard > 100000u) break; }
    uint64_t waited = E.tick - tick0;
    CHECK(waited > 15000u * 160u && waited < 40000u * 160u);   // direct WIP is about 0.6 ms under the ROM call
    W(CMD, BIT(30)); W(ADDR, 0x30000); W(CMD, BIT(24));                      // idle again: runs
    CHECK(E.flash[0x30000] == 0xFF);
    // Page program through PP: busy about one page time.
    while (rdsr() & 1) E.tick += 160u * 100u;
    W(0x40, 0x12345678); W(ADDR, 0x40000 | (4u << 24)); W(CMD, BIT(30)); W(CMD, BIT(25));
    CHECK(E.flash[0x40000] == 0x78 || E.flash[0x40000] == 0xFF);
    // Latency off: never busy.
    while (rdsr() & 1) E.tick += 160u * 100u;
    E.flash_latency = 0;
    W(CMD, BIT(30)); W(ADDR, 0x20000); W(CMD, BIT(24)); CHECK((rdsr() & 1) == 0);
}

static void test_measured_rom_latency(void)
{
    rom_init();
    const uint8_t patterns[] = {0xff, 0xfe, 0xaa, 0x00};
    const uint64_t ns[] = {328110, 594490, 595690, 598100};
    for (unsigned profile = 1; profile <= 1; ++profile) {
        reset(2, false); E.flash_latency = profile;
        for (unsigned p = 0; p < 4; ++p) {
            memset(mem_dram + 0x100, patterns[p], 256);
            C.a[2] = 0x4000 + p * 256; C.a[3] = DRAM_BASE + 0x100; C.a[4] = 256;
            uint64_t start = E.tick;
            rom_hle(0x40004a4c);
            CHECK(E.tick - start == (ns[p] * 4 + 24) / 25 - cyc_to_ticks(16));
            CHECK(E.flash[0x4000 + p * 256] == patterns[p]);
        }
        C.a[2] = 0x4000; C.a[3] = DRAM_BASE + 0x400; C.a[4] = 256;
        C.ccompare = cpu_ccount() + 100;
        C.intpend &= ~(1u << INUM_CCOMP);
        cpu_reschedule_ccompare();
        uint64_t start = E.tick;
        rom_hle(0x40004b1c);
        CHECK(E.tick - start == (78320u * 4u + 24u) / 25u - cyc_to_ticks(16));
        CHECK(mem_dram[0x400] == 0xff);
        CHECK(C.intpend & (1u << INUM_CCOMP));
        C.a[2] = 4; start = E.tick; rom_hle(0x40004a00);
        {   // sector 4 holds FE/AA/00 pages (d = 3, other content): (27.8 - 0.31 d + 7.55 us W) * 1.10 with W = 5 pages
            uint64_t t = E.tick - start + cyc_to_ticks(16);
            CHECK(t > 29000u * 160u && t < 30200u * 160u);
        }
        CHECK(E.flash[0x4100] == 0xff);
        // Partial pages scale by length (an extrapolation; only 256 B was
        // measured). Last loop pattern is all-00: 128 B = half of 598.10 us.
        C.a[2] = 0x4000; C.a[3] = DRAM_BASE + 0x100; C.a[4] = 128;
        start = E.tick; rom_hle(0x40004a4c);
        CHECK(E.tick - start == (598100u / 2 * 4u + 24u) / 25u - cyc_to_ticks(16));
        // Mixed data is timed by its mean zero-bit density, between FE and 00.
        memset(mem_dram + 0x100, 0xfe, 256); mem_dram[0x101] = 0xaa;
        C.a[2] = 0x4200; C.a[3] = DRAM_BASE + 0x100; C.a[4] = 256;
        start = E.tick; rom_hle(0x40004a4c);
        {
            uint64_t t = E.tick - start + cyc_to_ticks(16); // ticks, 160/us
            CHECK(t > 594490u * 160u / 1000u && t < 595690u * 160u / 1000u);
        }
        // A write crossing a page boundary is two page-bounded programs.
        memset(mem_dram + 0x100, 0xff, 256);
        C.a[2] = 0x4380; C.a[3] = DRAM_BASE + 0x100; C.a[4] = 256;
        start = E.tick; rom_hle(0x40004a4c);
        CHECK(E.tick - start == 2 * ((328110u / 2 * 4u + 24u) / 25u - cyc_to_ticks(16)));
        // One-shot partial cut still applies after the simulated busy time.
        memset(mem_dram + 0x100, 0, 256);
        E.flash_cut_remaining = 1; E.flash_cut_bytes = 3;
        C.a[2] = 0x4300; C.a[3] = DRAM_BASE + 0x100; C.a[4] = 256;
        if (!setjmp(E.reset_jmp)) { rom_hle(0x40004a4c); CHECK(false); }
        else CHECK(E.flash_cut_fired && E.flash_cut_done == 3 && E.flash[0x4303] == 0xff);
        E.flash_cut_fired = false;
        soc_power_on(); CHECK(E.flash_latency == profile);
    }
    // Watchdog expiration while a blocking erase is in progress prevents its
    // completion; no host allocation survives the reset unwind.
    reset(2, false); E.flash_latency = 1;
    memset(E.flash + 0x5000, 0, 0x1000);
    mem_st32(0x60000904, 0); mem_st32(0x60000900, 5);
    C.a[2] = 5;
    int code = setjmp(E.reset_jmp);
    if (!code) { rom_hle(0x40004a00); CHECK(false); }
    else CHECK(code == RJ_WDT && E.flash[0x5000] == 0 && E.flash[0x5fff] == 0);
}

static void test_power_cut(void)
{
    const uint8_t data[] = { 0x11, 0x22, 0x33, 0x44 };
    // Direct ROM calls and hardware page program use the same one-shot counter.
    rom_init();
    for (volatile uint32_t prefix = 0; prefix <= 5; ++prefix) {
        reset(2, false);
        E.flash_cut_remaining = 2;
        E.flash_cut_bytes = prefix;
        uint8_t b;
        CHECK(spi_flash_read(0, &b, 1) == 0 && E.flash_cut_remaining == 2);
        CHECK(spi_flash_write(UINT32_MAX, data, 4) != 0 && E.flash_cut_remaining == 2);
        CHECK(spi_flash_write(0x4000, data, 0) == 0 && E.flash_cut_remaining == 2);
        CHECK(spi_flash_write(0x4000, data, 4) == 0 && E.flash_cut_remaining == 1);
        CHECK(!E.flash_cut_fired);
        mem_st32(DRAM_BASE + 0x100, 0x44332211);
        mem_st32(RTCMEM_BASE, 0x12345678);
        mem_st32(0x60000730, 0xabcdef);
        C.a[2] = 0x4004; C.a[3] = DRAM_BASE + 0x100; C.a[4] = 4;
        int code = setjmp(E.reset_jmp);
        if (!code) {
            rom_hle(0x40004a4c); // SPIWrite: frees its host buffer before unwinding
            CHECK(false);
        } else CHECK(code == RJ_FLASH_CUT);
        CHECK(E.flash_cut_fired && E.flash_cut_remaining == 0);
        CHECK(E.flash_cut_size == 4 && E.flash_cut_done == (prefix > 4 ? 4 : prefix));
        for (uint32_t i = 0; i < 4; ++i) {
            CHECK(E.flash[0x4000 + i] == data[i]);
            CHECK(E.flash[0x4004 + i] == (i < prefix ? data[i] : 0xff));
        }
        CHECK(E.flash[0x4008] == 0xff);
        E.flash_cut_fired = false;
        soc_power_on();
        CHECK(mem_ld32(DRAM_BASE + 0x100) == 0);
        CHECK(mem_ld32(RTCMEM_BASE) == 0 && mem_ld32(0x60000730) == 0);
        // Once consumed no second reset happens, and flash remains unchanged.
        CHECK(spi_flash_write(0x4010, data, 4) == 0 && !E.flash_cut_fired);
    }
    // Erase is a single mutation with a partial prefix; neighboring sectors intact.
    reset(2, false);
    memset(E.flash + 0x5000, 0, 0x1001);
    E.flash_cut_remaining = 1; E.flash_cut_bytes = 123;
    C.a[2] = 5;
    if (!setjmp(E.reset_jmp)) { rom_hle(0x40004a00); CHECK(false); }
    CHECK(E.flash_cut_erase && E.flash_cut_done == 123 && E.flash_cut_addr == 0x5000);
    for (uint32_t i = 0; i < 0x1001; ++i) CHECK(E.flash[0x5000 + i] == (i < 123 ? 0xff : 0));
    // MMIO page program: WREN is required, and a wrapped request counts once.
    reset(2, false);
    E.flash_cut_remaining = 1; E.flash_cut_bytes = 3;
    W(W0, 0x44332211u); W(ADDR, 0x60fe | (4u << 24)); W(CMD, BIT(25));
    CHECK(E.flash_cut_remaining == 1 && E.flash[0x60fe] == 0xff);
    W(CMD, BIT(30));
    if (!setjmp(E.reset_jmp)) { W(CMD, BIT(25)); CHECK(false); }
    CHECK(E.flash_cut_done == 3 && E.flash_cut_size == 4 && !E.flash_cut_erase);
    CHECK(E.flash[0x60fe] == 0x11 && E.flash[0x60ff] == 0x22 &&
          E.flash[0x6000] == 0x33 && E.flash[0x6001] == 0xff && E.flash[0x6100] == 0xff);
    // A protected erase must not consume the countdown.
    reset(2, false);
    E.flash_cut_remaining = 1; E.flash_cut_bytes = 0;
    W(CMD, BIT(30)); W(WRST, 0x1C); W(CMD, BIT(26));
    W(ADDR, 0x2000); W(CMD, BIT(30)); W(CMD, BIT(24));
    CHECK(E.flash_cut_remaining == 1 && E.flash[0x2001] == 1);
    E.flash_cut_remaining = 0;
}

int main(void)
{
    // Header mode/clock become SPI_CTRL like the ROM's SPIFlashCnfig: QIO 40 MHz.
    reset(0, false);
    CHECK((R(CTRL) & 0x1000101) == 0x1000101 && (R(CTRL) & 0x288000) == 0x288000);
    CHECK(soc_flash_qe());
    reset(2, false);
    CHECK((R(CTRL) & BIT(23)) && !(R(CTRL) & BIT(24)) && !soc_flash_qe());

    // READ command works in every mode (framing is derived from SPI_CTRL).
    uint32_t modes[] = { BIT(24), BIT(20), BIT(23), BIT(14), BIT(13), 0 };
    for (unsigned m = 0; m < 6; m++) {
        reset(2, true);
        soc_flash_set_qe(true);
        W(CTRL, modes[m]);
        W(ADDR, 0x2000 | (16u << 24));
        W(CMD, BIT(31));
        CHECK(R(W0) == 0x03020100u);
        CHECK(mem_ld32(0x60000200u + W0 + 12) == 0x0F0E0D0Cu);
    }
    // Strict QE: quad modes read 0xFF until QE is set; dual modes never need it.
    reset(2, true);
    W(CTRL, BIT(24)); W(ADDR, 0x2000 | (4u << 24)); W(CMD, BIT(31));
    CHECK(R(W0) == 0xFFFFFFFFu);
    W(CTRL, BIT(20)); W(CMD, BIT(31));
    CHECK(R(W0) == 0xFFFFFFFFu);
    W(CTRL, BIT(23)); W(CMD, BIT(31));
    CHECK(R(W0) == 0x03020100u);
    reset(2, false);                               // default: QE is tracked but not required
    W(CTRL, BIT(24)); W(ADDR, 0x2000 | (4u << 24)); W(CMD, BIT(31));
    CHECK(R(W0) == 0x03020100u);

    // Status register, WEL and WRSR (two-byte status, QE = SR2 bit 1).
    reset(2, true);
    W(CMD, BIT(27)); CHECK((R(RDST) & 3) == 0);
    W(CMD, BIT(30)); W(CMD, BIT(27)); CHECK((R(RDST) & 3) == 2);
    W(CMD, BIT(29)); W(CMD, BIT(27)); CHECK((R(RDST) & 3) == 0);
    W(CTRL, BIT(22));
    W(WRST, 0x0200);                               // WRSR without WREN is ignored
    W(CMD, BIT(26)); W(CMD, BIT(27)); CHECK(R(RDST) == 0);
    W(CMD, BIT(30)); W(CMD, BIT(26));              // sets QE, clears WEL
    W(CMD, BIT(27)); CHECK(R(RDST) == 0x0200 && soc_flash_qe());
    W(CTRL, BIT(24)); W(ADDR, 0x2000 | (4u << 24)); W(CMD, BIT(31));
    CHECK(R(W0) == 0x03020100u);                   // quad read now works

    // Program/erase need WREN and clear it afterwards; program ANDs bits.
    reset(2, false);
    W(W0, 0x11223344u); W(ADDR, 0x2000 | (4u << 24));
    W(CMD, BIT(25)); CHECK(E.flash[0x2000] == 0);                 // no WREN: unchanged (byte 0 stays 0)
    W(W0, 0xF0F0F0F0u);
    W(CMD, BIT(30)); W(CMD, BIT(25));
    CHECK(E.flash[0x2000] == 0x00 && E.flash[0x2001] == (0x01 & 0xF0) && E.flash[0x2003] == (0x03 & 0xF0));
    W(W0, 0xFFFFFFFFu); W(CMD, BIT(25)); CHECK(E.flash[0x2001] == 0x00);   // WEL was cleared by the first program
    W(ADDR, 0x2000);
    W(CMD, BIT(24)); CHECK(E.flash[0x2005] == 0x05);              // SE without WREN
    W(CMD, BIT(30)); W(CMD, BIT(24)); CHECK(E.flash[0x2005] == 0xFF && E.flash[0x2FFF] == 0xFF);
    W(CMD, BIT(24)); W(CMD, BIT(27)); CHECK((R(RDST) & 2) == 0);

    // Block protect: BP=7 (status 0x1C, what ROM SPILock writes) blocks erase until SPIUnlock writes 0.
    reset(2, false);
    memset(E.flash + 0x10000, 0, 0x100);
    W(CMD, BIT(30)); W(WRST, 0x1C); W(CMD, BIT(26));
    W(ADDR, 0x10000); W(CMD, BIT(30)); W(CMD, BIT(23));
    CHECK(E.flash[0x10000] == 0x00);
    W(CMD, BIT(30)); W(WRST, 0); W(CMD, BIT(26));
    W(CMD, BIT(30)); W(CMD, BIT(23));
    CHECK(E.flash[0x10000] == 0xFF);
    W(CMD, BIT(30)); W(CMD, BIT(22)); CHECK(E.flash[0x2001] == 0xFF);   // chip erase

    // RDID, deep power-down and release.
    reset(2, false);
    W(CMD, BIT(28)); CHECK(R(W0) == 0x1640EFu);
    W(CMD, BIT(21)); W(ADDR, 0x2000 | (4u << 24)); W(CMD, BIT(31)); CHECK(R(W0) == 0xFFFFFFFFu);
    W(CMD, BIT(20)); CHECK(R(W0) == 0x16);
    W(CMD, BIT(31)); CHECK(R(W0) == 0x03020100u);

    // USR path: 0x9F RDID, 0x05/0x35 status, 0x03 and 0x0B reads, 0xBB/0xEB framing, WREN + page program.
    reset(2, true);
    usr(0x9F, 0, 0, 0, 3, 0, BIT(23));
    CHECK((R(W0) & 0xFFFFFF) == 0x1640EFu);
    usr(0x06, 0, 0, 0, 0, 0, 0);
    usr(0x05, 0, 0, 0, 1, 0, 0);
    CHECK((R(W0) & 0xFF) == 2);
    usr(0x03, 1, 0x2010, 0, 4, 0, 0);
    CHECK(R(W0) == 0x13121110u);
    usr(0x03, 1, 0x2010, 8, 4, 0, 0);               // extra dummy clocks mis-frame a 0x03 read
    CHECK(R(W0) == 0xFFFFFFFFu);
    usr(0x0B, 1, 0x2010, 8, 4, 0, 0);
    CHECK(R(W0) == 0x13121110u);
    usr(0x0B, 1, 0x2010, 4, 4, 0, 0);               // too few dummy clocks
    CHECK(R(W0) == 0xFFFFFFFFu);
    usr(0x3B, 1, 0x2010, 8, 4, 0, BIT(14));         // dual output
    CHECK(R(W0) == 0x13121110u);
    usr(0x3B, 1, 0x2010, 8, 4, 0, 0);               // master still single lane
    CHECK(R(W0) == 0xFFFFFFFFu);
    usr(0x6B, 1, 0x2010, 8, 4, 0, BIT(20));         // quad output needs QE under strict
    CHECK(R(W0) == 0xFFFFFFFFu);
    usr(0x06, 0, 0, 0, 0, 0, 0);
    W(W0, 0xAABBCCDDu);
    {   // page program of 4 bytes at the end of a page wraps inside the page
        W(CTRL, 0); W(ADDR, 0); W(USER, BIT(31) | BIT(30) | BIT(27)); W(USER1, (23u << 26) | (31u << 17));
        W(ADDR, 0x30FEu << 8); W(USER2, (7u << 28) | 0x02);
        usr(0x06, 0, 0, 0, 0, 0, 0);
        W(W0, 0x44332211u);
        W(USER, BIT(31) | BIT(30) | BIT(27)); W(USER1, (23u << 26) | (31u << 17));
        W(ADDR, 0x30FEu << 8); W(USER2, (7u << 28) | 0x02); W(CMD, BIT(18));
        CHECK(E.flash[0x30FE] == 0x11 && E.flash[0x30FF] == 0x22 && E.flash[0x3000] == 0x33 && E.flash[0x3001] == 0x44);
        CHECK(E.flash[0x3100] == 0xFF);
    }

    // HOLD (GPIO9 low) while QE is clear: the flash does not answer and does not take commands (NodeMCU v3, issue #89).
    // 0x50 + 0x31 cannot get through either; with QE set first, the pin no longer matters.
    reset(2, true);
    flash_hold_low = true;
    usr(0x9F, 0, 0, 0, 3, 0, BIT(23)); CHECK((R(W0) & 0xFFFFFF) == 0xFFFFFF);
    E.lax_flash_hold = true;
    usr(0x9F, 0, 0, 0, 3, 0, BIT(23)); CHECK((R(W0) & 0xFFFFFF) == 0x1640EFu);
    E.lax_flash_hold = false;
    flash_hold_low = false;
    usr(0x9F, 0, 0, 0, 3, 0, BIT(23)); CHECK((R(W0) & 0xFFFFFF) == 0x1640EFu);
    soc_flash_set_qe(true);
    flash_hold_low = true;
    usr(0x9F, 0, 0, 0, 3, 0, BIT(23)); CHECK((R(W0) & 0xFFFFFF) == 0x1640EFu);
    flash_hold_low = false;

    // Cache miss timing follows SPI_CTRL (QIO at 40 MHz = 84 clocks x 4 ticks), not just the header.
    reset(0, false);
    icache_sync();
    CHECK(IC.miss_ticks == 84 * 4);
    W(CTRL, (R(CTRL) & ~BIT(24)) | BIT(23));        // guest switches to DIO
    icache_sync();
    CHECK(IC.miss_ticks == (8 + 12 + 4 + 128) * 4);
    W(CTRL, 0x1000 | BIT(14));                      // DOUT at 80 MHz
    icache_sync();
    CHECK(IC.miss_ticks == (8 + 24 + 8 + 128) * 2);

    test_power_cut();
    test_ram_garbage();
    test_erase_model();
    test_flash_paths();
    test_measured_rom_latency();
    free(E.flash);
    E.flash = NULL;
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    puts("spiflash: ok");
    return 0;
}
