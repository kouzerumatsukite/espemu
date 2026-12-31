// ESP32 SPI / I2S / DMA models against a fake host (flat memory, manual clock, 480 MHz ticks, APB 80 MHz).
#include "components/esp32_dma.h"
#include "components/esp32_spi.h"
#include "components/esp32_i2s.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static uint8_t mem[0x10000];                    // addresses 0x3FFB0000..0x3FFBFFFF
#define MB 0x3FFB0000u
static uint64_t tick;
static int irq_level[64];
static uint32_t rd(void *c, uint32_t a) { (void)c; uint32_t v; memcpy(&v, mem + (a - MB), 4); return v; }
static void wr(void *c, uint32_t a, uint32_t v) { (void)c; memcpy(mem + (a - MB), &v, 4); }
static uint64_t now(void *c) { (void)c; return tick; }
static uint64_t apb(void *c, uint64_t n) { (void)c; return n * 6; }   // 480 MHz / 80 MHz
static void irq(void *c, int src, int lvl) { (void)c; irq_level[src] = lvl; }
static const struct esp32_host H = { .tick_hz = 480000000ull, .rd32 = rd, .wr32 = wr, .now = now, .apb_to_ticks = apb, .irq = irq };

static uint8_t got[256]; static int ngot;
static uint64_t got_tick[256];
static uint32_t slave(void *c, int phase, uint32_t out, int w, uint64_t t)
{
    (void)c; (void)w;
    if (phase == 2 && ngot < 256) { got_tick[ngot] = t; got[ngot++] = (uint8_t)out; }
    return phase == 3 ? 0xA5 : 0xFF;
}

static void run_until_idle(struct esp32_spi *s)
{
    uint64_t d = esp32_spi_due(s);
    if (d != UINT64_MAX) { tick = d; esp32_spi_event(s, tick); }
}

static void test_spi_cpu(void)
{
    struct esp32_spi s;
    esp32_spi_init(&s, 3, &H);
    esp32_spi_set_slave(&s, slave, NULL);
    ngot = 0; tick = 1000;
    // 40 MHz: CLKDIV_PRE=0, CLKCNT_N=1, H=0, L=1 -> 2 APB per bit
    esp32_spi_write(&s, 0x18, (0u << 18) | (1u << 12) | (0u << 6) | 1u);
    esp32_spi_write(&s, 0x1C, 1u << 27);                       // MOSI phase only, byte order little
    esp32_spi_write(&s, 0x28, 24 - 1);
    esp32_spi_write(&s, 0x80, 0x00CCBBAAu);
    esp32_spi_write(&s, 0x00, 1u << 18);
    CHECK(esp32_spi_read(&s, 0x00) & (1u << 18));
    CHECK(ngot == 3 && got[0] == 0xAA && got[1] == 0xBB && got[2] == 0xCC);
    uint64_t want = (ESP32_SPI_START_APB + 24 * 2) * 6;
    CHECK(esp32_spi_due(&s) == 1000 + want);
    CHECK(esp32_spi_transfer_apb(&s) == ESP32_SPI_START_APB + 48);
    CHECK(got_tick[1] - got_tick[0] == 8 * 2 * 6);
    run_until_idle(&s);
    CHECK(!(esp32_spi_read(&s, 0x00) & (1u << 18)));
    CHECK(esp32_spi_read(&s, 0x38) & (1u << 4));
    // CLK_EQU_SYSCLK: 80 MHz
    esp32_spi_write(&s, 0x18, 1u << 31);
    CHECK(esp32_spi_transfer_apb(&s) == ESP32_SPI_START_APB + 24);
    // big-endian word order, 16 bits
    ngot = 0;
    esp32_spi_write(&s, 0x1C, (1u << 27) | (1u << 10));
    esp32_spi_write(&s, 0x28, 15);
    esp32_spi_write(&s, 0x80, 0x12345678u);
    esp32_spi_write(&s, 0x00, 1u << 18);
    CHECK(ngot == 2 && got[0] == 0x12 && got[1] == 0x34);
    run_until_idle(&s);
}

static void test_spi_cmd_addr_read(void)
{
    struct esp32_spi s;
    esp32_spi_init(&s, 2, &H);
    esp32_spi_set_slave(&s, slave, NULL);
    esp32_spi_write(&s, 0x18, 1u << 31);
    esp32_spi_write(&s, 0x1C, (1u << 31) | (1u << 30) | (1u << 29) | (1u << 28));   // cmd, addr, dummy, miso
    esp32_spi_write(&s, 0x24, (7u << 28) | 0x03);
    esp32_spi_write(&s, 0x20, (23u << 26) | 7);                                     // 24-bit address, 8 dummy
    esp32_spi_write(&s, 0x2C, 31);                                                  // 32 bits in
    CHECK(esp32_spi_transfer_apb(&s) == ESP32_SPI_START_APB + 8 + 24 + 8 + 32);
    esp32_spi_write(&s, 0x00, 1u << 18);
    CHECK(esp32_spi_read(&s, 0x80) == 0xA5A5A5A5u);
    tick = esp32_spi_due(&s); esp32_spi_event(&s, tick);
}

static void put_desc(uint32_t a, uint32_t size, uint32_t len, int eof, uint32_t buf, uint32_t next)
{
    wr(0, a, size | len << 12 | (eof ? LLDESC_EOF : 0) | LLDESC_OWNER);
    wr(0, a + 4, buf); wr(0, a + 8, next);
}

