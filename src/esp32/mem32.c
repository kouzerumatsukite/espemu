// Classic ESP32 memory map, flash MMU and the PRO CPU flash cache model.
// Addresses: ESP32 TRM v4.x section 1.3. Cache geometry and refill timing are inferred (docs/ESP32.md).
#include "esp32.h"
#include "x32_internal.h"
#include "dev32.h"
#include <string.h>

uint8_t x32_rom0[X32_ROM0_SIZE], x32_rom1[X32_ROM1_SIZE], x32_sram0[X32_SRAM0_SIZE], x32_dram[X32_DRAM_SIZE];
uint8_t x32_rtcf[X32_RTCF_SIZE], x32_rtcs[X32_RTCS_SIZE];
volatile int x32_fault;

void x32_mem_reset(void)
{
    x32_cache_reset();
}

uint8_t *x32_ram_ptr(uint32_t a, uint32_t len)
{
    if (a - X32_DRAM_BASE < X32_DRAM_SIZE && a - X32_DRAM_BASE + len <= X32_DRAM_SIZE) return x32_dram + (a - X32_DRAM_BASE);
    if (a - X32_SRAM0_BASE < X32_SRAM0_SIZE && a - X32_SRAM0_BASE + len <= X32_SRAM0_SIZE) return x32_sram0 + (a - X32_SRAM0_BASE);
    if (a - X32_RTCF_DBASE < X32_RTCF_SIZE && a - X32_RTCF_DBASE + len <= X32_RTCF_SIZE) return x32_rtcf + (a - X32_RTCF_DBASE);
    if (a - X32_RTCF_IBASE < X32_RTCF_SIZE && a - X32_RTCF_IBASE + len <= X32_RTCF_SIZE) return x32_rtcf + (a - X32_RTCF_IBASE);
    if (a - X32_RTCS_BASE < X32_RTCS_SIZE && a - X32_RTCS_BASE + len <= X32_RTCS_SIZE) return x32_rtcs + (a - X32_RTCS_BASE);
    return NULL;
}

// SRAM1 on the instruction bus: the TRM gives the word order as reversed against the data bus.
static inline uint32_t sram1_i2d(uint32_t a)
{
    uint32_t off = a - X32_SRAM1_IBASE;
    return (X32_SRAM1_DBASE - X32_DRAM_BASE) + ((X32_SRAM1_SIZE - 4 - (off & ~3u)) | (off & 3u));
}

static inline uint32_t rd(const uint8_t *p, int size)
{
    if (size == 4) { uint32_t v; memcpy(&v, p, 4); return v; }
    if (size == 2) { uint16_t v; memcpy(&v, p, 2); return v; }
    return p[0];
}
static inline void wr(uint8_t *p, uint32_t v, int size)
{
    if (size == 4) memcpy(p, &v, 4);
    else if (size == 2) { uint16_t h = (uint16_t)v; memcpy(p, &h, 2); }
    else p[0] = (uint8_t)v;
}

static uint32_t apb_cycles(uint32_t n)
{
    uint32_t apb = XE.apb_khz ? XE.apb_khz : 80000;
    return (n * XE.cpu_khz + apb - 1) / apb;
}

// Wait for earlier peripheral stores to leave the store buffer; returns the stall in cycles.
uint32_t x32_drain(void)
{
    if (XE.apb_busy_until > x32_now) { uint32_t d = (uint32_t)(XE.apb_busy_until - x32_now); return d; }
    return 0;
}

static void fault(uint32_t cause, uint32_t a, uint32_t pc)
{
    x32_exception(cause, a, pc);
    x32_fault = 1;
    x32_abort_insn();
}

static void cache_fault(int r, uint32_t a, uint32_t pc, const char *what)
{
    static const char *why[] = { "", "unmapped (invalid MMU entry or no PSRAM there)", "the cache is off", "the region is blocked in DPORT_x_CACHE_CTRL1" };
    x32_log("%s at %08x with %s, pc %08x", what, a, why[r], pc);
    fault(what[0] == 'l' ? X32_EXC_LOAD_PROHIB : X32_EXC_STORE_PROHIB, a, pc);
}

