// esp32emu: VSPI register sequences from "firmware" (x32_peri_write) drive an ILI9341 through the shared tft_spi model,
// with the transfer time visible in XE.tick and SPI_USR. DMA fill uses descriptors in SRAM.
#include "esp32.h"
#include "x32_internal.h"
#include "emu.h"
#include "components/esp32_spi.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

int x32_display_option(const char *name, const char *val, st7735_cfg_t *cfg, int *bus);
void x32_display_attach(st7735_cfg_t *cfg, int bus);
extern uint64_t x32_spi_bytes(int n);

#define VSPI 0x3FF65000u
#define GPIO_OUT_W1TS 0x3FF44008u
#define GPIO_OUT_W1TC 0x3FF4400Cu
#define GPIO_EN_W1TS  0x3FF44024u
#define DC 2
#define CS 5

static void w(uint32_t a, uint32_t v) { x32_peri_write(a, v, 0); }
static uint32_t r(uint32_t a) { return x32_peri_read(a, 0); }

// One blocking byte on VSPI: 80 MHz clock, MOSI only.
static void send_byte(uint8_t b, int dc)
{
    w(dc ? GPIO_OUT_W1TS : GPIO_OUT_W1TC, 1u << DC);
    w(VSPI + 0x18, 1u << 31);
    w(VSPI + 0x1C, 1u << 27);
    w(VSPI + 0x28, 7);
    w(VSPI + 0x80, b);
    w(VSPI + 0x00, 1u << 18);
    while (r(VSPI + 0x00) & (1u << 18)) XE.tick += 6;        // poll like a driver: 1 APB cycle between reads
}

int main(void)
{
    XE.xtal_mhz = 40;
    x32_set_clock(240, 80);
    x32_mem_reset();
    x32_peri_reset();
    st7735_cfg_t cfg; int bus = 3;
    memset(&cfg, 0, sizeof cfg);
    cfg.w = 240; cfg.h = 320; cfg.dc_pin = DC; cfg.cs_pin = CS; cfg.bl_pin = -1;
    CHECK(x32_display_option("--tft-spi", "vspi", &cfg, &bus));
    CHECK(x32_display_option("--tft-controller", "ili9341", &cfg, &bus));
    x32_display_attach(&cfg, bus);
    w(GPIO_EN_W1TS, (1u << DC) | (1u << CS));
    w(GPIO_OUT_W1TS, 1u << CS);
    CHECK(x32_spi_bytes(1) == 0);

    // CS high: bytes go nowhere
    send_byte(0x2C, 0);
    CHECK(tft_spi_pixel_count() == 0);
    w(GPIO_OUT_W1TC, 1u << CS);

    uint64_t t0 = XE.tick;
    send_byte(0x36, 0); send_byte(0x08, 1);                    // MADCTL BGR
    CHECK(XE.tick - t0 >= 2 * (ESP32_SPI_START_APB + 8) * 6);   // each byte takes at least its clocks

    // window 0,0 .. 1,0 then RAMWR with DMA of two pixels (RGB565 red, green)
    send_byte(0x2A, 0); send_byte(0, 1); send_byte(0, 1); send_byte(0, 1); send_byte(1, 1);
    send_byte(0x2B, 0); send_byte(0, 1); send_byte(0, 1); send_byte(0, 1); send_byte(0, 1);
    send_byte(0x2C, 0);
    uint32_t desc = 0x3FFB0100u;
    uint8_t *d = x32_ram_ptr(desc, 12), *buf = x32_ram_ptr(0x3FFB0200u, 4);
    CHECK(d && buf);
    uint8_t px[4] = { 0xF8, 0x00, 0x07, 0xE0 };
    memcpy(buf, px, 4);
    uint32_t dw[3] = { 4u | (4u << 12) | (1u << 30) | (1u << 31), 0x3FFB0200u, 0 };
    memcpy(d, dw, 12);
    w(GPIO_OUT_W1TS, 1u << DC);
    w(VSPI + 0x18, 1u << 31);
    w(VSPI + 0x1C, 1u << 27);
    w(VSPI + 0x28, 32 - 1);
    w(VSPI + 0x104, (1u << 29) | (desc & 0xFFFFF));
    uint64_t t1 = XE.tick;
    w(VSPI + 0x00, 1u << 18);
    CHECK(r(VSPI + 0x00) & (1u << 18));
    while (r(VSPI + 0x00) & (1u << 18)) XE.tick += 6;
    uint64_t dur = XE.tick - t1;
    CHECK(dur >= (uint64_t)(ESP32_SPI_START_APB + ESP32_SPI_DMA_START_APB + 32) * 6);
    CHECK(dur < (uint64_t)(ESP32_SPI_START_APB + ESP32_SPI_DMA_START_APB + 32 + 2) * 6);
    CHECK(tft_spi_pixel_count() == 2);
    CHECK(tft_spi_gram_read(0, 0) == 0x001F);   // MADCTL BGR swaps red and blue as the pixel is written
    CHECK(tft_spi_gram_read(1, 0) == 0x07E0);
    CHECK(!(d[3] & 0x80));                                                           // descriptor given back to the CPU
    CHECK(x32_spi_bytes(1) > 10);

    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    puts("esp32_spi_display: ok");
    return 0;
}
