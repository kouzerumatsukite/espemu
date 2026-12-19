// I2S + SLC DMA: FIFO ports, word timing, descriptor chains in both directions, interrupts.
#include "../src/components/clock.h"
#include "../src/components/gpio.h"
#include "emu.h"
#include <stdio.h>
#include <string.h>

static int failures;
static uint8_t flash[4096];
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #e); failures++; } } while (0)
#define I2S 0x60000E00u
#define SLC 0x60000B00u
#define BUF 0x3FFE9000u
#define DESC 0x3FFE8000u
#define CONF_CLK(clkm, bck, bits) (((bck) << 22) | ((clkm) << 16) | (((bits) & 0xF) << 12))
#define WORD_TICKS (2u * 3u * 16u * 2u)            // clkm 2, bck 3, 16 bit: 192 ticks per word

static uint32_t sunk[512];
static unsigned nsunk;
static uint64_t sunk_tick[512];
static void sink(uint32_t w, uint64_t t) { if (nsunk < 512) { sunk[nsunk] = w; sunk_tick[nsunk++] = t; } }
static uint32_t rx_counter;
static uint32_t source(void) { return 0xA0000000u + rx_counter++; }

static void reset(void)
{
    memset(&E, 0, sizeof E);
    E.flash = flash; E.flash_size = sizeof flash;
    E.tpc = 2; E.tpc_fp = 2u<<16; E.cpu_khz = E.apb_khz = 80000; E.cpu_mhz = 80;
    E.slice_end = E.ccomp_tick = UINT64_MAX;
    cpu_reset(); clock_set_reset_khz(80000); soc_power_on(); soc_schedule();
    nsunk = 0; rx_counter = 0;
    i2s_tx_sink = sink; i2s_rx_source = source;
}

static void run_words(unsigned n) { E.tick += (uint64_t)n * WORD_TICKS; soc_events(); soc_schedule(); }

static void desc(uint32_t addr, uint32_t blocksize, uint32_t datalen, int eof, int owner, uint32_t buf, uint32_t next)
{
    mem_st32(addr, blocksize | (datalen << 12) | ((uint32_t)eof << 30) | ((uint32_t)owner << 31));
    mem_st32(addr + 4, buf);
    mem_st32(addr + 8, next);
}

static void cpu_tx(void)
{
    reset();
    mem_st32(I2S + 0x08, CONF_CLK(2, 3, 0));
    CHECK(mem_ld32(I2S + 0x08) == CONF_CLK(2, 3, 0));
    for (uint32_t i = 0; i < 3; i++) mem_st32(I2S + 0x00, 0x11110000u + i);
    mem_st32(I2S + 0x14, 1u << 5);                                   // TX_REMPTY enable
    mem_st32(I2S + 0x08, CONF_CLK(2, 3, 0) | (1u << 8) | 0xF);       // TX_START plus reset pulses on a clean FIFO
    CHECK(!(mem_ld32(I2S + 0x08) & 0xF));                            // reset bits read back clear
    CHECK(i2s_word_ticks() == WORD_TICKS);
    run_words(1);
    CHECK(nsunk == 1 && sunk[0] == 0);                               // reset pulse emptied the FIFO: underrun sends silence
    CHECK(mem_ld32(I2S + 0x0C) & (1u << 5));
    CHECK(E.irq_lines & (1u << INUM_SLC));
    mem_st32(I2S + 0x18, 1u << 5);
    CHECK(!(E.irq_lines & (1u << INUM_SLC)));
    for (uint32_t i = 0; i < 3; i++) mem_st32(I2S + 0x00, 0x11110000u + i);
    uint64_t t0 = E.tick;
    run_words(3);
    CHECK(nsunk >= 3 && sunk[nsunk - 3] == 0x11110000u && sunk[nsunk - 1] == 0x11110002u);
    CHECK(sunk_tick[nsunk - 2] - sunk_tick[nsunk - 3] == WORD_TICKS);
    CHECK(sunk_tick[nsunk - 3] > t0 - WORD_TICKS);
    run_words(2);
    CHECK(I2S_STATS.tx_underruns >= 3);
    CHECK(sunk[nsunk - 1] == 0x11110002u);
    mem_st32(I2S + 0x08, CONF_CLK(2, 3, 0));                         // stop
    uint64_t n = I2S_STATS.tx_words;
    run_words(5);
    CHECK(I2S_STATS.tx_words == n);
}

static void cpu_rx(void)
{
    reset();
    mem_st32(I2S + 0x08, CONF_CLK(2, 3, 0) | (1u << 9));
    run_words(4);
    CHECK(mem_ld32(I2S + 0x04) == 0xA0000000u);
    CHECK(mem_ld32(I2S + 0x04) == 0xA0000001u);
    run_words(200);                                                  // FIFO overruns
    CHECK(mem_ld32(I2S + 0x0C) & (1u << 2));
    CHECK(I2S_STATS.rx_overruns > 0);
}

