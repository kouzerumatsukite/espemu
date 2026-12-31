// Classic ESP32 memory map, flash MMU and the PRO CPU flash cache model.
// Addresses: ESP32 TRM v4.x section 1.3. Cache geometry and refill timing are inferred (docs/ESP32.md).
#include "esp32.h"
#include "x32_internal.h"
#include "dev32.h"
#include <string.h>

uint8_t x32_rom0[X32_ROM0_SIZE], x32_rom1[X32_ROM1_SIZE], x32_sram0[X32_SRAM0_SIZE], x32_dram[X32_DRAM_SIZE];
uint8_t x32_rtcf[X32_RTCF_SIZE], x32_rtcs[X32_RTCS_SIZE];
volatile int x32_fault;

// ---- Flash cache (PRO CPU) ----
#define CACHE_MAX_LINES 4096
static uint32_t c_tag[CACHE_MAX_LINES];   // flash line number + 1 (0 = empty)
static uint8_t  c_age[CACHE_MAX_LINES];   // 0 = most recently used within its set
static uint32_t c_sets, c_ways, c_shift;
static uint64_t c_hits, c_misses;

uint64_t x32_cache_hits(void) { return c_hits; }
uint64_t x32_cache_misses(void) { return c_misses; }

void x32_cache_flush(void)
{
    uint32_t line = X32C.cache_line ? X32C.cache_line : 32;
    c_shift = (uint32_t)__builtin_ctz(line);
    c_ways = X32C.cache_ways ? X32C.cache_ways : 2;
    uint32_t lines = X32C.cache_size / line;
    if (lines > CACHE_MAX_LINES) lines = CACHE_MAX_LINES;
    if (lines < c_ways) lines = c_ways;
    c_sets = lines / c_ways;
    memset(c_tag, 0, sizeof c_tag);
    memset(c_age, 0, sizeof c_age);
}

uint32_t x32_flash_line_cycles(void)
{
    // One SPI read of a cache line: command (1 line), address + mode bits, dummy clocks, data.
    uint32_t al = XE.flash_addr_lines ? (uint32_t)XE.flash_addr_lines : 1;
    uint32_t dl = XE.flash_lines ? (uint32_t)XE.flash_lines : 1;
    uint32_t mode_bits = al > 1 ? 8 : 0;
    uint32_t clocks = 8 + (24 + mode_bits) / al + (uint32_t)XE.flash_dummy + (X32C.cache_line * 8) / dl;
    uint32_t fmhz = XE.flash_mhz ? (uint32_t)XE.flash_mhz : 40;
    return (clocks * XE.cpu_mhz + fmhz - 1) / fmhz + X32C.cache_miss;
}

// Returns the extra cycles of touching flash offset `off` through the cache.
static uint32_t cache_access(uint32_t off, int data)
{
    uint32_t ln = off >> c_shift;
    uint32_t set = ln % c_sets, base = set * c_ways;
    for (uint32_t w = 0; w < c_ways; w++) {
        if (c_tag[base + w] == ln + 1) {
            uint8_t a = c_age[base + w];
            for (uint32_t k = 0; k < c_ways; k++) if (c_age[base + k] < a) c_age[base + k]++;
            c_age[base + w] = 0;
            c_hits++;
            if (x32_prof_on) x32_prof_cache(data, 0);
            return X32C.cache_hit;
        }
    }
    uint32_t victim = 0;
    for (uint32_t w = 0; w < c_ways; w++) {
        if (!c_tag[base + w]) { victim = w; break; }
        if (c_age[base + w] > c_age[base + victim]) victim = w;
    }
    for (uint32_t k = 0; k < c_ways; k++) if (k != victim && c_age[base + k] < 255) c_age[base + k]++;
    c_tag[base + victim] = ln + 1;
    c_age[base + victim] = 0;
    c_misses++;
    if (x32_prof_on) x32_prof_cache(data, 1);
    return x32_flash_line_cycles();
}

