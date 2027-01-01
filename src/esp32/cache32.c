// ESP32 flash / PSRAM cache, flash MMU tables and the DPORT cache registers, one set per core.
//
// What is taken from Espressif's public headers (ESP-IDF soc/dport_reg.h, soc/mmu.h):
//   - DPORT_PRO_CACHE_CTRL 0x3FF00040 (bit 3 enable, bit 4 flush, bit 5 flush done; bit 16 DRAM_HL, bit 11 DRAM_SPLIT)
//   - DPORT_PRO_CACHE_CTRL1 0x3FF00044: region mask bits 0 IRAM0, 1 IRAM1, 2 IROM0, 3 DRAM1 (PSRAM), 4 DROM0; a set bit
//     blocks that region. APP core: 0x3FF00058 / 0x3FF0005C.
//   - flash MMU tables at 0x3FF10000 (PRO) and 0x3FF12000 (APP): entry = 64 KiB flash page, bit 8 = invalid.
//     Entries 0..63 map DROM0 (0x3F400000), entries 64..255 the instruction bus from 0x40000000.
//   - PSRAM is reached through the cache at 0x3F800000 (up to 4 MiB), without the flash MMU table (normal vaddr mode).
// Inferred (no public source; every number is a cost-table field to be replaced by a board measurement):
//   cache geometry and LRU, flash refill clocks, PSRAM quad read/write clocks, write-through PSRAM stores.
// The cache is virtually indexed here: aliases of one flash page (DROM and IROM) use separate lines.
#include "esp32.h"
#include "x32_internal.h"
#include <stdlib.h>
#include <string.h>

#define CACHE_MAX_LINES 4096
#define MMU_ENTRIES 384

typedef struct {
    uint32_t ctrl, ctrl1;
    uint16_t *mmu;
    bool *on;
    uint32_t tag[CACHE_MAX_LINES];   // virtual line number + 1 (0 = empty)
    uint8_t age[CACHE_MAX_LINES];    // 0 = most recently used within its set
    uint8_t dirty[CACHE_MAX_LINES];  // PSRAM line written (write-back mode only)
} kcore_t;

static uint16_t mmu1[MMU_ENTRIES];
static bool on1;
static kcore_t K[2];
static uint32_t c_sets, c_ways, c_shift;
x32_cache_stats X32S;
uint8_t *x32_psram;
uint32_t x32_psram_size;

static kcore_t *cur(void) { return &K[x32_core & 1]; }

static void geometry(void)
{
    uint32_t line = X32C.cache_line ? X32C.cache_line : 32;
    c_shift = (uint32_t)__builtin_ctz(line);
    c_ways = X32C.cache_ways ? X32C.cache_ways : 2;
    uint32_t lines = X32C.cache_size / line;
    if (lines > CACHE_MAX_LINES) lines = CACHE_MAX_LINES;
    if (lines < c_ways) lines = c_ways;
    c_sets = lines / c_ways;
}

void x32_cache_flush(void)
{
    geometry();
    for (int i = 0; i < 2; i++) { memset(K[i].tag, 0, sizeof K[i].tag); memset(K[i].age, 0, sizeof K[i].age); memset(K[i].dirty, 0, sizeof K[i].dirty); }
}

void x32_cache_flush_core(int core)
{
    kcore_t *k = &K[core & 1];
    geometry();
    memset(k->tag, 0, sizeof k->tag); memset(k->age, 0, sizeof k->age); memset(k->dirty, 0, sizeof k->dirty);
}

void x32_cache_reset(void)
{
    K[0].mmu = XE.mmu; K[0].on = &XE.cache_on;
    K[1].mmu = mmu1;   K[1].on = &on1;
    for (int c = 0; c < 2; c++)
        for (int i = 0; i < MMU_ENTRIES; i++) K[c].mmu[i] = 0x100;
    // PRO core: the state the bootloader leaves (cache on, all regions open). APP core: off, regions blocked.
    K[0].ctrl = 1u << 3; K[0].ctrl1 = 0; *K[0].on = true;
    K[1].ctrl = 0;       K[1].ctrl1 = 0x3F; *K[1].on = false;
    memset(&X32S, 0, sizeof X32S);
    x32_core = 0;
    x32_cache_flush();
}

void x32_mmu_set(int core, unsigned idx, uint16_t val) { if (idx < MMU_ENTRIES) K[core & 1].mmu[idx] = val & 0x1FF; }

// ---- DPORT registers ----
static int reg_core(uint32_t a, uint32_t *off)
{
    if (a - 0x3FF00040u < 0x8u) { *off = a - 0x3FF00040u; return 0; }
    if (a - 0x3FF00058u < 0x8u) { *off = a - 0x3FF00058u; return 1; }
    return -1;
}