uint32_t x32_load(uint32_t a, int size, uint32_t pc, uint32_t *cost)
{
    if (size > 1 && (a & (size - 1))) fault(X32_EXC_UNALIGNED, a, pc);
    if (a - X32_DRAM_BASE < X32_DRAM_SIZE) return rd(x32_dram + (a - X32_DRAM_BASE), size);
    uint32_t off = 0;
    if (a - X32_DROM_BASE < X32_DROM_SIZE || (a >= X32_IROM_LO && a < X32_IROM_HI)) {
        if (a >= X32_IROM_LO && size != 4) fault(X32_EXC_LOADSTORE_ERR, a, pc);
        int r = x32_cache_flash(a, 1, &off, cost);
        if (r) { cache_fault(r, a, pc, "load"); }
        if (off + size > XE.flash_size) return size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFF : 0xFF;
        return rd(XE.flash + off, size);
    }
    if (a - 0x3F800000u < 0x400000u) {
        int r = x32_cache_psram(a, (uint32_t)size, 0, &off, cost);
        if (r) cache_fault(r, a, pc, "load");
        return rd(x32_psram + off, size);
    }
    if (a - X32_SRAM0_BASE < X32_SRAM0_SIZE || a - X32_SRAM1_IBASE < X32_SRAM1_SIZE || a - X32_RTCF_IBASE < X32_RTCF_SIZE) {
        if (size != 4) fault(X32_EXC_LOADSTORE_ERR, a, pc);        // instruction bus: 32-bit access only
        *cost += a - X32_RTCF_IBASE < X32_RTCF_SIZE ? X32C.rtcf_load : X32C.iram_load;
        if (a - X32_SRAM0_BASE < X32_SRAM0_SIZE) return rd(x32_sram0 + (a - X32_SRAM0_BASE), 4);
        if (a - X32_SRAM1_IBASE < X32_SRAM1_SIZE) return rd(x32_dram + sram1_i2d(a), 4);
        return rd(x32_rtcf + (a - X32_RTCF_IBASE), 4);
    }
    if (a - X32_PERI_BASE < X32_PERI_SIZE || a - X32_AHB_BASE < X32_AHB_SIZE) {
        uint32_t w = x32_drain();
        *cost += w + ((a - X32_PERI_BASE < 0x40000u) ? X32C.dport_load : apb_cycles(X32C.periph_load_apb));
        uint32_t ra = a - X32_AHB_BASE < X32_AHB_SIZE ? a - X32_AHB_BASE + 0x3FF40000u : a;
        x32_dev_extra = 0;
        uint32_t v = x32_peri_read(ra & ~3u, pc);
        *cost += x32_dev_extra;
        return size == 4 ? v : (v >> ((a & 3) * 8)) & (size == 2 ? 0xFFFF : 0xFF);
    }
    if (a - X32_RTCF_DBASE < X32_RTCF_SIZE) { *cost += X32C.rtcf_load; return rd(x32_rtcf + (a - X32_RTCF_DBASE), size); }
    if (a - X32_RTCS_BASE < X32_RTCS_SIZE) { *cost += x32_drain() + apb_cycles(X32C.rtcs_load_apb); return rd(x32_rtcs + (a - X32_RTCS_BASE), size); }
    if (a - X32_ROM1_BASE < X32_ROM1_SIZE) { *cost += X32C.rom_load; return rd(x32_rom1 + (a - X32_ROM1_BASE), size); }
    if (a - X32_ROM0_BASE < X32_ROM0_SIZE) {
        if (size != 4) fault(X32_EXC_LOADSTORE_ERR, a, pc);
        *cost += X32C.iram_load;               // ROM code read as data goes over the instruction bus like IRAM
        return rd(x32_rom0 + (a - X32_ROM0_BASE), 4);
    }
    x32_log("load from unmapped address %08x at pc %08x", a, pc);
    fault(X32_EXC_LOAD_PROHIB, a, pc);
    return 0;
}

