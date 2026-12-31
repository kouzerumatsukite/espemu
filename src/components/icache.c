#include "soc_internal.h"
#include "storage_trace.h"
#include "components/icache.h"
#include "components/spi0_flash.h"

// ---------------------------------------------------------------- flash instruction cache
icache_t IC = { .model = 1, .spi_emu = 1, .ways = 1, .last_line = ~0u };

static uint8_t *icache_way(unsigned w) { return mem_iram + (w ? ICACHE_WAY1_OFF : ICACHE_WAY0_OFF); }

void icache_flush(void)
{
    memset(IC.tag, 0, sizeof IC.tag);
    memset(IC.victim, 0, sizeof IC.victim);
    IC.last_line = ~0u;
}

// One 32-byte line read over SPI: command, address (+ mode/dummy) and 256 data bits, by the image header's flash mode
// (byte 2: QIO 0xEB, QOUT 0x6B, DIO 0xBB, DOUT 0x3B) and SPI clock (byte 3 low nibble: 40, 26.7, 20, 80 MHz).
static uint32_t icache_miss_ticks(void)
{
    static const uint32_t clocks[4] = { 8 + 6 + 2 + 4 + 64, 8 + 24 + 8 + 64, 8 + 12 + 4 + 128, 8 + 24 + 8 + 128 };
    // Mode comes from SPI0_CTRL (set by the boot ROM from the header, guest may change it); the clock from SPI0_CLOCK once written.
    uint32_t ctrl = peri[SPI0_CTRL_REG];
    uint32_t mode = (ctrl & (1u << 24)) ? 0 : (ctrl & (1u << 20)) ? 1 : (ctrl & (1u << 23)) ? 2 : 3;
    if (!(ctrl & ((1u << 24) | (1u << 20) | (1u << 23) | (1u << 14)))) return apb_to_ticks(((ctrl & (1u << 13)) ? 8 + 24 + 8 + 256 : 8 + 24 + 256) * spi0_clock_div());
    uint32_t div = spi0_clock_div();                                                    // APB clocks per SPI clock
    return apb_to_ticks((uint64_t)clocks[mode] * div);
}

void icache_sync(void)
{
    uint8_t ways = (dport[0x24 / 4] & 0x10) ? 2 : 1;
    if (ways != IC.ways) icache_flush();
    IC.ways = ways;
    IC.enabled = (dport[0x0C / 4] >> 8) & 1;
    IC.last_line = ~0u;
    IC.miss_ticks = icache_miss_ticks();
}

static void icache_refused(uint32_t a)
{
    IC.fault = 1;
    if (IC.refused++ < 16)
        ev_log("flash read at %08x (pc %08x) while the flash cache is disabled: on hardware this crashes; "
               "code and data used around Cache_Read_Disable (flash writes, ISRs) must be in IRAM/DRAM", a, C.pc);
}

// The cached copy of the line holding flash address a (refilled on a miss, which stalls the CPU).
// NULL when the cache is off (IC.fault set) or the line lies past the end of flash.
static const uint8_t *icache_line(uint32_t a, int data)
{
    if (!IC.enabled) { icache_refused(a); return NULL; }
    uint32_t off = a - FLASHMAP_BASE, line = off >> 5, set = line & (ICACHE_SETS - 1), tag = line | 0x80000000u;
    for (unsigned w = 0; w < IC.ways; w++)
        // A hit leaves the replacement state alone (FIFO / alternate way); measured with hwtest10 + hwtest15.
        if (IC.tag[w][set] == tag) { ic_prof_hit(data); line_prof_icache(a, data, 0); return icache_way(w) + set * ICACHE_LINE; }
    uint32_t fo = E.flash_map_off + (off & ~(ICACHE_LINE - 1));
    if (!E.flash || fo >= E.flash_size) return NULL;
    unsigned w = IC.ways > 1 ? IC.victim[set] : 0;
    uint8_t *dst = icache_way(w) + set * ICACHE_LINE;
    if (__builtin_expect(IC.spi_emu, 0)) {
        uint32_t tpc_spi = (uint32_t)apb_to_ticks(spi0_clock_div());
        spi0_icache_read(fo, dst, ICACHE_LINE, E.tick, tpc_spi);
        IC.spi_xfers++;
        IC.spi_bytes += ICACHE_LINE;
        if (data) IC.data_spi_xfers++;
    } else {
        uint32_t n = E.flash_size - fo < ICACHE_LINE ? E.flash_size - fo : ICACHE_LINE;
        memcpy(dst, E.flash + fo, n);
        memset(dst + n, 0xFF, ICACHE_LINE - n);
    }
    IC.tag[w][set] = tag;
    IC.victim[set] = (uint8_t)(w ^ 1);         // next fill of this set goes to the other way
    IC.last_line = ~0u;                 // the refill may have evicted the CPU's fast-path line
    IC.misses++;
    storage_refill(fo,data);
    if (data) IC.data_misses++;
    ic_prof_miss(data);
    line_prof_icache(a, data, 1);
    IC.stall_ticks += IC.miss_ticks;
    E.tick += IC.miss_ticks;
    E.cycles += IC.miss_ticks / E.tpc;  // CCOUNT keeps counting while the core waits
    return dst;
}

const uint8_t *icache_fetch(uint32_t pc)
{
    static uint8_t span[4];
    IC.fault = 0;
    const uint8_t *p = icache_line(pc, 0);
    if (!p) return NULL;
    uint32_t o = pc & (ICACHE_LINE - 1);
    // Instructions are 2 or 3 bytes (narrow when op0 has bit 3 set); only one that spills over needs the next line.
    if (o <= ICACHE_LINE - 3 || (o == ICACHE_LINE - 2 && (p[o] & 8))) {
        IC.last_line = (pc - FLASHMAP_BASE) >> 5;
        IC.last_ptr = p;
        return p + o;
    }
    memcpy(span, p + o, ICACHE_LINE - o);
    const uint8_t *q = icache_line(pc + ICACHE_LINE - o, 0);
    if (!q) return NULL;
    memcpy(span + (ICACHE_LINE - o), q, 4 - (ICACHE_LINE - o));
    return span;
}

uint32_t icache_ld32(uint32_t a, int *ok)
{
    IC.fault = 0;
    const uint8_t *p = icache_line(a, 1);
    if (!p) { if (IC.fault) *ok = 0; return 0xFFFFFFFFu; }
    uint32_t o = a & (ICACHE_LINE - 1);
    if (o <= ICACHE_LINE - 4) return rd32le(p + o);
    // Unaligned word across lines (byte/halfword loads go through here too): the tail comes from the next line if it
    // is cached, without refilling it for bytes the caller will drop.
    uint8_t b[4];
    memcpy(b, p + o, ICACHE_LINE - o);
    uint32_t next = ((a - FLASHMAP_BASE) >> 5) + 1, set = next & (ICACHE_SETS - 1);
    const uint8_t *q = NULL;
    for (unsigned w = 0; w < IC.ways; w++) if (IC.tag[w][set] == (next | 0x80000000u)) q = icache_way(w) + set * ICACHE_LINE;
    if (q) memcpy(b + ICACHE_LINE - o, q, o - (ICACHE_LINE - 4));
    else memset(b + ICACHE_LINE - o, 0xFF, o - (ICACHE_LINE - 4));
    return rd32le(b);
}

uint32_t load_fault_cause(uint32_t a)
{
    return IC.model && IC.fault && a - FLASHMAP_BASE < FLASHMAP_SIZE ? EXC_LOADSTORE_ERR : EXC_LOAD_PROHIB;
}