int x32_cache_reg_read(uint32_t a, uint32_t *v)
{
    uint32_t off;
    if (a - 0x3FF10000u < MMU_ENTRIES * 4u) { *v = K[0].mmu[(a - 0x3FF10000u) >> 2]; return 1; }
    if (a - 0x3FF12000u < MMU_ENTRIES * 4u) { *v = K[1].mmu[(a - 0x3FF12000u) >> 2]; return 1; }
    int c = reg_core(a, &off);
    if (c < 0) return 0;
    *v = off == 0 ? K[c].ctrl : off == 4 ? K[c].ctrl1 : 0;
    return off == 0 || off == 4;
}

int x32_cache_reg_write(uint32_t a, uint32_t v)
{
    uint32_t off;
    if (a - 0x3FF10000u < MMU_ENTRIES * 4u) { K[0].mmu[(a - 0x3FF10000u) >> 2] = (uint16_t)(v & 0x1FF); return 1; }
    if (a - 0x3FF12000u < MMU_ENTRIES * 4u) { K[1].mmu[(a - 0x3FF12000u) >> 2] = (uint16_t)(v & 0x1FF); return 1; }
    int c = reg_core(a, &off);
    if (c < 0) return 0;
    if (off == 0) {
        bool was = *K[c].on;
        *K[c].on = (v >> 3) & 1;
        K[c].ctrl = v & ~(1u << 5);
        if (v & 0x10) { x32_cache_flush_core(c); K[c].ctrl |= 1u << 5; X32S.flushes++; }   // flush completes at once
        else if (*K[c].on && !was) X32S.enables++;
        return 1;
    }
    if (off == 4) { K[c].ctrl1 = v & 0x3F; return 1; }
    return 0;
}

// The flash SPI clock is the APB clock divided by the SPI0 divider the bootloader (or the ROM) programmed, so it falls with APB.
uint32_t x32_flash_khz(void)
{
    uint32_t f = (XE.flash_mhz ? (uint32_t)XE.flash_mhz : 40) * 1000u;
    if (XE.flash_ref_apb_khz && XE.apb_khz) f = (uint32_t)((uint64_t)f * XE.apb_khz / XE.flash_ref_apb_khz);
    return f ? f : 1;
}

// ---- timing of one line transfer ----
uint32_t x32_flash_line_cycles(void)
{
    // One SPI read of a cache line: command (1 line), address + mode bits, dummy clocks, data.
    uint32_t al = XE.flash_addr_lines ? (uint32_t)XE.flash_addr_lines : 1;
    uint32_t dl = XE.flash_lines ? (uint32_t)XE.flash_lines : 1;
    uint32_t mode_bits = al > 1 ? 8 : 0;
    uint32_t clocks = 8 + (24 + mode_bits) / al + (uint32_t)XE.flash_dummy + (X32C.cache_line * 8) / dl;
    uint32_t fkhz = x32_flash_khz();
    return (uint32_t)(((uint64_t)clocks * XE.cpu_khz + fkhz - 1) / fkhz) + X32C.cache_miss;
}

// PSRAM transfer on four lines: command (QPI: 2 clocks), 24 address bits (6), dummy clocks for reads
// (PSRAM_FAST_READ_QUAD_DUMMY = 5 in ESP-IDF), data, and the 2 extra clocks of PSRAM_CLK_MODE_DCLK after CS goes high.
static uint32_t psram_cycles(uint32_t bytes, int write)
{
    uint32_t clocks = 2 + 6 + (write ? 0 : 5) + bytes * 2 + 2;
    uint32_t mhz = X32C.psram_mhz ? X32C.psram_mhz : 40;
    return (uint32_t)(((uint64_t)clocks * XE.cpu_khz + mhz * 1000u - 1) / (mhz * 1000u)) + X32C.psram_miss;
}
uint32_t x32_psram_line_cycles(void) { return psram_cycles(X32C.cache_line ? X32C.cache_line : 32, 0); }

int x32_psram_init(uint32_t size)
{
    free(x32_psram);
    x32_psram = NULL; x32_psram_size = 0;
    if (!size) return 0;
    if (size > 0x400000u) size = 0x400000u;
    x32_psram = malloc(size);
    if (!x32_psram) return -1;
    memset(x32_psram, 0, size);
    x32_psram_size = size;
    return 0;
}