void x32_store(uint32_t a, uint32_t v, int size, uint32_t pc, uint32_t *cost)
{
    if (size > 1 && (a & (size - 1))) fault(X32_EXC_UNALIGNED, a, pc);
    if (a - X32_DRAM_BASE < X32_DRAM_SIZE) { wr(x32_dram + (a - X32_DRAM_BASE), v, size); return; }
    if (a - X32_SRAM0_BASE < X32_SRAM0_SIZE || a - X32_SRAM1_IBASE < X32_SRAM1_SIZE || a - X32_RTCF_IBASE < X32_RTCF_SIZE) {
        if (size != 4) fault(X32_EXC_LOADSTORE_ERR, a, pc);
        if (a - X32_SRAM0_BASE < X32_SRAM0_SIZE) wr(x32_sram0 + (a - X32_SRAM0_BASE), v, 4);
        else if (a - X32_SRAM1_IBASE < X32_SRAM1_SIZE) wr(x32_dram + sram1_i2d(a), v, 4);
        else wr(x32_rtcf + (a - X32_RTCF_IBASE), v, 4);
        x32_decode_invalidate();
        return;
    }
    if (a - X32_PERI_BASE < X32_PERI_SIZE || a - X32_AHB_BASE < X32_AHB_SIZE) {
        // The store goes to the bus behind a one-entry store buffer: it only stalls while the previous one is still in flight.
        uint32_t w = x32_drain();
        *cost += w;
        XE.apb_busy_until = x32_now + w + apb_cycles(X32C.periph_store_apb);
        uint32_t ra = a - X32_AHB_BASE < X32_AHB_SIZE ? a - X32_AHB_BASE + 0x3FF40000u : a;
        if (size != 4) {
            uint32_t sh = (a & 3) * 8, m = (size == 2 ? 0xFFFFu : 0xFFu) << sh;
            uint32_t old = x32_peri_read(ra & ~3u, pc);
            v = (old & ~m) | ((v << sh) & m);
        }
        x32_dev_extra = 0;
        x32_peri_write(ra & ~3u, v, pc);
        *cost += x32_dev_extra;
        return;
    }
    if (a - X32_RTCF_DBASE < X32_RTCF_SIZE) { wr(x32_rtcf + (a - X32_RTCF_DBASE), v, size); return; }
    if (a - X32_RTCS_BASE < X32_RTCS_SIZE) { uint32_t t = (uint32_t)(((uint64_t)X32C.rtc_store_ns * XE.cpu_khz + 999999) / 1000000); *cost += t > 1 ? t - 1 : 0; wr(x32_rtcs + (a - X32_RTCS_BASE), v, size); return; }
    uint32_t off;
    if (a - 0x3F800000u < 0x400000u) {
        int r = x32_cache_psram(a, (uint32_t)size, 1, &off, cost);
        if (r) cache_fault(r, a, pc, "store");
        wr(x32_psram + off, v, size);
        return;
    }
    if (x32_flash_map(a, &off)) { x32_log("store to flash window %08x at pc %08x", a, pc); fault(X32_EXC_STORE_PROHIB, a, pc); }
    x32_log("store to unmapped address %08x at pc %08x", a, pc);
    fault(X32_EXC_STORE_PROHIB, a, pc);
}

const uint8_t *x32_fetch_ptr(uint32_t pc, uint32_t *cost)
{
    if (pc - X32_SRAM0_BASE < X32_SRAM0_SIZE - 3) return x32_sram0 + (pc - X32_SRAM0_BASE);
    uint32_t off;
    if (pc >= X32_IROM_LO && pc < X32_IROM_HI) {
        uint32_t c0 = 0;
        if (x32_cache_flash(pc, 0, &off, &c0) || off + 4 > XE.flash_size) return NULL;
        *cost += c0;
        // An instruction that crosses into the next line needs that line too.
        uint32_t line = X32C.cache_line ? X32C.cache_line : 32;
        if ((off & (line - 1)) > line - 3) {
            uint32_t o2;
            if (x32_cache_flash(pc + 3, 0, &o2, cost)) return NULL;
        }
        return XE.flash + off;
    }
    if (pc - X32_ROM0_BASE < X32_ROM0_SIZE - 3) return x32_rom0 + (pc - X32_ROM0_BASE);
    if (pc - X32_RTCF_IBASE < X32_RTCF_SIZE - 3) return x32_rtcf + (pc - X32_RTCF_IBASE);
    if (pc - X32_SRAM1_IBASE < X32_SRAM1_SIZE) {
        // Rare: code in SRAM1 through the reversed instruction-bus view. Assemble the 3 bytes one at a time.
        static uint8_t tmp[4];
        for (int i = 0; i < 4; i++) tmp[i] = x32_dram[sram1_i2d(pc + i)];
        return tmp;
    }
    return NULL;
}
