// SPI TFT full-GRAM model: MADCTL mapping per rotation, window modes, RAMWRC, 12-bit COLMOD,
// vertical scroll, partial / idle / sleep, glass flip and backlight. Feeds bytes straight into the
// component (no firmware image).
#include "components/clock.h"
#include "emu.h"
#include <stdio.h>
#include <string.h>

extern int pin_level(int pin);

static int failures;
static uint8_t flash[4096];
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } } while (0)

static uint32_t argb[TFT_MAX_W * TFT_MAX_H];
static int out_w, out_h;

static void setup(int ctrl, int w, int h, bool fixed, int xo, int yo)
{
    clock_set_reset_khz(80000);
    memset(&E, 0, sizeof E);
    E.flash = flash; E.flash_size = sizeof flash;
    memset(flash, 0xff, sizeof flash);
    E.tpc = 2; E.tpc_fp = 2u<<16; E.cpu_khz = E.apb_khz = 80000; E.cpu_mhz = 80;
    E.slice_end = E.ccomp_tick = UINT64_MAX;
    cpu_reset();
    soc_power_on();
    st7735_cfg_t c = {
        .enabled = true, .bus_mode = ST_BUS_HSPI, .dc_pin = 5, .cs_pin = 4, .mosi_pin = 13, .sck_pin = 14,
        .w = w, .h = h, .controller = ctrl, .x_off = xo, .y_off = yo,
        .window_fixed = fixed, .bl_pin = -1,
    };
    soc_st7735_config_ex(&c);
    soc_st7735_clear();
}

static void cmd(uint8_t b) { tft_spi_feed_byte(b, 0); }
static void dat(uint8_t b) { tft_spi_feed_byte(b, 1); }
static void cmd16x2(uint8_t c, int a, int b) { cmd(c); dat((uint8_t)(a >> 8)); dat((uint8_t)a); dat((uint8_t)(b >> 8)); dat((uint8_t)b); }
static void madctl(uint8_t m) { cmd(0x36); dat(m); }
static void window(int x0, int y0, int x1, int y1) { cmd16x2(0x2A, x0, x1); cmd16x2(0x2B, y0, y1); }
static void px(uint16_t c) { dat((uint8_t)(c >> 8)); dat((uint8_t)c); }
static void fill(int x0, int y0, int w, int h, uint16_t c)
{
    window(x0, y0, x0 + w - 1, y0 + h - 1);
    cmd(0x2C);
    for (int i = 0; i < w * h; i++) px(c);
}
static uint32_t at(int x, int y) { return argb[y * out_w + x] & 0xFFFFFFu; }
static void render(void) { soc_st7735_render_argb(argb, &out_w, &out_h); }
static int lit_count(void)
{
    int n = 0;
    for (int i = 0; i < out_w * out_h; i++) n += (argb[i] & 0xFFFFFFu) != 0;
    return n;
}

#define WHITE 0xFFFFFFu
#define RED   0xFF0000u
#define GREEN 0x00FF00u
#define BLUE  0x0000FFu

// TFT_eSPI ST7789 240x240: MADCTL and the column / row start it adds for each rotation
static const uint8_t esp_mad[4] = { 0x00, 0x60, 0xC0, 0xA0 };   // 0, MX|MV, MX|MY, MV|MY
static const int esp_col[4] = { 0, 0, 0, 80 }, esp_row[4] = { 0, 0, 80, 0 };

static void st7789_rotations_fixed(void)
{
    for (int r = 0; r < 4; r++) {
        setup(TFT_CTRL_ST7789, 240, 240, true, 0, 0);
        madctl(esp_mad[r]);
        fill(esp_col[r], esp_row[r], 240, 240, 0xFFFF);
        render();
        CHECK(out_w == 240 && out_h == 240);
        CHECK(lit_count() == 240 * 240);                // whole glass covered in every rotation

        // logical (0,0) of each rotation is the corner the library expects
        setup(TFT_CTRL_ST7789, 240, 240, true, 0, 0);
        madctl(esp_mad[r]);
        fill(esp_col[r], esp_row[r], 1, 1, 0xF800);
        render();
        static const int cx[4] = { 0, 239, 239, 0 }, cy[4] = { 0, 0, 239, 239 };
        CHECK(at(cx[r], cy[r]) == RED);
        CHECK(lit_count() == 1);
    }
    // the frame-memory position follows the datasheet: MY mirrors across all 320 rows
    setup(TFT_CTRL_ST7789, 240, 240, true, 0, 0);
    madctl(0x80);
    fill(5, 0, 1, 1, 0x001F);
    int pc, pr; tft_spi_map_address(5, 0, &pc, &pr);
    CHECK(pc == 5 && pr == 319);
    CHECK(tft_spi_gram_read(5, 319) == 0x001F);
    render();
    CHECK(lit_count() == 0);                            // row 319 is off the 240-row glass
    int gw, gh; tft_spi_gram_size(&gw, &gh);
    CHECK(gw == 240 && gh == 320);
}

