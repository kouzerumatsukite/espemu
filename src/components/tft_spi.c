// Dedicated MIPI DBI Type C SPI TFT component: ST7735 / ST7789 / ILI9341 / ILI9488 / GC9A01 / ST7796
// Split out of soc.c to keep SoC core compact and modular.
//
// Full-GRAM model: each controller keeps its whole frame memory (e.g. ST7789 240x320). Writes go through the
// address counter (CASET/RASET) and MADCTL MV/MX/MY as on the chip: MV exchanges the counter's column and
// row, then MX mirrors the frame-memory column and MY the frame-memory row across the WHOLE memory
// (ST7789VI datasheet v1.4, 8.12 Address Control, fig. 33). The panel shows a w x h window of that memory.
//
// Window modes:
//   fixed  (--tft-offset X,Y): the glass sits at a fixed frame-memory position, as on real hardware, so
//          libraries that change their row/column start per rotation (TFT_eSPI rowstart 80 on a 240x240
//          ST7789) land on screen.
//   follow (default, no --tft-offset): the window origin moves with MADCTL MX/MY and the view follows MV,
//          which reproduces the picture of the earlier panel-sized model for existing setups.
//
// Display path: vertical scroll (VSCRDEF/VSCSAD), partial area (PTLAR/PTLON), idle 8-colour mode, INVON,
// sleep / display off, backlight, then the glass flip and the viewer rotation.

#include "components/tft_spi.h"
#include "emu.h"

#include <stdio.h>
#include <string.h>

extern bool soc_save_argb_as_png(const char *path, const uint32_t *argb, int w, int h);
extern int  pin_level(int pin);

enum {
    MAD_MY = 0x80, MAD_MX = 0x40, MAD_MV = 0x20, MAD_ML = 0x10, MAD_BGR = 0x08,
};

static bool     tft_enabled   = true;
static int      tft_ctrl      = TFT_CTRL_ST7735;
static int      tft_bus_mode  = ST_BUS_HSPI;
static int      tft_dc_pin    = 5;
static int      tft_cs_pin    = 4;
static int      tft_mosi_pin  = 13;
static int      tft_sck_pin   = 14;
static int      tft_w         = 128;     // glass size in frame-memory orientation (columns x rows)
static int      tft_h         = 128;
static int      tft_rot       = 0;       // viewer rotation (how the module is mounted)
static int      tft_x_off     = 0;
static int      tft_y_off     = 0;
static bool     tft_win_fixed = false;   // false: "follow" window (earlier model's picture)
static int      tft_gram_cfg_w = 0;      // 0 = controller's native size
static int      tft_gram_cfg_h = 0;
static int      tft_flip      = TFT_FLIP_NONE;
static int      tft_bl_pin    = -1;      // -1: no backlight model (always lit)
static bool     tft_bl_active_low = false;
static bool     tft_gram_random = false; // power-on frame memory: per-unit noise (true) or black
static uint32_t tft_gram_seed = TFT_GRAM_SEED_DEFAULT;
static bool     tft_panel_bgr = true;    // most ST7735 modules are BGR panels
static bool     tft_panel_inv = false;

static int      tft_gw = 132, tft_gh = 162;   // effective frame memory size

static int      tft_bb_prev_sck = 0;
static int      tft_bb_bits     = 0;
static uint8_t  tft_bb_shift    = 0;

static uint8_t  tft_cmd      = 0;
static uint8_t  tft_madctl   = 0x00;
static uint8_t  tft_colmod   = 0x05; // low 3 bits: 3=12-bit, 5=16-bit RGB565, 6=18-bit RGB666, 7=24-bit (ST7789)
static bool     tft_inverted = false;
static bool     tft_disp_on  = true;
static bool     tft_sleep    = false;
static bool     tft_idle     = false;
static bool     tft_partial  = false;
static int      tft_psl = 0, tft_pel = 161;
static bool     tft_scroll   = false;
static int      tft_tfa = 0, tft_vsa = 162, tft_bfa = 0, tft_vsp = 0;
static uint8_t  tft_args[8];
static int      tft_arg_idx  = 0;
static bool     tft_ramwr    = false;
static int      tft_x0 = 0, tft_y0 = 0, tft_x1 = 127, tft_y1 = 127;
static int      tft_x  = 0, tft_y  = 0;
static uint8_t  tft_pix_buf[3];
static int      tft_pix_idx  = 0;