static void dma_tx(void)
{
    reset();
    for (unsigned i = 0; i < 16; i++) mem_st32(BUF + i * 4, 0xC0DE0000u + i);
    desc(DESC, 32, 32, 0, 1, BUF, DESC + 16);                        // 8 words
    desc(DESC + 16, 32, 32, 1, 1, BUF + 32, 0);                      // 8 words, eof, end of chain
    mem_st32(I2S + 0x20, 1u << 12);                                  // DSCR_EN
    mem_st32(SLC + 0x0C, (1u << 17) | (1u << 16));                   // RX_EOF + RX_DONE enable
    mem_st32(SLC + 0x24, (1u << 29) | (DESC & 0xFFFFF));             // RX link start
    CHECK(mem_ld32(SLC + 0x04) & (1u << 8));                         // RX_START
    mem_st32(I2S + 0x08, CONF_CLK(2, 3, 0) | (1u << 8));
    run_words(17);
    CHECK(nsunk >= 16);
    for (unsigned i = 0; i < 16 && i < nsunk; i++) CHECK(sunk[i] == 0xC0DE0000u + i);
    CHECK(I2S_STATS.rxlink_desc == 2);
    CHECK(!(mem_ld32(DESC) >> 31) && !(mem_ld32(DESC + 16) >> 31));  // owner handed back
    CHECK(mem_ld32(SLC + 0x04) & (1u << 17));
    CHECK(mem_ld32(SLC + 0x48) == DESC + 16);                        // RX_EOF_DES_ADDR
    CHECK(E.irq_lines & (1u << INUM_SLC));
    mem_st32(SLC + 0x10, 0xFFFFFFFFu);
    CHECK(!(E.irq_lines & (1u << INUM_SLC)));
    CHECK(I2S_STATS.tx_underruns > 0);                               // chain ended: silence
}

static void dma_tx_owner_error(void)
{
    reset();
    desc(DESC, 16, 16, 1, 1, BUF, DESC + 16);
    desc(DESC + 16, 16, 16, 1, 0, BUF, 0);                           // CPU-owned: DMA must stop with an error
    mem_st32(I2S + 0x20, 1u << 12);
    mem_st32(SLC + 0x24, (1u << 29) | (DESC & 0xFFFFF));
    mem_st32(I2S + 0x08, CONF_CLK(2, 3, 0) | (1u << 8));
    run_words(10);
    CHECK(mem_ld32(SLC + 0x04) & (1u << 20));                        // RX_DSCR_ERR
    CHECK(I2S_STATS.rxlink_desc == 1);
}

static void dma_rx(void)
{
    reset();
    desc(DESC, 16, 0, 0, 1, BUF, DESC + 16);                         // capacity 16 bytes = 4 words
    desc(DESC + 16, 8, 0, 0, 1, BUF + 16, 0);
    mem_st32(I2S + 0x20, 1u << 12);
    mem_st32(SLC + 0x0C, 1u << 15);
    mem_st32(SLC + 0x28, (1u << 29) | (DESC & 0xFFFFF));             // TX link start
    mem_st32(I2S + 0x08, CONF_CLK(2, 3, 0) | (1u << 9));
    run_words(8);
    for (unsigned i = 0; i < 4; i++) CHECK(mem_ld32(BUF + i * 4) == 0xA0000000u + i);
    CHECK(mem_ld32(BUF + 16) == 0xA0000004u && mem_ld32(BUF + 20) == 0xA0000005u);
    CHECK(((mem_ld32(DESC) >> 12) & 0xFFF) == 16 && (mem_ld32(DESC) >> 30) == 1);   // datalen, eof set, owner cleared
    CHECK(((mem_ld32(DESC + 16) >> 12) & 0xFFF) == 8);
    CHECK(mem_ld32(SLC + 0x4C) == DESC + 16);                        // TX_EOF_DES_ADDR
    CHECK(mem_ld32(SLC + 0x04) & (1u << 15));
    CHECK(I2S_STATS.txlink_desc == 2);
    CHECK(mem_ld32(SLC + 0x04) & (1u << 21));                        // TX_DSCR_EMPTY: no more descriptors
}

static void clock_dividers(void)
{
    reset();
    mem_st32(I2S + 0x08, CONF_CLK(1, 1, 0));
    CHECK(i2s_word_ticks() == 32);
    mem_st32(I2S + 0x08, CONF_CLK(0, 0, 0));                         // zero dividers behave as 1
    CHECK(i2s_word_ticks() == 32);
    mem_st32(I2S + 0x08, CONF_CLK(5, 4, 8));
    CHECK(i2s_word_ticks() == 5u * 4 * 8 * 2);
    reset();
    mem_st32(I2S + 0x08, CONF_CLK(1, 1, 0) | (1u << 8));
    CHECK(i2s_slc_due() != UINT64_MAX);
    mem_st32(I2S + 0x08, CONF_CLK(1, 1, 0));
    CHECK(i2s_slc_due() == UINT64_MAX);
}

