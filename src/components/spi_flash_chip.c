#include "spi_flash_chip.h"
#include "emu.h"
#include <string.h>
#include <stdbool.h>

bool flash_hold_low;

void flash_chip_reset(flash_chip_t *c, bool qe)
{
    bool strict = c->strict_qe;
    memset(c, 0, sizeof *c);
    c->strict_qe = strict;
    if (qe) c->sr2 |= FLASH_SR2_QE;
}

// Top-of-array write protection from BP2..BP0: BP=n protects size >> (7 - n) bytes (7 = everything).
static bool protected_range(const flash_chip_t *c, uint32_t addr, uint32_t n)
{
    unsigned bp = (c->sr1 >> 2) & 7;
    if (!bp || !E.flash_size) return false;
    uint32_t sz = E.flash_size >> (7 - bp);
    return addr + n > E.flash_size - sz;
}

#define MAX_BAD_SECTORS 16
static struct { uint32_t sector; bool stuck; } bad_sectors[MAX_BAD_SECTORS];
static int n_bad_sectors;
int flash_chip_add_bad_sector(uint32_t addr, bool stuck)
{
    if (n_bad_sectors >= MAX_BAD_SECTORS) return -1;
    bad_sectors[n_bad_sectors].sector = addr >> 12; bad_sectors[n_bad_sectors].stuck = stuck; n_bad_sectors++;
    return 0;
}
// 0: no bad sector in [addr, addr+size); 1: ignore; 2: stuck (busy)
static int bad_in_range(uint32_t addr, uint32_t size, uint32_t sector_hint)
{
    int r = 0;
    for (int i = 0; i < n_bad_sectors; i++)
        if (bad_sectors[i].sector >= (addr >> 12) && bad_sectors[i].sector < ((addr + size + 0xFFF) >> 12)) r = bad_sectors[i].stuck ? 2 : (r ? r : 1);
    (void)sector_hint;
    return r;
}
static bool is_bad_sector(uint32_t sector)
{
    for (int i = 0; i < n_bad_sectors; i++) if (bad_sectors[i].sector == sector) return true;
    return false;
}
static bool chip_busy(const flash_chip_t *c) { return c->busy_until > E.tick; }

static void chip_start(flash_chip_t *c, uint64_t ns)
{
    c->busy_until = ns ? E.tick + (ns * 4u + 24u) / 25u : 0;   // 160 ticks per microsecond
}

static void erase(flash_chip_t *c, uint32_t addr, uint32_t size)
{
    if (!c->wel) return;
    c->wel = false;
    addr &= ~(size - 1);
    if (protected_range(c, addr, size)) return;
    uint64_t ns = 0;
    if (E.flash && addr + size <= E.flash_size) {
        if (size == 0x1000) { ns = flash_erase_ns(addr >> 12); ns = ns > 600000u ? ns - 600000u : 0; }   // direct WIP is ~0.6 ms under the ROM call
        else ns = flash_block_erase_ns(addr >> 12, size);
    }
    int bad = bad_in_range(addr, size, 0);
    if (bad) {
        for (uint32_t s = addr >> 12; s < (addr + size) >> 12; s++) if (!is_bad_sector(s)) spi_flash_erase(s << 12, 0x1000);
    } else spi_flash_erase(addr, size);
    chip_start(c, ns);
    if (bad == 2) c->busy_until = E.tick + 1ull * 160000000ull;
    spi_flash_cut_check();
}

