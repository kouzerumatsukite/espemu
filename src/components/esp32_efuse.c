// eFuse controller (0x3FF5A000): the four 256-bit blocks read back as registers; the program command is accepted and
// finishes at once without changing the fuses (the emulated chip is never burned).
#include "esp32_periph_internal.h"

// Offsets checked against ESP-IDF v4.4 soc/esp32/include/soc/efuse_reg.h.
enum { E_BLK0 = 0x00, E_BLK1 = 0x38, E_BLK2 = 0x58, E_BLK3 = 0x78, E_CLK = 0xF8, E_CONF = 0xFC, E_STATUS = 0x100, E_CMD = 0x104,
       E_INT_RAW = 0x108, E_INT_ST = 0x10C, E_INT_ENA = 0x110, E_INT_CLR = 0x114, E_DATE = 0x1FC };
static uint32_t regs[0x300 / 4];
static uint8_t mac[6] = { 0x24, 0x0A, 0xC4, 0x00, 0x00, 0x01 };

// CRC-8 over the MAC bytes stored in BLK0. esp_rom_efuse_mac_address_crc8 is mask ROM code, not in the ESP-IDF sources, so the algorithm is an assumption ( reflected polynomial 0x8C, least significant MAC byte first, init 0).
static uint8_t mac_crc(const uint8_t m[6])
{
    uint8_t crc = 0;
    for (int i = 5; i >= 0; i--) {
        crc ^= m[i];
        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0x8C : crc >> 1;
    }
    return crc;
}

static void fill(void)
{
    memset(regs, 0, sizeof regs);
    uint64_t n = 0;
    for (int i = 0; i < 6; i++) n = (n << 8) | mac[i];
    regs[(E_BLK0 >> 2) + 1] = (uint32_t)n;
    regs[(E_BLK0 >> 2) + 2] = (uint32_t)(n >> 32) | ((uint32_t)mac_crc(mac) << 16);
    regs[(E_BLK0 >> 2) + 3] = 1u << 15;                // CHIP_VER_REV1: silicon revision 1 or newer
}

void esp32_efuse_set_mac(const uint8_t m[6]) { memcpy(mac, m, 6); fill(); }

static void irq_update(void) { esp32_irq_set(ESP32_SRC_EFUSE, (regs[E_INT_RAW >> 2] & regs[E_INT_ENA >> 2]) != 0); }

static uint32_t rd(void *ctx, uint32_t off, uint64_t cyc)
{
    if (off == E_INT_ST) return regs[E_INT_RAW >> 2] & regs[E_INT_ENA >> 2];
    return (off >> 2) < sizeof regs / 4 ? regs[off >> 2] : 0;
}

static void wr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc)
{
    if (off < E_CLK) return;           // read data registers are read-only
    switch (off) {
    case E_CMD:
        if (v & 1) regs[E_INT_RAW >> 2] |= 1u;                   // READ_DONE
        if (v & 2) regs[E_INT_RAW >> 2] |= 2u;                   // PGM_DONE
        regs[off >> 2] = 0;
        irq_update();
        return;
    case E_INT_RAW: case E_INT_ST: return;
    case E_INT_CLR: regs[E_INT_RAW >> 2] &= ~v; irq_update(); return;
    case E_INT_ENA: regs[off >> 2] = v; irq_update(); return;
    }
    if ((off >> 2) < sizeof regs / 4) regs[off >> 2] = v;
}

static void rst(void *ctx, int cold) { fill(); irq_update(); }

void esp32_efuse_init(void)
{
    static const struct esp32_bus_ops ops = { rd, wr, NULL, NULL, rst };
    esp32_bus_register("efuse", 0x3FF5A000u, 0x1000, ESP32_BUS_APB, &ops, NULL);
}
