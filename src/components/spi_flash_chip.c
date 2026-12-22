#include "spi_flash_chip.h"
#include "emu.h"
#include <string.h>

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

static void erase(flash_chip_t *c, uint32_t addr, uint32_t size)
{
    if (!c->wel) return;
    c->wel = false;
    addr &= ~(size - 1);
    if (protected_range(c, addr, size)) return;
    spi_flash_erase(addr, size);
    spi_flash_cut_check();
}

void flash_chip_xfer(flash_chip_t *c, uint8_t op, uint32_t addr, int addr_bits, int addr_lanes, int dummy,
                     int data_lanes, const uint8_t *mosi, uint32_t nmosi, uint8_t *miso, uint32_t nmiso)
{
    memset(miso, 0xFF, nmiso);
    if (c->dpd) {
        if (op == 0xAB) { c->dpd = false; if (nmiso) miso[0] = 0x16; }
        return;
    }
    addr &= 0xFFFFFF;
    int clocks = addr_lanes ? (addr_bits + addr_lanes - 1) / addr_lanes + dummy : dummy;
    switch (op) {
    case 0x06: case 0x50: c->wel = true; return;
    case 0x04: c->wel = false; return;
    case 0x05: if (nmiso) { miso[0] = c->sr1 | (c->wel ? 2 : 0); for (uint32_t i = 1; i < nmiso; i++) miso[i] = miso[0]; } return;
    case 0x35: for (uint32_t i = 0; i < nmiso; i++) miso[i] = c->sr2; return;
    case 0x15: for (uint32_t i = 0; i < nmiso; i++) miso[i] = 0; return;
    case 0x01:
        if (c->wel && nmosi) {
            c->sr1 = mosi[0] & 0xFC;
            if (nmosi > 1) c->sr2 = mosi[1];
        }
        c->wel = false; return;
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
            spi_flash_write_page(addr, mosi, nmosi);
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
            spi_flash_cut_check();
        }
        return;
    default: return;
    }
}