static uint64_t tft_bl_on_tick = 0;
static bool     tft_bl_seen_on = false;

static uint16_t tft_gram[TFT_MAX_W * TFT_MAX_H];
static uint64_t tft_pixels   = 0;

void tft_spi_native_gram(int ctrl, int *gw, int *gh)
{
    int w = 132, h = 162;                            // ST7735 / ST7735S (GM = 00)
    switch (ctrl) {
    case TFT_CTRL_ST7789:  w = 240; h = 320; break;
    case TFT_CTRL_ILI9341: w = 240; h = 320; break;
    case TFT_CTRL_ILI9488: w = 320; h = 480; break;
    case TFT_CTRL_GC9A01:  w = 240; h = 240; break;
    case TFT_CTRL_ST7796:  w = 320; h = 480; break;
    default: break;
    }
    if (gw) *gw = w;
    if (gh) *gh = h;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Power-on frame-memory content. Real panels come up with noise that differs from unit to unit but is
// the same at every power-up of one unit, so the value only depends on the seed and the cell.
uint16_t tft_spi_power_on_pixel(uint32_t seed, int col, int row)
{
    uint32_t h = seed ^ ((uint32_t)row * 0x9E3779B1u) ^ ((uint32_t)col * 0x85EBCA77u);
    h ^= h >> 16; h *= 0x7FEB352Du;
    h ^= h >> 15; h *= 0x846CA68Bu;
    h ^= h >> 16;
    return (uint16_t)h;
}

static void tft_fill_power_on(void)
{
    if (!tft_gram_random) { memset(tft_gram, 0, sizeof(tft_gram)); return; }
    for (int r = 0; r < tft_gh; r++)
        for (int c = 0; c < tft_gw; c++)
            tft_gram[r * tft_gw + c] = tft_spi_power_on_pixel(tft_gram_seed, c, r);
}

static void tft_update_gram_size(void)
{
    int gw, gh;
    tft_spi_native_gram(tft_ctrl, &gw, &gh);
    if (tft_gram_cfg_w > 0) gw = tft_gram_cfg_w;
    if (tft_gram_cfg_h > 0) gh = tft_gram_cfg_h;
    // The memory always covers the configured glass (keeps oversized setups such as a 160x128 ST7735 working)
    if (gw < tft_x_off + tft_w) gw = tft_x_off + tft_w;
    if (gh < tft_y_off + tft_h) gh = tft_y_off + tft_h;
    gw = clampi(gw, 1, TFT_MAX_W);
    gh = clampi(gh, 1, TFT_MAX_H);
    if (gw != tft_gw || gh != tft_gh) {
        tft_gw = gw; tft_gh = gh;
        tft_fill_power_on();
    }
}

// Commands that differ between controllers
static bool ctrl_has_ramwrc(void) { return tft_ctrl != TFT_CTRL_ST7735; }   // ST7735/S has no 3Ch
static bool ctrl_has_12bit(void)
{
    return tft_ctrl == TFT_CTRL_ST7735 || tft_ctrl == TFT_CTRL_ST7789 ||
           tft_ctrl == TFT_CTRL_GC9A01 || tft_ctrl == TFT_CTRL_ST7796;      // ILI9341 / ILI9488: no 12-bit
}

// Bytes per pixel group for the current interface format
static int tft_group_bytes(void)
{
    int f = tft_colmod & 7;
    if (f == 3 && ctrl_has_12bit()) return 3;              // 12-bit: 3 bytes carry 2 pixels
    if (f == 6) return 3;                                  // 18-bit: R, G, B bytes (6 MSBs each)
    if (f == 7 && tft_ctrl == TFT_CTRL_ST7789) return 3;   // 16M truncated: R, G, B bytes
    return 2;                                              // 16-bit RGB565
}

static inline uint16_t rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((uint16_t)(r & 0xF8u) << 8) |
                      ((uint16_t)(g & 0xFCu) << 3) |
                      ((uint16_t)(b & 0xF8u) >> 3));
}