static void tx_pins_and_pipeline(void)
{
    reset();
    // IOMUX function 1: GPIO15 = BCK (0x810), GPIO2 = WS (0x838), GPIO3 = DATA (0x814)
    mem_st32(0x60000810u, 1u << 4);
    mem_st32(0x60000838u, 1u << 4);
    mem_st32(0x60000814u, 1u << 4);
    CHECK(((level_now >> 15) & 1) == 0 && ((level_now >> 2) & 1) == 0 && ((level_now >> 3) & 1) == 0);

    mem_st32(I2S + 0x00, 0x5A5A0034u);
    mem_st32(I2S + 0x00, 0xA5A50134u);
    mem_st32(I2S + 0x08, CONF_CLK(10, 16, 0) | (1u << 8));           // 1 MHz BCK: 160 ticks/BCK, 80 ticks/half-BCK

    uint8_t ws_s[160], dat_s[160];
    int nr = 0;
    for (int s = 0; s < 320; s++) {
        uint32_t pb = (level_now >> 15) & 1, pw = (level_now >> 2) & 1, pd = (level_now >> 3) & 1;
        E.tick += 80;
        soc_events();
        soc_schedule();
        uint32_t b = (level_now >> 15) & 1, w = (level_now >> 2) & 1, d = (level_now >> 3) & 1;
        CHECK(b == (pb ^ 1));
        if (b == 1) {
            CHECK(w == pw && d == pd);                               // WS/DATA only change on BCK falling edges
            ws_s[nr] = (uint8_t)w;
            dat_s[nr] = (uint8_t)d;
            nr++;
        }
    }
    CHECK(nr == 160);
    for (int i = 0; i < 64; i++) {
        CHECK(dat_s[i] == 0);                                        // cold-start tx_shift (0) + tx_hold (0)
        CHECK(ws_s[i] == ((i % 32) >= 16 ? 1 : 0));
    }
    const uint32_t want[3] = { 0x5A5A0034u, 0xA5A50134u, 0xA5A50134u };
    for (int w = 0; w < 3; w++) {
        uint32_t got = 0;
        for (int i = 0; i < 32; i++) {
            int idx = 64 + w * 32 + i;
            CHECK(ws_s[idx] == (i >= 16 ? 1 : 0));
            got = (got << 1) | dat_s[idx];
        }
        CHECK(got == want[w]);
    }

    // Advance 5 extra rises (10 half-steps), stop mid-word, reset FIFO + tx_hold while stopped, push 0xCAFEBEEF.
    for (int s = 0; s < 10; s++) { E.tick += 80; soc_events(); soc_schedule(); }
    mem_st32(I2S + 0x08, CONF_CLK(10, 16, 0));                       // TX_START = 0
    mem_st32(I2S + 0x08, 0xFu);                                      // resets FIFO + tx_hold, keeps stopped tx_shift/bit_idx
    mem_st32(I2S + 0x08, 0);
    mem_st32(I2S + 0x08, CONF_CLK(10, 16, 0));
    mem_st32(I2S + 0x00, 0xCAFEBEEFu);
    mem_st32(I2S + 0x08, CONF_CLK(10, 16, 0) | (1u << 8));

    uint8_t ws2[91], dat2[91];
    nr = 0;
    for (int s = 0; s < 182; s++) {
        uint32_t pb = (level_now >> 15) & 1, pw = (level_now >> 2) & 1, pd = (level_now >> 3) & 1;
        E.tick += 80;
        soc_events();
        soc_schedule();
        uint32_t b = (level_now >> 15) & 1, w = (level_now >> 2) & 1, d = (level_now >> 3) & 1;
        CHECK(b == (pb ^ 1));
        if (b == 1) {
            CHECK(w == pw && d == pd);
            ws2[nr] = (uint8_t)w;
            dat2[nr] = (uint8_t)d;
            nr++;
        }
    }
    CHECK(nr == 91);
    // 27 remaining bits of 0xA5A50134 (bits 26..0)
    for (int i = 0; i < 27; i++) {
        CHECK(dat2[i] == ((0xA5A50134u >> (26 - i)) & 1u));
        CHECK(ws2[i] == ((5 + i) >= 16 ? 1 : 0));
    }
    // 32 zero bits (cleared tx_hold)
    for (int i = 0; i < 32; i++) {
        CHECK(dat2[27 + i] == 0);
        CHECK(ws2[27 + i] == (i >= 16 ? 1 : 0));
    }
    // Then 0xCAFEBEEF
    uint32_t got = 0;
    for (int i = 0; i < 32; i++) {
        CHECK(ws2[59 + i] == (i >= 16 ? 1 : 0));
        got = (got << 1) | dat2[59 + i];
    }
    CHECK(got == 0xCAFEBEEFu);
}

int main(void)
{
    cpu_tx(); cpu_rx(); dma_tx(); dma_tx_owner_error(); dma_rx(); clock_dividers(); tx_pins_and_pipeline();
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    puts("i2s_slc: ok");
    return 0;
}