// ---- cache lookup ----
// Touches the line holding `vaddr`. Returns the extra cycles. `write` allocates and dirties in write-back mode.
static uint32_t touch(kcore_t *k, uint32_t vaddr, int data, int psram, int write, int *hit)
{
    uint32_t ln = vaddr >> c_shift;
    uint32_t set = ln % c_sets, base = set * c_ways;
    for (uint32_t w = 0; w < c_ways; w++) {
        if (k->tag[base + w] == ln + 1) {
            uint8_t a = k->age[base + w];
            for (uint32_t j = 0; j < c_ways; j++) if (k->age[base + j] < a) k->age[base + j]++;
            k->age[base + w] = 0;
            if (write && psram) k->dirty[base + w] = 1;
            *hit = 1;
            if (data) X32S.d_hits++; else X32S.i_hits++;
            if (x32_prof_on) x32_prof_cache(data, 0);
            return data ? X32C.cache_hit_data : X32C.cache_hit;
        }
    }
    *hit = 0;
    uint32_t victim = 0;
    for (uint32_t w = 0; w < c_ways; w++) {
        if (!k->tag[base + w]) { victim = w; break; }
        if (k->age[base + w] > k->age[base + victim]) victim = w;
    }
    uint32_t cost = psram ? x32_psram_line_cycles() : x32_flash_line_cycles();
    if (k->tag[base + victim]) {
        X32S.evictions++;
        if (k->dirty[base + victim]) { cost += psram_cycles(X32C.cache_line ? X32C.cache_line : 32, 1); X32S.writebacks++; }
    }
    for (uint32_t j = 0; j < c_ways; j++) if (j != victim && k->age[base + j] < 255) k->age[base + j]++;
    k->tag[base + victim] = ln + 1;
    k->age[base + victim] = 0;
    k->dirty[base + victim] = (write && psram) ? 1 : 0;
    if (psram) X32S.psram_misses++;
    if (data) X32S.d_misses++; else X32S.i_misses++;
    if (x32_prof_on) x32_prof_cache(data, 1);
    return cost;
}

static int region_bit(uint32_t a)
{
    if (a - 0x3F400000u < 0x400000u) return 4;                       // DROM0
    if (a - 0x3F800000u < 0x400000u) return 3;                       // DRAM1 (PSRAM)
    if (a >= 0x40000000u && a < 0x40400000u) return 0;               // IRAM0
    if (a >= 0x40400000u && a < 0x40800000u) return 1;               // IRAM1
    return 2;                                                        // IROM0
}

static int translate(kcore_t *k, uint32_t vaddr, uint32_t *off)
{
    uint32_t idx;
    if (vaddr - X32_DROM_BASE < X32_DROM_SIZE) idx = (vaddr - X32_DROM_BASE) >> 16;
    else if (vaddr >= X32_IROM_LO && vaddr < X32_IROM_HI) idx = 64 + ((vaddr - X32_IROM_BASE) >> 16);
    else return 0;
    uint16_t pg = k->mmu[idx];
    if (pg & 0x100) return 0;
    *off = ((uint32_t)pg << 16) | (vaddr & 0xFFFF);
    return 1;
}

int x32_flash_map(uint32_t vaddr, uint32_t *flash_off) { return translate(cur(), vaddr, flash_off); }

int x32_cache_flash(uint32_t a, int data, uint32_t *off, uint32_t *cost)
{
    kcore_t *k = cur();
    if (!translate(k, a, off)) return X32_CA_UNMAPPED;
    if (!*k->on) return X32_CA_OFF;
    if ((k->ctrl1 >> region_bit(a)) & 1) return X32_CA_MASKED;
    int hit;
    *cost += touch(k, a, data, 0, 0, &hit);
    return X32_CA_OK;
}

int x32_cache_psram(uint32_t a, uint32_t size, int write, uint32_t *off, uint32_t *cost)
{
    kcore_t *k = cur();
    uint32_t o = a - 0x3F800000u;
    if (!x32_psram_size || o >= x32_psram_size || o + size > x32_psram_size) return X32_CA_UNMAPPED;
    if (!*k->on) return X32_CA_OFF;
    if ((k->ctrl1 >> 3) & 1) return X32_CA_MASKED;
    *off = o;
    int hit;
    if (X32C.psram_wb) {                                  // write-back, write-allocate
        *cost += touch(k, a, 1, 1, write, &hit);
        return X32_CA_OK;
    }
    if (!write) { *cost += touch(k, a, 1, 1, 0, &hit); return X32_CA_OK; }
    // Write-through, no allocate: the store goes to the chip; a cached copy stays valid (its data is the backing array).
    X32S.psram_stores++;
    *cost += psram_cycles(size < 4 ? 4 : size, 1);
    return X32_CA_OK;
}

uint64_t x32_cache_hits(void) { return X32S.i_hits + X32S.d_hits; }
uint64_t x32_cache_misses(void) { return X32S.i_misses + X32S.d_misses; }