static inline uint16_t rgb444_to_565(unsigned r, unsigned g, unsigned b)
{
    // 4 bits to 5 / 6 bits by repeating the top bits (default LUT)
    unsigned r5 = (r << 1) | (r >> 3), g6 = (g << 2) | (g >> 2), b5 = (b << 1) | (b >> 3);
    return (uint16_t)((r5 << 11) | (g6 << 5) | b5);
}

static inline uint16_t swap_rb(uint16_t c)
{
    return (uint16_t)(((c & 0x001Fu) << 11) | (c & 0x07E0u) | ((c >> 11) & 0x001Fu));
}

// Address counter (column x from CASET, row y from RASET) -> frame-memory column / row
void tft_spi_map_address(int x, int y, int *pc, int *pr)
{
    int a = x, b = y;
    if (tft_madctl & MAD_MV) { a = y; b = x; }
    if (tft_madctl & MAD_MX) a = tft_gw - 1 - a;
    if (tft_madctl & MAD_MY) b = tft_gh - 1 - b;
    *pc = a; *pr = b;
}

static void tft_advance(void)
{
    tft_x++;
    if (tft_x > tft_x1) {
        tft_x = tft_x0;
        tft_y++;
        if (tft_y > tft_y1) tft_y = tft_y0;
    }
}

static void tft_write_pixel(uint16_t c565)
{
    if (tft_madctl & MAD_BGR) c565 = swap_rb(c565);       // MADCTL BGR swaps R/B on the way into memory
    int pc, pr;
    tft_spi_map_address(tft_x, tft_y, &pc, &pr);
    if (pc >= 0 && pc < tft_gw && pr >= 0 && pr < tft_gh)
        tft_gram[pr * tft_gw + pc] = c565;
    tft_pixels++;
    tft_advance();
}

static void tft_reset_regs(void)
{
    tft_cmd = 0;
    tft_arg_idx = 0;
    tft_ramwr = false;
    tft_pix_idx = 0;
    tft_inverted = false;
    tft_disp_on = true;   // lenient: the earlier model showed the picture without SLPOUT / DISPON
    tft_sleep = false;
    tft_idle = false;
    tft_partial = false;
    tft_psl = 0; tft_pel = tft_gh - 1;
    tft_scroll = false;
    tft_tfa = 0; tft_vsa = tft_gh; tft_bfa = 0; tft_vsp = 0;
    tft_x0 = 0; tft_y0 = 0;
    tft_x1 = tft_w - 1; tft_y1 = tft_h - 1;
    tft_x = 0; tft_y = 0;
}

// Power-up of the panel: frame memory to its power-on content, registers to defaults
void soc_st7735_clear(void)
{
    tft_fill_power_on();
    tft_madctl = 0;
    tft_colmod = (tft_ctrl == TFT_CTRL_ILI9488) ? 0x06u : 0x05u;
    tft_reset_regs();
    tft_bb_bits = 0;
    tft_bb_shift = 0;
    tft_bl_seen_on = false;
}

bool soc_st7735_is_enabled(void)
{
    return tft_enabled;
}