void flash_chip_xfer(flash_chip_t *c, uint8_t op, uint32_t addr, int addr_bits, int addr_lanes, int dummy,
                     int data_lanes, const uint8_t *mosi, uint32_t nmosi, uint8_t *miso, uint32_t nmiso)
{
    memset(miso, 0xFF, nmiso);
    // IO3 is the HOLD input while QE is clear. Measured on a NodeMCU v3 (flash ID 16405E, issue #89): with GPIO9 low RDID failed, and
    // after 0x50 + 0x31 had set QE it worked. What a held chip puts on the bus was not captured; 0xFF stands for a floating bus.
    if (flash_hold_low && !(c->sr2 & FLASH_SR2_QE) && !E.lax_flash_hold) {
        static bool told;
        if (!told) { told = true; ev_log("flash command %02x lost: GPIO9 is low and the flash's QE bit is clear, so the flash is on HOLD (--lax-flash-hold ignores it)", op); }
        return;
    }
    if (c->dpd) {
        if (op == 0xAB) { c->dpd = false; if (nmiso) miso[0] = 0x16; }
        return;
    }
    addr &= 0xFFFFFF;
    if (chip_busy(c)) {                        // a busy chip only answers the status reads (and WREN/WRDI, which it also ignores)
        switch (op) {
        case 0x01: case 0x31: case 0x02: case 0x32: case 0x20: case 0x52: case 0xD8: case 0xC7: case 0x60: return;
        default: break;
        }
    }
    int clocks = addr_lanes ? (addr_bits + addr_lanes - 1) / addr_lanes + dummy : dummy;
    switch (op) {
    case 0x06: case 0x50: c->wel = true; return;
    case 0x04: c->wel = false; return;
    case 0x05: if (nmiso) { miso[0] = c->sr1 | (c->wel ? 2 : 0) | (chip_busy(c) ? 1 : 0); for (uint32_t i = 1; i < nmiso; i++) miso[i] = miso[0]; } return;
    case 0x35: for (uint32_t i = 0; i < nmiso; i++) miso[i] = c->sr2; return;
    case 0x15: for (uint32_t i = 0; i < nmiso; i++) miso[i] = 0; return;
    case 0x01:
        if (c->wel && nmosi) {
            c->sr1 = mosi[0] & 0xFC;
            if (nmosi > 1) c->sr2 = mosi[1];
        }
        c->wel = false; chip_start(c, E.flash_latency ? 10000000u : 0); return;   // status write ~10 ms (not measured)
    case 0x31:
        if (c->wel && nmosi) c->sr2 = mosi[0];
        c->wel = false; return;
    case 0x9F:
        for (uint32_t i = 0; i < nmiso && i < 3; i++) miso[i] = (uint8_t)(E.flash_id >> (8 * i));
        return;
    case 0x90:
        if (nmiso > 0) miso[0] = (uint8_t)E.flash_id;
        if (nmiso > 1) miso[1] = (uint8_t)(E.flash_id >> 16);
        return;
    case 0xB9: c->dpd = true; return;
    case 0xAB: if (nmiso) miso[0] = 0x16; return;
    case 0x03: case 0x0B: case 0x3B: case 0x6B: case 0xBB: case 0xEB: {
        static const struct { uint8_t op, al, dl; uint8_t clk; } rd[] = {
            { 0x03, 1, 1, 24 }, { 0x0B, 1, 1, 32 }, { 0x3B, 1, 2, 32 },
            { 0x6B, 1, 4, 32 }, { 0xBB, 2, 2, 16 }, { 0xEB, 4, 4, 12 },
        };
        for (unsigned i = 0; i < sizeof rd / sizeof *rd; i++) {
            if (rd[i].op != op) continue;
            if (addr_lanes != rd[i].al || data_lanes != rd[i].dl || clocks != rd[i].clk) return;   // mis-framed: bus floats
            if ((op == 0x6B || op == 0xEB) && c->strict_qe && !(c->sr2 & FLASH_SR2_QE)) return;
            uint8_t *tmp = miso;
            for (uint32_t k = 0; k < nmiso; k++) {
                uint8_t b = 0xFF;
                if (spi_flash_read(addr + k, &b, 1)) b = 0xFF;
                tmp[k] = b;
            }
        }
        return;
    }
    case 0x02: case 0x32: {
        if (op == 0x32 && (data_lanes != 4 || (c->strict_qe && !(c->sr2 & FLASH_SR2_QE)))) { c->wel = false; return; }
        if (!c->wel) return;
        c->wel = false;
        // The page buffer is 256 bytes: a program running past the page end wraps to its start.
        // Protection is sector/block-aligned on the supported flash sizes.
        if (!protected_range(c, addr & ~0xFFu, 256u)) {
            chip_start(c, flash_direct_program_ns(mosi, nmosi));
            int bad = bad_in_range(addr, 1, 0);
            if (!bad) spi_flash_write_page(addr, mosi, nmosi);
            if (bad == 2) c->busy_until = E.tick + 1ull * 160000000ull;
            spi_flash_cut_check();
        }
        return;
    }
    case 0x20: erase(c, addr, 0x1000); return;
    case 0x52: erase(c, addr, 0x8000); return;
    case 0xD8: erase(c, addr, 0x10000); return;
    case 0xC7: case 0x60:
        if (!c->wel) return;
        c->wel = false;
        if (((c->sr1 >> 2) & 7) == 0) {
            spi_flash_erase(0, E.flash_size);
            chip_start(c, flash_chip_erase_ns());
            spi_flash_cut_check();
        }
        return;
    default: return;
    }
}