static void follow_window_matches_old_model(void)
{
    // Earlier model: subtract the offset, mirror inside the panel. 128x128 ST7735, MX|MY, offsets 2,1.
    setup(TFT_CTRL_ST7735, 128, 128, false, 2, 1);
    madctl(0xC0);
    fill(2, 1, 1, 1, 0xF800);       // first visible pixel
    fill(10, 20, 1, 1, 0x07E0);
    render();
    CHECK(out_w == 128 && out_h == 128);
    CHECK(at(127, 127) == RED);
    CHECK(at(127 - 8, 127 - 19) == GREEN);
    CHECK(lit_count() == 2);

    // MV in follow mode shows the exchanged (landscape) view, as before
    setup(TFT_CTRL_ST7789, 240, 320, false, 0, 0);
    madctl(0x20);
    fill(300, 10, 1, 1, 0x001F);
    render();
    CHECK(out_w == 320 && out_h == 240);
    CHECK(at(300, 10) == BLUE);

    // fixed mode with the real panel position shows what follow mode cropped
    setup(TFT_CTRL_ST7735, 128, 128, true, 2, 31);
    madctl(0xC0);
    fill(2, 3, 128, 128, 0xFFFF);   // LovyanGFX-style: 132-128-2 = 2, 162-128-31 = 3
    render();
    CHECK(lit_count() == 128 * 128);
}

static void same_when_glass_fills_memory(void)
{
    static const int ctrls[3][3] = { { TFT_CTRL_ILI9341, 240, 320 }, { TFT_CTRL_GC9A01, 240, 240 }, { TFT_CTRL_ST7796, 320, 480 } };
    static uint32_t a[TFT_MAX_W * TFT_MAX_H];
    for (int c = 0; c < 3; c++)
        for (int m = 0; m < 8; m++) {
            uint8_t mad = (uint8_t)((m & 1 ? 0x40 : 0) | (m & 2 ? 0x80 : 0));
            for (int fixed = 0; fixed < 2; fixed++) {
                setup(ctrls[c][0], ctrls[c][1], ctrls[c][2], fixed, 0, 0);
                madctl(mad);
                fill(3, 7, 2, 2, 0xF800);
                fill(100, 50, 1, 3, 0x07E0);
                render();
                if (!fixed) memcpy(a, argb, sizeof(uint32_t) * (size_t)(out_w * out_h));
                else CHECK(memcmp(a, argb, sizeof(uint32_t) * (size_t)(out_w * out_h)) == 0);
            }
        }
}

static void ramwrc(void)
{
    setup(TFT_CTRL_ST7789, 240, 240, true, 0, 0);
    window(0, 0, 3, 1);
    cmd(0x2C); px(0xF800); px(0xF800); px(0xF800);
    cmd(0x3C); px(0x07E0); px(0x07E0);
    CHECK(tft_spi_gram_read(2, 0) == 0xF800);
    CHECK(tft_spi_gram_read(3, 0) == 0x07E0);
    CHECK(tft_spi_gram_read(0, 1) == 0x07E0);
    cmd(0x2C); px(0x001F);                              // RAMWR starts over at (XS, YS)
    CHECK(tft_spi_gram_read(0, 0) == 0x001F);

    setup(TFT_CTRL_ST7735, 128, 160, true, 0, 0);       // ST7735 has no 3Ch: data is ignored
    window(0, 0, 3, 1);
    cmd(0x2C); px(0xF800);
    cmd(0x3C); px(0x07E0);
    CHECK(tft_spi_gram_read(0, 0) == 0xF800);
    CHECK(tft_spi_gram_read(1, 0) == 0);
}