void soc_st7735_config_ex(const st7735_cfg_t *cfg)
{
    if (!cfg) return;
    tft_enabled   = cfg->enabled;
    tft_bus_mode  = (cfg->bus_mode == ST_BUS_BITBANG) ? ST_BUS_BITBANG : ST_BUS_HSPI;
    tft_dc_pin    = cfg->dc_pin;
    tft_cs_pin    = cfg->cs_pin;
    tft_mosi_pin  = cfg->mosi_pin;
    tft_sck_pin   = cfg->sck_pin;
    if (cfg->w > 0 && cfg->w <= TFT_MAX_W) tft_w = cfg->w;
    if (cfg->h > 0 && cfg->h <= TFT_MAX_H) tft_h = cfg->h;
    tft_rot       = cfg->rotation & 3;
    tft_ctrl      = (cfg->controller >= TFT_CTRL_ST7735 && cfg->controller <= TFT_CTRL_ST7796)
                        ? cfg->controller : TFT_CTRL_ST7735;
    // ILI9488 4-wire SPI requires 18-bit RGB666 by default (overridable via COLMOD 0x3A)
    tft_colmod    = (tft_ctrl == TFT_CTRL_ILI9488) ? 0x06u : 0x05u;
    tft_win_fixed = cfg->window_fixed;
    int off_max_x = tft_win_fixed ? TFT_MAX_W : 128, off_max_y = tft_win_fixed ? TFT_MAX_H : 128;
    tft_x_off     = (cfg->x_off >= 0 && cfg->x_off <= off_max_x) ? cfg->x_off : 0;
    tft_y_off     = (cfg->y_off >= 0 && cfg->y_off <= off_max_y) ? cfg->y_off : 0;
    tft_gram_cfg_w = (cfg->gram_w > 0 && cfg->gram_w <= TFT_MAX_W) ? cfg->gram_w : 0;
    tft_gram_cfg_h = (cfg->gram_h > 0 && cfg->gram_h <= TFT_MAX_H) ? cfg->gram_h : 0;
    tft_flip      = cfg->flip & 3;
    tft_bl_pin    = (cfg->bl_pin >= 0 && cfg->bl_pin <= 16) ? cfg->bl_pin : -1;
    tft_bl_active_low = cfg->bl_active_low;
    tft_panel_bgr = cfg->panel_bgr;
    tft_panel_inv = cfg->panel_inv;
    bool refill   = (tft_gram_random != cfg->gram_random) || (cfg->gram_random && tft_gram_seed != cfg->gram_seed);
    tft_gram_random = cfg->gram_random;
    tft_gram_seed = cfg->gram_seed;
    int old_gw = tft_gw, old_gh = tft_gh;
    tft_update_gram_size();
    if (refill && old_gw == tft_gw && old_gh == tft_gh) tft_fill_power_on();
    if (tft_psl >= tft_gh) tft_psl = 0;
    if (tft_pel >= tft_gh) tft_pel = tft_gh - 1;
    if (!tft_scroll) { tft_tfa = 0; tft_vsa = tft_gh; tft_bfa = 0; }
    tft_x0 = 0; tft_y0 = 0;
    tft_x1 = tft_w - 1;
    tft_y1 = tft_h - 1;
    tft_bb_bits = 0;
    tft_bb_shift = 0;
}

void soc_st7735_get_config(st7735_cfg_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->enabled    = tft_enabled;
    out->bus_mode   = tft_bus_mode;
    out->dc_pin     = tft_dc_pin;
    out->cs_pin     = tft_cs_pin;
    out->mosi_pin   = tft_mosi_pin;
    out->sck_pin    = tft_sck_pin;
    out->w          = tft_w;
    out->h          = tft_h;
    out->rotation   = tft_rot;
    out->controller = tft_ctrl;
    out->x_off      = tft_x_off;
    out->y_off      = tft_y_off;
    out->panel_bgr  = tft_panel_bgr;
    out->panel_inv  = tft_panel_inv;
    out->window_fixed  = tft_win_fixed;
    out->gram_w     = tft_gram_cfg_w;
    out->gram_h     = tft_gram_cfg_h;
    out->flip       = tft_flip;
    out->bl_pin     = tft_bl_pin;
    out->bl_active_low = tft_bl_active_low;
    out->gram_random = tft_gram_random;
    out->gram_seed  = tft_gram_seed;
}

void soc_st7735_config(int dc_pin, int cs_pin, int w, int h)
{
    tft_dc_pin = dc_pin;
    tft_cs_pin = cs_pin;
    if (w > 0 && w <= TFT_MAX_W) tft_w = w;
    if (h > 0 && h <= TFT_MAX_H) tft_h = h;
    tft_update_gram_size();
    tft_x1 = tft_w - 1;
    tft_y1 = tft_h - 1;
}

bool tft_spi_hspi_active(uint32_t gpio_out, int *dc_out)
{
    bool active = tft_enabled && (tft_bus_mode == ST_BUS_HSPI) &&
                  ((tft_cs_pin < 0) || !((gpio_out >> tft_cs_pin) & 1u));
    if (dc_out) *dc_out = (tft_dc_pin >= 0) ? (int)((gpio_out >> tft_dc_pin) & 1u) : 1;
    return active;
}

uint64_t tft_spi_pixel_count(void)
{
    return tft_pixels;
}