// ---- Flash busy-time model (HWTEST18..21). Used by the ROM calls and by direct SPI0 commands.
uint64_t flash_rom_write_ns(const uint8_t *buf, uint32_t n)
{
    if (!E.flash_latency || !n) return 0;
    uint32_t zeros = 0;
    for (uint32_t i = 0; i < n; ++i) zeros += (uint32_t)__builtin_popcount((uint8_t)~buf[i]);
    double t;
    if (!zeros) {
        t = 328110.0;
    } else {
        double d = (double)zeros / n; // zero bits per byte, 0..8
        if (d <= 1.0) t = 594490.0;
        else if (d <= 4.0) t = 594490.0 + (d - 1.0) * (595690.0 - 594490.0) / 3.0;
        else t = 595690.0 + (d - 4.0) * (598100.0 - 595690.0) / 4.0;
    }
    return (uint64_t)(t * n / 256.0 + 0.5);
}

uint64_t flash_erase_ns(uint32_t sector)
{
    if (!E.flash_latency) return 0;
    static const double knot_w[8] = {256, 768, 1280, 1792, 2304, 2816, 3328, 3840};
    static const double knot_p[8] = {.010, .042, .076, .222, .538, .830, .913, .976};
    static const double knot_f[8] = {24.27, 27.56, 30.60, 33.37, 33.69, 31.07, 29.39, 29.09};
    static const double knot_s[8] = {50.01, 52.63, 52.63, 47.50, 45.18, 46.40, 49.53, 53.16};
    double W = flash_programmed_pages();
    if (W > 4300.0) W = 4300.0;
    const uint8_t *sec = E.flash + (size_t)sector * 0x1000u;
    unsigned d = 0; bool odd = false;
    for (unsigned pg = 0; pg < 16; ++pg) {
        bool used = false;
        for (unsigned i = 0; i < 256; ++i) {
            uint8_t b = sec[pg * 256u + i];
            if (b != 0xFF) { used = true; if (b != 0x00) odd = true; }
        }
        d += used;
    }
    double ms = 27.8 - 0.31 * d + 0.00755 * W;
    if (d == 16 && W >= knot_w[0]) {   // below the first knot the smooth mean applies (HWTEST21 phase A/B)
        unsigned k = 0;
        if (W <= knot_w[0]) k = 0; else if (W >= knot_w[7]) k = 6; else while (W > knot_w[k + 1]) ++k;
        double t = (W - knot_w[k]) / (knot_w[k + 1] - knot_w[k]);
        if (t < 0) t = 0; if (t > 1) t = 1;
        double p = knot_p[k] + t * (knot_p[k + 1] - knot_p[k]);
        E.erase_dither += p;
        if (E.erase_dither >= 1.0) { E.erase_dither -= 1.0; ms = knot_s[k] + t * (knot_s[k + 1] - knot_s[k]); }
        else ms = knot_f[k] + t * (knot_f[k + 1] - knot_f[k]);
    }
    if (odd) ms *= 1.10;
    return (uint64_t)(ms * 1e6 + 0.5);
}

// Block erase (HWTEST22, ROM SPIEraseBlock and direct 0xD8 agree): 195.5 ms for a 64 KB block holding anything but
// all-00 pages, falling linearly to 125.5 ms when every page is 00 (the fast case seen in sector erases too).
// 32 KB blocks scale by size (extrapolation).
uint64_t flash_block_erase_ns(uint32_t first_sector, uint32_t size)
{
    if (!E.flash_latency) return 0;
    uint32_t pages = size / 256u, zero = 0;
    const uint8_t *p = E.flash + (size_t)first_sector * 0x1000u;
    for (uint32_t pg = 0; pg < pages; ++pg) {
        uint32_t k = 0;
        while (k < 256u && !p[pg * 256u + k]) ++k;
        zero += (k == 256u);
    }
    double ms = (195.5 - 70.0 * zero / pages) * size / 65536.0;
    return (uint64_t)(ms * 1e6 + 0.5);
}
// Chip erase: not measured (never run on hardware); the blank 64 KB block time times the block count (about 12.5 s per 4 MiB).
uint64_t flash_chip_erase_ns(void)
{
    return E.flash_latency ? (uint64_t)(195.5e6 * ((double)E.flash_size / 65536.0)) : 0;
}
// Busy time of a direct SPI0 page program (HWTEST22, 64 bytes issued from command to WIP clear: 67 us all FF,
// 134 us otherwise): the ROM page model scaled to those. Other lengths are extrapolations.
uint64_t flash_direct_program_ns(const uint8_t *buf, uint32_t n)
{
    uint64_t t = flash_rom_write_ns(buf, n);
    for (uint32_t i = 0; i < n; ++i) if (buf[i] != 0xFF) return t * 9017u / 10000u;
    return t * 8168u / 10000u;
}