static void test_spi_dma(void)
{
    struct esp32_spi s;
    esp32_spi_init(&s, 3, &H);
    esp32_spi_set_slave(&s, slave, NULL);
    ngot = 0; tick = 5000;
    for (int i = 0; i < 100; i++) mem[0x1000 + i] = (uint8_t)i;
    put_desc(MB + 0x100, 64, 64, 0, MB + 0x1000, MB + 0x110);
    put_desc(MB + 0x110, 64, 36, 1, MB + 0x1040, 0);
    esp32_spi_write(&s, 0x18, 1u << 31);
    esp32_spi_write(&s, 0x1C, 1u << 27);
    esp32_spi_write(&s, 0x28, 800 - 1);
    esp32_spi_write(&s, 0x110, 1u << 5);                                             // OUT_TOTAL_EOF enable
    esp32_spi_write(&s, 0x104, (1u << 29) | ((MB + 0x100) & 0xFFFFF));                              // OUT_LINK start
    esp32_spi_write(&s, 0x00, 1u << 18);
    CHECK(ngot == 100 && got[0] == 0 && got[99] == 99);
    CHECK(!irq_level[ESP32_SPI_VSPI_IRQ]);
    run_until_idle(&s);
    CHECK(irq_level[ESP32_SPI_VSPI_IRQ]);
    CHECK(esp32_spi_read(&s, 0x114) & (1u << 5));
    CHECK(!(rd(0, MB + 0x100) & LLDESC_OWNER));                                     // owner given back
    esp32_spi_write(&s, 0x11C, 0xFFFFFFFFu);
    CHECK(!irq_level[ESP32_SPI_VSPI_IRQ]);
}

static int ns; static uint32_t samp[1024]; static uint64_t samp_t[1024];
static void sink(void *c, int ch, uint32_t v, int bits, uint64_t t)
{
    (void)c; (void)bits; (void)ch;
    if (ns < 1024) { samp[ns] = v; samp_t[ns++] = t; }
}

static void test_i2s_tx(void)
{
    struct esp32_i2s s;
    esp32_i2s_init(&s, 0, &H);
    esp32_i2s_set_sink(&s, sink, NULL);
    tick = 100000; ns = 0;
    for (int i = 0; i < 256; i++) wr(0, MB + 0x2000 + 4 * i, (uint32_t)((2 * i + 1) << 16 | (2 * i)));   // L=2i, R=2i+1
    put_desc(MB + 0x200, 1024, 1024, 1, MB + 0x2000, 0);
    // I2S_CLK = 160 MHz / 5 = 32 MHz; BCK = /2 = 16 MHz?? use N=5, TX_BCK_DIV 4 -> 8 MHz, 16 bit -> 250 kHz channel, 2 ch
    esp32_i2s_write(&s, 0xAC, 5);                                                    // CLKM_DIV_NUM 5, A=B=0
    esp32_i2s_write(&s, 0xB0, 4 | (16u << 12) | (16u << 18));                       // TX_BCK_DIV 4, TX/RX_BITS_MOD 16
    esp32_i2s_write(&s, 0x14, 1u << 16);                                             // OUT_TOTAL_EOF enable
    esp32_i2s_write(&s, 0x30, (1u << 29) | ((MB + 0x200) & 0xFFFFF));
    esp32_i2s_write(&s, 0x08, 1u << 4);
    uint64_t word = esp32_i2s_word_ticks_fp(&s, 1) >> 16;
    CHECK(word == 480 * 5 * 4 * 16 * 2 / 160);                                       // 480 ticks/us * (5*4*32 clocks) / 160 MHz
    tick += 20 * word;
    esp32_i2s_event(&s, tick);
    CHECK(ns >= 40 && samp[0] == 0 && samp[1] == 1 && samp[2] == 2);
    CHECK(samp_t[2] - samp_t[0] == word);
    tick += 300 * word;
    esp32_i2s_event(&s, tick);
    CHECK(ns == 512 && samp[511] == 511);
    CHECK(irq_level[ESP32_I2S0_IRQ]);
    CHECK(esp32_i2s_read(&s, 0x10) & (1u << 16));
}

static uint32_t src(void *c, int ch, int bits, uint64_t t) { (void)c; (void)bits; (void)t; return ch ? 0x2222 : 0x1111; }

static void test_i2s_rx(void)
{
    struct esp32_i2s s;
    esp32_i2s_init(&s, 1, &H);
    esp32_i2s_set_source(&s, src, NULL);
    tick = 1000;
    put_desc(MB + 0x300, 64, 0, 0, MB + 0x3000, 0);
    esp32_i2s_write(&s, 0xAC, 5);
    esp32_i2s_write(&s, 0xB0, (4 << 6) | (16u << 12) | (16u << 18));
    esp32_i2s_write(&s, 0x24, 4);                                                    // EOF after 4 words
    esp32_i2s_write(&s, 0x34, (1u << 29) | ((MB + 0x300) & 0xFFFFF));
    esp32_i2s_write(&s, 0x08, 1u << 5);
    tick += 10 * (esp32_i2s_word_ticks_fp(&s, 0) >> 16);
    esp32_i2s_event(&s, tick);
    CHECK(rd(0, MB + 0x3000) == 0x22221111u);
    CHECK((rd(0, MB + 0x300) >> 12 & 0xFFF) == 16 && !(rd(0, MB + 0x300) & LLDESC_OWNER));
}

int main(void)
{
    test_spi_cpu();
    test_spi_cmd_addr_read();
    test_spi_dma();
    test_i2s_tx();
    test_i2s_rx();
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    puts("esp32_periph: ok");
    return 0;
}