static void tft_exec_cmd(uint8_t b)
{
    tft_cmd = b;
    tft_arg_idx = 0;
    tft_ramwr = false;
    tft_pix_idx = 0;      // an unfinished pixel is dropped
    switch (b) {
    case 0x01:            // SWRESET: registers back to defaults, frame memory kept, COLMOD unchanged
        tft_madctl = 0;
        tft_reset_regs();
        break;
    case 0x10: tft_sleep = true;  break;                         // SLPIN: whole display blank
    case 0x11: tft_sleep = false; break;                         // SLPOUT
    case 0x12: tft_partial = true;  tft_scroll = false; break;   // PTLON (vertical scroll off)
    case 0x13: tft_partial = false; tft_scroll = false; break;   // NORON (partial and scroll off)
    case 0x20: tft_inverted = false; break;
    case 0x21: tft_inverted = true;  break;
    case 0x28: tft_disp_on = false; break;
    case 0x29: tft_disp_on = true;  break;
    case 0x2C:                                                   // RAMWR: counter back to (XS, YS)
        tft_ramwr = true;
        tft_x = tft_x0;
        tft_y = tft_y0;
        break;
    case 0x3C:                                                   // RAMWRC: continue after the last pixel
        tft_ramwr = ctrl_has_ramwrc();
        break;
    case 0x38: tft_idle = false; break;                          // IDMOFF
    case 0x39: tft_idle = true;  break;                          // IDMON: 8 colours
    default: break;
    }
}

static void tft_feed_pixel_byte(uint8_t b)
{
    int n = tft_group_bytes();
    tft_pix_buf[tft_pix_idx++] = b;
    if (n == 3 && (tft_colmod & 7) == 3) {
        // 12-bit: R1G1 B1R2 G2B2; pixel 1 is complete after the second byte
        if (tft_pix_idx == 2) {
            tft_write_pixel(rgb444_to_565(tft_pix_buf[0] >> 4, tft_pix_buf[0] & 15u, tft_pix_buf[1] >> 4));
        } else if (tft_pix_idx == 3) {
            tft_write_pixel(rgb444_to_565(tft_pix_buf[1] & 15u, tft_pix_buf[2] >> 4, tft_pix_buf[2] & 15u));
            tft_pix_idx = 0;
        }
        return;
    }
    if (tft_pix_idx >= n) {
        uint16_t c565 = (n == 3)
            ? rgb888_to_565(tft_pix_buf[0], tft_pix_buf[1], tft_pix_buf[2])
            : (uint16_t)(((uint16_t)tft_pix_buf[0] << 8) | tft_pix_buf[1]);
        tft_pix_idx = 0;
        tft_write_pixel(c565);
    }
}

void tft_spi_feed_byte(uint8_t b, int dc)
{
    if (dc == 0) { tft_exec_cmd(b); return; }
    if (tft_ramwr) { tft_feed_pixel_byte(b); return; }

    if (tft_arg_idx < (int)sizeof(tft_args)) tft_args[tft_arg_idx++] = b;
    int a01 = ((int)tft_args[0] << 8) | tft_args[1];
    int a23 = ((int)tft_args[2] << 8) | tft_args[3];
    int a45 = ((int)tft_args[4] << 8) | tft_args[5];
    if (tft_cmd == 0x2Au && tft_arg_idx == 4) {
        tft_x0 = a01; tft_x1 = a23;
        tft_x = tft_x0;
    } else if (tft_cmd == 0x2Bu && tft_arg_idx == 4) {
        tft_y0 = a01; tft_y1 = a23;
        tft_y = tft_y0;
    } else if (tft_cmd == 0x30u && tft_arg_idx == 4) {          // PTLAR: start / end frame-memory row
        tft_psl = a01; tft_pel = a23;
    } else if (tft_cmd == 0x33u && tft_arg_idx == 6) {          // VSCRDEF: TFA, VSA, BFA
        tft_tfa = a01; tft_vsa = a23; tft_bfa = a45;
    } else if (tft_cmd == 0x37u && tft_arg_idx == 2) {          // VSCSAD: start line, enters scroll mode
        tft_vsp = a01;
        tft_scroll = true;
    } else if (tft_cmd == 0x36u && tft_arg_idx == 1) {
        tft_madctl = tft_args[0];
    } else if (tft_cmd == 0x3Au && tft_arg_idx == 1) {
        tft_colmod = (uint8_t)(tft_args[0] & 0x07u);
    }
}