int x32_flash_map(uint32_t vaddr, uint32_t *flash_off)
{
    uint32_t idx;
    if (vaddr - X32_DROM_BASE < X32_DROM_SIZE) idx = (vaddr - X32_DROM_BASE) >> 16;
    else if (vaddr >= X32_IROM_LO && vaddr < X32_IROM_HI) idx = 64 + ((vaddr - X32_IROM_BASE) >> 16);
    else return 0;
    uint16_t pg = XE.mmu[idx];
    if (pg & 0x100) return 0;
    *flash_off = ((uint32_t)pg << 16) | (vaddr & 0xFFFF);
    return 1;
}

void x32_mem_reset(void)
{
    for (int i = 0; i < 256; i++) XE.mmu[i] = 0x100;
    x32_cache_flush();
    c_hits = c_misses = 0;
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
    uint32_t apb = XE.apb_mhz ? XE.apb_mhz : 80;
    return (n * XE.cpu_mhz + apb - 1) / apb;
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

uint32_t x32_load(uint32_t a, int size, uint32_t pc, uint32_t *cost)
{
    if (size > 1 && (a & (size - 1))) fault(X32_EXC_UNALIGNED, a, pc);
    if (a - X32_DRAM_BASE < X32_DRAM_SIZE) return rd(x32_dram + (a - X32_DRAM_BASE), size);
    uint32_t off;
    if (a - X32_DROM_BASE < X32_DROM_SIZE || (a >= X32_IROM_LO && a < X32_IROM_HI)) {
        if (a >= X32_IROM_LO && size != 4) fault(X32_EXC_LOADSTORE_ERR, a, pc);
        if (!x32_flash_map(a, &off)) { x32_log("load from unmapped flash page %08x at pc %08x", a, pc); fault(X32_EXC_LOAD_PROHIB, a, pc); }
        if (!XE.cache_on) { x32_log("flash load %08x with the cache off at pc %08x", a, pc); fault(X32_EXC_LOAD_PROHIB, a, pc); }
        *cost += cache_access(off, 1);
        if (off + size > XE.flash_size) return size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFF : 0xFF;
        return rd(XE.flash + off, size);
    }
    if (a - X32_SRAM0_BASE < X32_SRAM0_SIZE || a - X32_SRAM1_IBASE < X32_SRAM1_SIZE || a - X32_RTCF_IBASE < X32_RTCF_SIZE) {
        if (size != 4) fault(X32_EXC_LOADSTORE_ERR, a, pc);        // instruction bus: 32-bit access only
        *cost += X32C.iram_load;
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
    if (a - X32_RTCF_DBASE < X32_RTCF_SIZE) return rd(x32_rtcf + (a - X32_RTCF_DBASE), size);
    if (a - X32_RTCS_BASE < X32_RTCS_SIZE) return rd(x32_rtcs + (a - X32_RTCS_BASE), size);
    if (a - X32_ROM1_BASE < X32_ROM1_SIZE) return rd(x32_rom1 + (a - X32_ROM1_BASE), size);
    if (a - X32_ROM0_BASE < X32_ROM0_SIZE) {
        if (size != 4) fault(X32_EXC_LOADSTORE_ERR, a, pc);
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
    if (a - X32_RTCS_BASE < X32_RTCS_SIZE) { wr(x32_rtcs + (a - X32_RTCS_BASE), v, size); return; }
    uint32_t off;
    if (x32_flash_map(a, &off)) { x32_log("store to flash window %08x at pc %08x", a, pc); fault(X32_EXC_STORE_PROHIB, a, pc); }
    x32_log("store to unmapped address %08x at pc %08x", a, pc);
    fault(X32_EXC_STORE_PROHIB, a, pc);
}

const uint8_t *x32_fetch_ptr(uint32_t pc, uint32_t *cost)
{
    if (pc - X32_SRAM0_BASE < X32_SRAM0_SIZE - 3) return x32_sram0 + (pc - X32_SRAM0_BASE);
    uint32_t off;
    if (pc >= X32_IROM_LO && pc < X32_IROM_HI) {
        if (!x32_flash_map(pc, &off) || !XE.cache_on || off + 4 > XE.flash_size) return NULL;
        *cost += cache_access(off, 0);
        // An instruction that crosses into the next line needs that line too.
        uint32_t line = X32C.cache_line ? X32C.cache_line : 32;
        if ((off & (line - 1)) > line - 3) *cost += cache_access(off + 3, 0);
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
