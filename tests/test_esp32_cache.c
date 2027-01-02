// Unit test of the ESP32 cache / flash MMU / PSRAM model (src/esp32/cache32.c) without a CPU.
#include "esp32.h"
#include "x32_internal.h"
#include <assert.h>
#include <string.h>

x32_emu_t XE; x32_costs X32C; bool x32_prof_on;
void x32_prof_cache(int data, int miss) { (void)data; (void)miss; }

void x32_costs_default(x32_costs *c)
{
    memset(c, 0, sizeof *c);
    c->cache_miss = 8; c->cache_size = 32768; c->cache_ways = 2; c->cache_line = 32; c->psram_mhz = 40; c->psram_miss = 8;
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void)
{
    x32_costs_default(&X32C);
    XE.cpu_mhz = 240; XE.apb_mhz = 80; XE.cpu_khz = 240000; XE.apb_khz = 80000; XE.flash_mhz = 40; XE.flash_addr_lines = 2; XE.flash_lines = 2; XE.flash_dummy = 0;
    x32_cache_reset();
    uint32_t off, cost;

    // Unmapped until the MMU table says otherwise (MMU table write through the DPORT window).
    cost = 0; CHECK(x32_cache_flash(0x3F400000u, 1, &off, &cost) == X32_CA_UNMAPPED);
    CHECK(x32_cache_reg_write(0x3FF10000u, 5));
    uint32_t v; CHECK(x32_cache_reg_read(0x3FF10000u, &v) && v == 5);
    cost = 0; CHECK(x32_cache_flash(0x3F400010u, 1, &off, &cost) == X32_CA_OK && off == 0x50010u);
    uint32_t refill = x32_flash_line_cycles();
    CHECK(refill == (152u * 240 + 39) / 40 + 8);                    // DIO at 40 MHz: 152 flash clocks (docs/ESP32.md)
    CHECK(cost == refill);
    cost = 0; x32_cache_flash(0x3F400014u, 1, &off, &cost); CHECK(cost == 0);   // same line: hit
    CHECK(X32S.d_misses == 1 && X32S.d_hits == 1);

    // Instruction bus: entry 64 + 13 maps 0x400D0000.
    CHECK(x32_cache_reg_write(0x3FF10000u + 77 * 4, 2));
    cost = 0; CHECK(x32_cache_flash(0x400D0000u, 0, &off, &cost) == X32_CA_OK && off == 0x20000u && cost == refill);
    CHECK(X32S.i_misses == 1);

    // Region mask: IROM0/IRAM0 bit 0 blocks 0x400D0000, other regions still work.
    CHECK(x32_cache_reg_write(0x3FF00044u, 1));
    cost = 0; CHECK(x32_cache_flash(0x400D0000u, 0, &off, &cost) == X32_CA_MASKED);
    CHECK(x32_cache_flash(0x3F400010u, 1, &off, &cost) == X32_CA_OK);
    CHECK(x32_cache_reg_write(0x3FF00044u, 0));

    // Cache off: access refused. Flush request completes at once and sets flush-done.
    CHECK(x32_cache_reg_write(0x3FF00040u, 0));
    CHECK(x32_cache_flash(0x3F400010u, 1, &off, &cost) == X32_CA_OFF);
    CHECK(x32_cache_reg_write(0x3FF00040u, (1u << 3) | (1u << 4)));
    CHECK(x32_cache_reg_read(0x3FF00040u, &v) && (v & (1u << 5)) && (v & (1u << 3)));
    cost = 0; x32_cache_flash(0x3F400010u, 1, &off, &cost); CHECK(cost == refill);   // flushed: misses again

    // LRU: two ways, 512 sets of 32 B -> addresses 16 KiB apart share a set. Three lines evict the oldest.
    for (int i = 0; i < 3; i++) x32_cache_reg_write(0x3FF10000u + (unsigned)(1 + i) * 4, 10 + i);
    x32_cache_flush();
    uint32_t a0 = 0x3F400000u + 0x10000u, a1 = a0 + 0x4000u, a2 = a0 + 0x8000u;   // same set; pages 1 (page value 10) etc.
    x32_cache_reg_write(0x3FF10000u + 1 * 4, 10);
    for (int i = 0; i < 64; i++) x32_cache_reg_write(0x3FF10000u + (unsigned)i * 4, (uint32_t)i);
    uint64_t m0 = X32S.d_misses;
    cost = 0;
    x32_cache_flash(a0, 1, &off, &cost); x32_cache_flash(a1, 1, &off, &cost); x32_cache_flash(a0, 1, &off, &cost);   // a0 is MRU
    x32_cache_flash(a2, 1, &off, &cost);                                                                        // evicts a1
    CHECK(X32S.d_misses == m0 + 3 && X32S.evictions == 1);
    cost = 0; x32_cache_flash(a0, 1, &off, &cost); CHECK(cost == 0);
    x32_cache_flash(a1, 1, &off, &cost); CHECK(cost > 0);

    // APP core has its own table and starts with the cache off.
    x32_core = 1;
    CHECK(x32_cache_flash(0x3F400010u, 1, &off, &cost) == X32_CA_UNMAPPED);
    CHECK(x32_cache_reg_write(0x3FF12000u, 7) && x32_cache_reg_write(0x3FF0005Cu, 0));
    CHECK(x32_cache_flash(0x3F400010u, 1, &off, &cost) == X32_CA_OFF);
    CHECK(x32_cache_reg_write(0x3FF00058u, 1u << 3));
    CHECK(x32_cache_flash(0x3F400010u, 1, &off, &cost) == X32_CA_OK && off == 0x70010u);
    x32_core = 0;

    // PSRAM: absent until added; refill from 0x3F800000; write-through stores cost a transaction; write-back dirties lines.
    CHECK(x32_cache_psram(0x3F800000u, 4, 0, &off, &cost) == X32_CA_UNMAPPED);
    CHECK(x32_psram_init(0x100000) == 0);
    x32_cache_flush();
    cost = 0; CHECK(x32_cache_psram(0x3F800040u, 4, 0, &off, &cost) == X32_CA_OK && off == 0x40);
    CHECK(cost == x32_psram_line_cycles() && x32_psram_line_cycles() == (79u * 240 + 39) / 40 + 8);   // 2+6+5+64+2 clocks at 40 MHz
    cost = 0; x32_cache_psram(0x3F800044u, 4, 1, &off, &cost);
    CHECK(cost == (18u * 240 + 39) / 40 + 8 && X32S.psram_stores == 1);                                // 2+6+0+8+2 clocks
    CHECK(x32_cache_psram(0x3F900000u, 4, 0, &off, &cost) == X32_CA_UNMAPPED);                          // past 1 MiB
    X32C.psram_wb = 1; x32_cache_flush();
    cost = 0; x32_cache_psram(0x3F800000u, 4, 1, &off, &cost);                                          // write-allocate
    CHECK(cost == x32_psram_line_cycles());
    x32_cache_psram(0x3F800000u + 0x4000u, 4, 0, &off, &cost);
    cost = 0; x32_cache_psram(0x3F800000u + 0x8000u, 4, 0, &off, &cost);                                // evicts the dirty line
    CHECK(X32S.writebacks == 1 && cost > x32_psram_line_cycles());
    X32C.psram_mhz = 80;
    CHECK(x32_psram_line_cycles() == (79u * 240 + 79) / 80 + 8);

    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("esp32 cache: ok");
    return 0;
}