// Backlight: lit while the pin is at its active level, or was within the last TFT_BL_HOLD_MS
// (PWM dimming reads as lit; the same rule as digitake/esp8266-emulator PR 1).
static bool tft_bl_active(int level) { return (level & 1) == (tft_bl_active_low ? 0 : 1); }

bool tft_spi_backlight_lit(void)
{
    if (tft_bl_pin < 0) return true;
    if (tft_bl_active(pin_level(tft_bl_pin))) return true;
    return tft_bl_seen_on && (E.tick - tft_bl_on_tick) < (uint64_t)TFT_BL_HOLD_MS * 160000u;
}

// Called on every GPIO evaluation (soc_bitbang_spi_step)
void tft_spi_bitbang_step(int (*pin_level_fn)(int), uint64_t *tx_bytes)
{
    if (tft_bl_pin >= 0 && tft_bl_active(pin_level_fn(tft_bl_pin))) {
        tft_bl_on_tick = E.tick;
        tft_bl_seen_on = true;
    }
    if (!tft_enabled || tft_bus_mode != ST_BUS_BITBANG || tft_mosi_pin < 0 || tft_sck_pin < 0)
        return;
    bool cs_active = (tft_cs_pin < 0) || (pin_level_fn(tft_cs_pin) == 0);
    int sck = pin_level_fn(tft_sck_pin);
    if (!cs_active) {
        tft_bb_bits = 0;
        tft_bb_shift = 0;
    } else if (tft_bb_prev_sck == 0 && sck == 1) {
        tft_bb_shift = (uint8_t)((tft_bb_shift << 1) | (uint8_t)(pin_level_fn(tft_mosi_pin) & 1));
        tft_bb_bits++;
        if (tft_bb_bits == 8) {
            int dc = (tft_dc_pin >= 0) ? (pin_level_fn(tft_dc_pin) & 1) : 1;
            if (tx_bytes) (*tx_bytes)++;
            tft_spi_feed_byte(tft_bb_shift, dc);
            tft_bb_bits = 0;
            tft_bb_shift = 0;
        }
    }
    tft_bb_prev_sck = sck;
}

// Display line n (frame-memory row as scanned) -> frame-memory row shown on it
int tft_spi_scroll_line(int n)
{
    if (!tft_scroll) return n;
    // TFA + VSA + BFA must equal the frame-memory height, otherwise scrolling is undefined: show unscrolled
    if (tft_tfa < 0 || tft_vsa <= 0 || tft_bfa < 0 || tft_tfa + tft_vsa + tft_bfa != tft_gh) return n;
    if (n < tft_tfa || n >= tft_tfa + tft_vsa) return n;
    int rel = ((tft_vsp - tft_tfa) + (n - tft_tfa)) % tft_vsa;
    if (rel < 0) rel += tft_vsa;
    return tft_tfa + rel;
}

static bool tft_line_in_partial(int n)
{
    if (!tft_partial) return true;
    if (tft_psl <= tft_pel) return n >= tft_psl && n <= tft_pel;
    return n >= tft_psl || n <= tft_pel;      // end row < start row wraps
}

// Memory value -> displayed RGB565 (panel colour order, idle mode, inversion)
static inline uint16_t tft_display_color(uint16_t c)
{
    if (tft_panel_bgr) c = swap_rb(c);
    if (tft_idle)
        c = (uint16_t)(((c & 0x8000u) ? 0xF800u : 0) | ((c & 0x0400u) ? 0x07E0u : 0) | ((c & 0x0010u) ? 0x001Fu : 0));
    if (tft_inverted != tft_panel_inv) c ^= 0xFFFFu;
    return c;
}

// Size of the picture before the glass flip and rotation (follow mode shows the MV-exchanged view)
static void tft_view_size(int *vw, int *vh)
{
    bool mv = !tft_win_fixed && (tft_madctl & MAD_MV);
    *vw = mv ? tft_h : tft_w;
    *vh = mv ? tft_w : tft_h;
}