static void colmod_12bit(void)
{
    setup(TFT_CTRL_ST7789, 240, 240, true, 0, 0);
    cmd(0x3A); dat(0x53);                               // 65K RGB if, 12-bit control if
    window(0, 0, 9, 0);
    cmd(0x2C); dat(0x0F); dat(0x00); dat(0x0F);          // green, blue
    dat(0xF0); dat(0x0F); dat(0xFF);                     // red, white
    CHECK(tft_spi_gram_read(0, 0) == 0x07E0);
    CHECK(tft_spi_gram_read(1, 0) == 0x001F);
    CHECK(tft_spi_gram_read(2, 0) == 0xF800);
    CHECK(tft_spi_gram_read(3, 0) == 0xFFFF);
    dat(0x84);                                           // half a pixel, then a new command drops it
    cmd(0x00);
    CHECK(tft_spi_gram_read(4, 0) == 0);

    setup(TFT_CTRL_ILI9341, 240, 320, true, 0, 0);       // ILI9341 has no 12-bit: stays 2 bytes per pixel
    cmd(0x3A); dat(0x03);
    window(0, 0, 9, 0);
    cmd(0x2C); dat(0xF8); dat(0x00);
    CHECK(tft_spi_gram_read(0, 0) == 0xF800);

    setup(TFT_CTRL_ST7789, 240, 240, true, 0, 0);       // 18-bit still works
    cmd(0x3A); dat(0x66);
    window(0, 0, 9, 0);
    cmd(0x2C); dat(0xFC); dat(0x00); dat(0xFC);
    CHECK(tft_spi_gram_read(0, 0) == 0xF81F);
}

static void scroll(void)
{
    setup(TFT_CTRL_ST7789, 240, 320, true, 0, 0);
    CHECK(tft_spi_scroll_line(100) == 100);
    cmd(0x33); dat(0); dat(0); dat(320 >> 8); dat(320 & 0xFF); dat(0); dat(0);
    CHECK(tft_spi_scroll_line(100) == 100);             // VSCRDEF alone does not scroll
    cmd(0x37); dat(0); dat(40);
    CHECK(tft_spi_scroll_line(0) == 40);
    CHECK(tft_spi_scroll_line(279) == 319);
    CHECK(tft_spi_scroll_line(280) == 0);
    fill(0, 40, 240, 1, 0xF800);                        // memory row 40 now shows on display line 0
    render();
    CHECK(at(0, 0) == RED && at(239, 0) == RED);
    CHECK(at(0, 40) == 0);

    // datasheet example 2: TFA 10, VSA 310, BFA 0, VSP 30
    cmd(0x33); dat(0); dat(10); dat(310 >> 8); dat(310 & 0xFF); dat(0); dat(0);
    cmd(0x37); dat(0); dat(30);
    CHECK(tft_spi_scroll_line(5) == 5);
    CHECK(tft_spi_scroll_line(10) == 30);
    CHECK(tft_spi_scroll_line(299) == 319);
    CHECK(tft_spi_scroll_line(300) == 10);
    CHECK(tft_spi_scroll_line(319) == 29);

    cmd(0x33); dat(0); dat(10); dat(0); dat(100); dat(0); dat(0);   // sum != 320: undefined, unscrolled
    CHECK(tft_spi_scroll_line(50) == 50);
    cmd(0x33); dat(0); dat(0); dat(320 >> 8); dat(320 & 0xFF); dat(0); dat(0);
    CHECK(tft_spi_scroll_line(0) == 30);
    cmd(0x13);                                          // NORON leaves scroll mode
    CHECK(tft_spi_scroll_line(0) == 0);

    setup(TFT_CTRL_ST7735, 128, 160, true, 0, 0);       // ST7735: the rule uses its 162 rows
    cmd(0x33); dat(0); dat(0); dat(0); dat(162); dat(0); dat(0);
    cmd(0x37); dat(0); dat(2);
    CHECK(tft_spi_scroll_line(160) == 0);
}

static void modes(void)
{
    setup(TFT_CTRL_ST7789, 240, 240, true, 0, 0);
    fill(0, 0, 240, 240, 0x8410);                       // MSBs set
    fill(0, 0, 1, 1, 0x7BEF);                           // MSBs clear
    render();
    CHECK(at(5, 5) != WHITE && at(5, 5) != 0);
    cmd(0x39);                                          // IDMON: 8 colours from the MSBs
    render();
    CHECK(at(5, 5) == WHITE);
    CHECK(at(0, 0) == 0);
    cmd(0x38);
    render();
    CHECK(at(5, 5) != WHITE);

    cmd(0x10);                                          // SLPIN blanks, memory kept
    render();
    CHECK(lit_count() == 0);
    cmd(0x11);
    render();
    CHECK(lit_count() == 240 * 240);

    cmd16x2(0x30, 10, 20);                              // PTLAR rows 10..20, PTLON
    cmd(0x12);
    render();
    CHECK(at(3, 5) == 0 && at(3, 21) == 0);
    CHECK(at(3, 10) != 0 && at(3, 20) != 0);
    cmd16x2(0x30, 230, 5);                              // end < start wraps
    render();
    CHECK(at(3, 235) != 0 && at(3, 2) != 0 && at(3, 100) == 0);
    cmd(0x13);                                          // NORON
    render();
    CHECK(at(3, 100) != 0);

    uint32_t grey = at(5, 5);
    cmd(0x21);                                          // INVON inverts what is shown, not memory
    render();
    CHECK(at(0, 0) == grey);                            // 0x7BEF ^ 0xFFFF = 0x8410
    CHECK(tft_spi_gram_read(0, 0) == 0x7BEF);
}

