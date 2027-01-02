// Unit test for the OLED row scan (src/components/ssd1306.c): a write that lands while the row pointer is half way down the glass
// shows old rows above the pointer and new rows below it, and a steady picture lights at the brightness the contrast says.
#include "soc_internal.h"
#include "components/ssd1306.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

emu_t E;
uint32_t gpio_out, gpio_en, level_now;
int ext_level[17];
int pin_func(int pin) { (void)pin; return 0; }
int gpio_func_of(int pin) { (void)pin; return 0; }
uint64_t now_us(void) { return E.tick / 160; }
uint64_t hspi_tx_bytes;
int pin_level(int pin) { (void)pin; return 1; }
void tft_spi_bitbang_step(int (*pl)(int), uint64_t *tx) { (void)pl; (void)tx; }
bool soc_save_argb_as_png(const char *p, const uint32_t *a, int w, int h) { (void)p; (void)a; (void)w; (void)h; return false; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static void advance_us(uint64_t us) { E.tick += us * 160; }
static void cmd(uint8_t b) { ssd1306_spi_byte(b, 0); }
static void fill(uint8_t v)       // all pages, one byte per column
{
    for (int p = 0; p < 8; p++) { cmd((uint8_t)(0xB0 + p)); cmd(0x00); cmd(0x10); for (int x = 0; x < 128; x++) ssd1306_spi_byte(v, 1); }
}
static int lum(const uint32_t *a, int x, int y) { return (int)(a[y * 128 + x] & 0xFF); }

int main(void)
{
    ssd1306_cfg_t cfg; soc_ssd1306_get_config(&cfg);
    cfg.enabled = true; cfg.w = 128; cfg.h = 64; cfg.color_mode = SSD_COLOR_WHITE; cfg.rotation = 0;
    soc_ssd1306_config_ex(&cfg);
    soc_ssd1306_set_scan(9600.0);
    static uint32_t a[128 * 64]; int w, h;
    // Tearing: erase the picture when the pointer is half way down (row 32 of 64). The rows it has passed were lit once more with the
    // picture than the rows below it, and nothing is lit after that. Column 64 of every 1/240 s slice goes to the light file.
    soc_ssd1306_set_scan_out("build/test-ssd1306-scan.light");
    cmd(0xAF); cmd(0xA1); cmd(0xC8); cmd(0x81); cmd(0xFF);
    fill(0xFF);
    advance_us(9600 * 20 + 4800);
    fill(0x00);
    advance_us(9600 * 2);
    soc_ssd1306_render_argb(a, &w, &h);
    soc_ssd1306_set_scan_out(NULL);
    {
        FILE *f = fopen("build/test-ssd1306-scan.light", "rb");
        static uint16_t sl[64][128]; int hits[64] = {0}, slices = 0;
        CHECK(f != NULL, "no light file");
        while (f && fread(sl, sizeof(sl), 1, f) == 1) { slices++; for (int y = 0; y < 64; y++) hits[y] += sl[y][64] / 255; }
        if (f) fclose(f);
        int n21 = 0, n20 = 0, other = 0;
        for (int y = 0; y < 64; y++) { if (hits[y] == 21) n21++; else if (hits[y] == 20) n20++; else other++; }
        CHECK(n21 == 32 && n20 == 32 && other == 0, "row hits: %d rows with 21, %d with 20, %d other (%d slices)", n21, n20, other, slices);
    }

    advance_us(150000);
    cmd(0xAF); cmd(0xA1); cmd(0xC8); cmd(0x81); cmd(0xFF);
    fill(0xFF);
    advance_us(150000);                 // steady, 100 ms window full
    soc_ssd1306_render_argb(a, &w, &h);
    int full = lum(a, 64, 32);
    CHECK(full > 200, "steady lit pixel is %d", full);
    CHECK(abs(lum(a, 64, 5) - full) < 12 && abs(lum(a, 64, 60) - full) < 12, "rows differ in a steady picture: %d %d %d", lum(a, 64, 5), full, lum(a, 64, 60));

    // Half contrast is dimmer (the level is contrast x time lit).
    cmd(0x81); cmd(0x40);
    advance_us(150000);
    soc_ssd1306_render_argb(a, &w, &h);
    CHECK(lum(a, 64, 32) < full - 40, "half contrast %d vs %d", lum(a, 64, 32), full);
    cmd(0x81); cmd(0xFF);
    advance_us(150000);

    // Scan off: the snapshot model still works.
    soc_ssd1306_set_scan(0);
    fill(0xFF);
    soc_ssd1306_render_argb(a, &w, &h);
    CHECK(lum(a, 64, 32) > 200, "snapshot model lit pixel %d", lum(a, 64, 32));

    printf(fails ? "ssd1306 scan: %d FAILED\n" : "ssd1306 scan OK\n", fails);
    return fails != 0;
}