// View pixel -> frame-memory column and display line; false if outside the memory
static bool tft_view_to_memory(int vx, int vy, int *pc, int *line)
{
    if (tft_win_fixed) {
        *pc = tft_x_off + vx;
        *line = tft_y_off + vy;
    } else {
        // Follow window: the offset counts from the address-counter origin, so the glass moves with
        // MX/MY and the view is the address space (MV exchanged), as in the earlier panel-sized model.
        bool mv = (tft_madctl & MAD_MV) != 0;
        int lw = mv ? tft_h : tft_w, lh = mv ? tft_w : tft_h;
        int ox = mv ? tft_y_off : tft_x_off, oy = mv ? tft_x_off : tft_y_off;
        int x = ((tft_madctl & MAD_MX) ? (lw - 1 - vx) : vx) + ox;
        int y = ((tft_madctl & MAD_MY) ? (lh - 1 - vy) : vy) + oy;
        tft_spi_map_address(x, y, pc, line);
    }
    return *pc >= 0 && *pc < tft_gw && *line >= 0 && *line < tft_gh;
}

void soc_st7735_render_argb(uint32_t *dst, int *out_w, int *out_h)
{
    int vw, vh;
    tft_view_size(&vw, &vh);
    int ow = (tft_rot & 1) ? vh : vw;
    int oh = (tft_rot & 1) ? vw : vh;
    if (out_w) *out_w = ow;
    if (out_h) *out_h = oh;
    if (!dst) return;
    if (!tft_disp_on || tft_sleep || !tft_spi_backlight_lit()) {
        for (int i = 0; i < ow * oh; i++) dst[i] = 0xFF000000u;
        return;
    }
    for (int vy = 0; vy < vh; vy++) {
        for (int vx = 0; vx < vw; vx++) {
            int pc, line;
            uint16_t p = 0;   // non-display area (partial mode) and outside memory: black
            if (tft_view_to_memory(vx, vy, &pc, &line) && tft_line_in_partial(line))
                p = tft_display_color(tft_gram[tft_spi_scroll_line(line) * tft_gw + pc]);
            uint32_t r = ((p >> 11) & 0x1Fu) * 255u / 31u;
            uint32_t g = ((p >> 5)  & 0x3Fu) * 255u / 63u;
            uint32_t b = (p & 0x1Fu) * 255u / 31u;
            // Glass flip (panel glued mirrored), then the viewer rotation
            int sx = (tft_flip & TFT_FLIP_X) ? (vw - 1 - vx) : vx;
            int sy = (tft_flip & TFT_FLIP_Y) ? (vh - 1 - vy) : vy;
            int dx = sx, dy = sy;
            if (tft_rot == 1)      { dx = vh - 1 - sy; dy = sx; }
            else if (tft_rot == 2) { dx = vw - 1 - sx; dy = vh - 1 - sy; }
            else if (tft_rot == 3) { dx = sy;          dy = vw - 1 - sx; }
            dst[dy * ow + dx] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
}

uint16_t tft_spi_gram_read(int col, int row)
{
    if (col < 0 || col >= tft_gw || row < 0 || row >= tft_gh) return 0;
    return tft_gram[row * tft_gw + col];
}

void tft_spi_gram_size(int *gw, int *gh)
{
    if (gw) *gw = tft_gw;
    if (gh) *gh = tft_gh;
}

bool soc_st7735_save_ppm(const char *path)
{
    if (!path || !*path) return false;
    static uint32_t argb[TFT_MAX_W * TFT_MAX_H];
    int w = 0, h = 0;
    soc_st7735_render_argb(argb, &w, &h);
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) {
        uint8_t rgb[3] = {
            (uint8_t)((argb[i] >> 16) & 0xFFu),
            (uint8_t)((argb[i] >> 8) & 0xFFu),
            (uint8_t)(argb[i] & 0xFFu)
        };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    return true;
}

bool soc_st7735_save_png(const char *path)
{
    static uint32_t argb[TFT_MAX_W * TFT_MAX_H];
    int w = 0, h = 0;
    soc_st7735_render_argb(argb, &w, &h);
    return soc_save_argb_as_png(path, argb, w, h);
}