static void flip_and_backlight(void)
{
    setup(TFT_CTRL_ST7789, 240, 240, true, 0, 0);
    fill(0, 0, 1, 1, 0xF800);
    st7735_cfg_t c; soc_st7735_get_config(&c);
    c.flip = TFT_FLIP_X; soc_st7735_config_ex(&c);
    render(); CHECK(at(239, 0) == RED);
    c.flip = TFT_FLIP_Y; soc_st7735_config_ex(&c);
    render(); CHECK(at(0, 239) == RED);
    c.flip = TFT_FLIP_XY; c.rotation = 1; soc_st7735_config_ex(&c);
    render(); CHECK(at(0, 239) == RED);                  // flip to (239,239), then 90 deg clockwise
    c.flip = TFT_FLIP_NONE; c.rotation = 0;

    // GeekMagic style: backlight on GPIO5, active low
    c.bl_pin = 5; c.bl_active_low = true; soc_st7735_config_ex(&c);
    soc_set_input(5, 1); tft_spi_bitbang_step(pin_level, NULL);
    render(); CHECK(lit_count() == 0);
    soc_set_input(5, 0); tft_spi_bitbang_step(pin_level, NULL);
    render(); CHECK(at(0, 0) == RED);
    E.tick += 10ull * 160000u;                           // PWM high phase 10 ms after the last low: still lit
    soc_set_input(5, 1); tft_spi_bitbang_step(pin_level, NULL);
    E.tick += 5ull * 160000u;
    render(); CHECK(at(0, 0) == RED);
    E.tick += 30ull * 160000u;                           // off for longer than 20 ms: dark
    render(); CHECK(lit_count() == 0);
    c.bl_active_low = false; soc_st7735_config_ex(&c);   // active high, pin high
    render(); CHECK(at(0, 0) == RED);
    c.bl_pin = -1; soc_st7735_config_ex(&c);
    soc_set_input(5, -1);
}

static void power_on_noise(void)
{
    static uint16_t first[240 * 320];
    setup(TFT_CTRL_ST7789, 240, 240, true, 0, 0);
    st7735_cfg_t c; soc_st7735_get_config(&c);
    c.gram_random = true; c.gram_seed = 0x7F7135u; soc_st7735_config_ex(&c);
    CHECK(tft_spi_gram_read(5, 7) == tft_spi_power_on_pixel(0x7F7135u, 5, 7));
    CHECK(tft_spi_power_on_pixel(0x7F7135u, 5, 7) == 46879);          // same value as the web worker
    int nonzero = 0;
    for (int r = 0; r < 320; r++)
        for (int k = 0; k < 240; k++) { first[r * 240 + k] = tft_spi_gram_read(k, r); nonzero += first[r * 240 + k] != 0; }
    CHECK(nonzero > 240 * 320 * 9 / 10);
    render();
    CHECK(lit_count() > 240 * 240 * 9 / 10);                           // noise shows until the firmware draws

    fill(0, 0, 4, 4, 0xF800);
    cmd(0x01);                                                          // SWRESET keeps the memory
    CHECK(tft_spi_gram_read(1, 1) == 0xF800);
    soc_reset(false);                                                   // ESP reset: the panel keeps its memory
    CHECK(tft_spi_gram_read(1, 1) == 0xF800);
    soc_power_on();                                                     // power cycle: the same noise again
    bool same = true;
    for (int r = 0; r < 320 && same; r++)
        for (int k = 0; k < 240; k++) if (tft_spi_gram_read(k, r) != first[r * 240 + k]) { same = false; break; }
    CHECK(same);

    c.gram_seed = 1; soc_st7735_config_ex(&c);                          // another unit: other noise
    CHECK(tft_spi_gram_read(5, 7) == tft_spi_power_on_pixel(1u, 5, 7));
    CHECK(tft_spi_gram_read(5, 7) != first[7 * 240 + 5] || tft_spi_gram_read(6, 7) != first[7 * 240 + 6]);
    c.gram_random = false; soc_st7735_config_ex(&c);                    // black
    CHECK(tft_spi_gram_read(5, 7) == 0);
}

int main(void)
{
    st7789_rotations_fixed();
    follow_window_matches_old_model();
    same_when_glass_fills_memory();
    ramwrc();
    colmod_12bit();
    scroll();
    modes();
    flip_and_backlight();
    power_on_noise();
    printf("tft_spi: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
