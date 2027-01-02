#include "soc_internal.h"
#include <math.h>
#include "components/ssd1306.h"
#include "components/gpio.h"
#include "components/hspi.h"
#include "components/tft_spi.h"

// ---- Bit-banged I2C + Virtual SSD1306 (Rev 1.5) 128x64 OLED Display ----
#define SSD1306_MAX_W 128
#define SSD1306_MAX_H 64
#define SSD1306_PAGES (SSD1306_MAX_H / 8)
#define SSD1306_PLANE_HIST 8
#define SSD1306_GREY_WINDOW_US 300000ULL

enum { I2C_IDLE = 0, I2C_ADDR = 1, I2C_ACK_ADDR = 2, I2C_DATA = 3, I2C_ACK_DATA = 4, I2C_IGNORE = 5 };

typedef struct {
    uint64_t ts_us;
    uint8_t contrast;
    bool valid;
    uint8_t bits[SSD1306_MAX_H * SSD1306_MAX_W];
} SsdPlaneSnap;

static bool ssd_enabled = false;
static int ssd_bus_mode = SSD_BUS_I2C;
static int ssd_sda_pin = 2, ssd_scl_pin = 12, ssd_w = 128, ssd_h = 64;
static int ssd_mosi_pin = 13, ssd_sck_pin = 14, ssd_dc_pin = 5, ssd_cs_pin = 15;
static int ssd_color_mode = SSD_COLOR_YELLOW_BLUE, ssd_rot = 0;
static int ssd_ctrl = SSD_CTRL_SSD1306;
static int ssd_bb_prev_sck = 0, ssd_bb_bits = 0;
static uint8_t ssd_bb_shift = 0;
static uint8_t ssd_addr = 0x3C;
static int i2c_prev_sda = 1, i2c_prev_scl = 1;
static int i2c_state = I2C_IDLE, i2c_bits = 0;
static uint8_t i2c_shift = 0;
static bool ssd_ctrl_next = true, ssd_co = false, ssd_dc = false;
static uint8_t ssd_mem_mode = 2; // 0=horiz, 1=vert, 2=page (Rev 1.5 reset = page)
static uint8_t ssd_col = 0, ssd_page = 0;
static uint8_t ssd_col_start = 0, ssd_col_end = 127;
static uint8_t ssd_page_start = 0, ssd_page_end = 7;
static uint8_t ssd_cmd_pending = 0, ssd_cmd_args_left = 0, ssd_cmd_arg_idx = 0;
static uint8_t ssd_cmd_args[8];
// SSD1306 Rev 1.5 display control registers (reset defaults per Section 8.5 / Table 9-1)
static uint8_t ssd_start_line = 0;     // 40h..7Fh (0..63)
static uint8_t ssd_disp_offset = 0;    // D3h (0..63)
static uint8_t ssd_mux_ratio = 64;     // A8h (N+1, reset = 64)
static uint8_t ssd_contrast = 0x7Fu;   // 81h (0..255, reset = 7Fh)
static bool ssd_seg_remap = false;     // A0h/A1h
static bool ssd_com_flip = false;      // C0h/C8h
static bool ssd_invert = false;        // A6h/A7h
static bool ssd_entire_on = false;     // A4h/A5h
static bool ssd_display_on = false;    // AEh/AFh
static bool ssd_zoom = false;          // D6h bit 0
static uint8_t ssd_gddram[SSD1306_PAGES * SSD1306_MAX_W];
static uint64_t ssd_i2c_bytes = 0, ssd_data_bytes = 0;
static SsdPlaneSnap ssd_hist[SSD1306_PLANE_HIST];
static int ssd_hist_head = 0;
static bool ssd_dirty_since_cap = false;

static void scan_restart(void);

int soc_fdual_ssd_map(void)
{
    if (!ssd_enabled || ssd_bus_mode != SSD_BUS_I2C) return 0;
    if (ssd_sda_pin == 13 && ssd_scl_pin == 12) return 1; // Normal: MOSI(13)=SDA, MISO(12)=SCL
    if (ssd_sda_pin == 12 && ssd_scl_pin == 13) return 2; // Swapped: MISO(12)=SDA, MOSI(13)=SCL
    return 0;
}

bool ssd_hspi_active_check(int *dc_out)
{
    if (!ssd_enabled || ssd_bus_mode != SSD_BUS_HSPI) return false;
    if (ssd_cs_pin >= 0 && ((gpio_out >> ssd_cs_pin) & 1u)) return false;
    if (dc_out) *dc_out = (ssd_dc_pin >= 0) ? (int)((gpio_out >> ssd_dc_pin) & 1u) : 1;
    return true;
}

void soc_ssd1306_clear(void)
{
    memset(ssd_gddram, 0, sizeof(ssd_gddram));
    memset(ssd_hist, 0, sizeof(ssd_hist));
    ssd_hist_head = 0;
    ssd_dirty_since_cap = false;
    ssd_bb_bits = 0; ssd_bb_shift = 0;
    scan_restart();
}

void soc_ssd1306_config_ex(const ssd1306_cfg_t *cfg)
{
    if (!cfg) return;
    ssd_enabled = cfg->enabled;
    ssd_bus_mode = (cfg->bus_mode >= 0 && cfg->bus_mode <= SSD_BUS_BITBANG_SPI) ? cfg->bus_mode : SSD_BUS_I2C;
    ssd_sda_pin = cfg->sda_pin;
    ssd_scl_pin = cfg->scl_pin;
    ssd_addr = cfg->addr & 0x7Fu;
    ssd_mosi_pin = cfg->mosi_pin;
    ssd_sck_pin = cfg->sck_pin;
    ssd_dc_pin = cfg->dc_pin;
    ssd_cs_pin = cfg->cs_pin;
    if (cfg->w > 0 && cfg->w <= SSD1306_MAX_W) ssd_w = cfg->w;
    if (cfg->h > 0 && cfg->h <= SSD1306_MAX_H) ssd_h = cfg->h;
    ssd_color_mode = (cfg->color_mode >= 0 && cfg->color_mode <= SSD_COLOR_YELLOW) ? cfg->color_mode : SSD_COLOR_YELLOW_BLUE;
    ssd_rot = cfg->rotation & 3;
    ssd_ctrl = (cfg->controller >= SSD_CTRL_SSD1306 && cfg->controller <= SSD_CTRL_SSD1309) ? cfg->controller : SSD_CTRL_SSD1306;
    ssd_col_end = (uint8_t)(ssd_w - 1);
    ssd_page_end = (uint8_t)((ssd_h / 8) - 1);
    memset(ssd_hist, 0, sizeof(ssd_hist));
    ssd_hist_head = 0;
    ssd_dirty_since_cap = false;
    ssd_bb_bits = 0; ssd_bb_shift = 0;
    scan_restart();
}

void soc_ssd1306_get_config(ssd1306_cfg_t *out)
{
    if (!out) return;
    out->enabled = ssd_enabled;
    out->bus_mode = ssd_bus_mode;
    out->sda_pin = ssd_sda_pin;
    out->scl_pin = ssd_scl_pin;
    out->addr = ssd_addr;
    out->mosi_pin = ssd_mosi_pin;
    out->sck_pin = ssd_sck_pin;
    out->dc_pin = ssd_dc_pin;
    out->cs_pin = ssd_cs_pin;
    out->w = ssd_w;
    out->h = ssd_h;
    out->color_mode = ssd_color_mode;
    out->rotation = ssd_rot;
    out->controller = ssd_ctrl;
}

void soc_ssd1306_config(bool enabled, int sda_pin, int scl_pin, uint8_t addr, int w, int h)
{
    ssd_enabled = enabled;
    ssd_sda_pin = sda_pin;
    ssd_scl_pin = scl_pin;
    ssd_addr = addr & 0x7Fu;
    if (w > 0 && w <= SSD1306_MAX_W) ssd_w = w;
    if (h > 0 && h <= SSD1306_MAX_H) ssd_h = h;
    ssd_col_end = (uint8_t)(ssd_w - 1);
    ssd_page_end = (uint8_t)((ssd_h / 8) - 1);
    memset(ssd_hist, 0, sizeof(ssd_hist));
    ssd_hist_head = 0;
    ssd_dirty_since_cap = false;
}

void soc_ssd1306_stats(uint64_t *i2c_bytes, uint64_t *data_bytes)
{
    if (i2c_bytes) *i2c_bytes = ssd_i2c_bytes;
    if (data_bytes) *data_bytes = ssd_data_bytes;
}

// SSD1306 Rev 1.5 Table 10-1 (C0h) & Table 10-2 (C8h) COM/Offset/StartLine/Mux mapping.
// On a standard rotated-180 128x64 OLED module (matching LovyanGFX setRotation(2)),
// COM63 is at top (y=0), COM0 is at bottom (y=63), SEG127 is at left (x=0), SEG0 at right (x=127).
// One lit pixel of COM row j (0..mux-1) at column x: the part of the evaluation that does not depend on where j is on the glass.
static inline bool ssd1306_eval_row_pixel(int x, int j)
{
    int row = ssd_com_flip ? (((int)ssd_mux_ratio - 1) - j) : j;
    if (ssd_zoom) row >>= 1;
    int gy = (row + (int)ssd_start_line) & 63;
    int col_off = (ssd_w == 64 && ssd_col_start >= 32) ? 32 : (ssd_w == 72 && ssd_col_start >= 28) ? 28 : 0;
    int gx = col_off + (ssd_seg_remap ? x : (ssd_w - 1 - x));
    bool on = ssd_entire_on ? true
                            : (((ssd_gddram[(gy >> 3) * SSD1306_MAX_W + gx] >> (gy & 7)) & 1u) != 0);
    if (ssd_invert) on = !on;
    return on;
}

static inline bool ssd1306_eval_pixel(int x, int y)
{
    if (!ssd_display_on) return false;
    int c = (ssd_h - 1) - y;
    int j = ssd_com_flip ? ((c - (int)ssd_disp_offset) & 63)
                         : ((c + (int)ssd_disp_offset) & 63);
    if (j >= (int)ssd_mux_ratio) return false;
    return ssd1306_eval_row_pixel(x, j);
}

// ---- The scan (SSD1306 rev 1.5 section 8.x: the driver walks over the COM rows all the time) ----
// One COM row is lit at a time, from whatever is in GDDRAM at that moment, at the contrast set at that moment. A write that lands
// while the pointer is in the middle of the glass therefore shows old rows above the pointer and new rows below it (tearing), and a
// picture written while MUX is parked on other rows never shows old rows. The light of every row goes into 1/240 s slices; the
// rendered picture is the average of the last SSD1306_SCAN_WINDOW_US of them.
// The row time is INFERRED, not measured: the datasheet gives the frame rate as a function of the D5h setting, the real value of a
// panel is its own secret. Default 64 rows in 9600 us (about 104 Hz, the datasheet's typical value at D5h = 0x80).
#define SCAN_SLICE_US (1000000.0 / 240.0)
#define SCAN_SLICES 24                      // 100 ms
#define SCAN_WINDOW_US (SCAN_SLICES * SCAN_SLICE_US)
static double scan_frame_us = 9600.0;       // 64 rows; 0 = scan off (snapshot model)
static double scan_row_us, scan_next, scan_start;
static int scan_j;
static uint64_t scan_slice;                 // index of the slice being filled
static uint16_t scan_ring[SCAN_SLICES][SSD1306_MAX_H][SSD1306_MAX_W];
static FILE *scan_file;
static const char *scan_path;

void soc_ssd1306_set_scan(double frame_us) { scan_frame_us = frame_us > 0 ? frame_us : 0; }
void soc_ssd1306_set_scan_out(const char *path)
{
    if (scan_file) { fclose(scan_file); scan_file = NULL; }
    scan_path = path;
}
bool soc_ssd1306_scan_active(void) { return scan_frame_us > 0; }

static void scan_restart(void)
{
    memset(scan_ring, 0, sizeof(scan_ring));
    scan_row_us = scan_frame_us / 64.0;
    scan_start = scan_next = (double)now_us();
    scan_slice = (uint64_t)(scan_next / SCAN_SLICE_US);
    scan_j = 0;
}

static void scan_close_slice(void)
{
    if (scan_path && !scan_file) scan_file = fopen(scan_path, "wb");
    if (scan_file) for (int y = 0; y < ssd_h; y++) fwrite(scan_ring[scan_slice % SCAN_SLICES][y], 2, (size_t)ssd_w, scan_file);
    scan_slice++;
    memset(scan_ring[scan_slice % SCAN_SLICES], 0, sizeof(scan_ring[0]));
}

static void scan_to_now(void)
{
    if (scan_frame_us <= 0 || !ssd_enabled) return;
    if (scan_row_us != scan_frame_us / 64.0 || (double)now_us() < scan_next) scan_restart();
    const double now = (double)now_us();
    // A long gap changes nothing on the glass: only the last window can matter.
    if (now - scan_next > 2 * SCAN_WINDOW_US && !scan_file) {
        const double skip = now - scan_next - SCAN_WINDOW_US;
        scan_next += skip - fmod(skip, scan_row_us);
        scan_j = (int)(fmod(scan_j + skip / scan_row_us, 64.0));
        memset(scan_ring, 0, sizeof(scan_ring));
        scan_slice = (uint64_t)(scan_next / SCAN_SLICE_US);
    }
    while (scan_next + scan_row_us <= now) {
        scan_next += scan_row_us;
        while ((double)(scan_slice + 1) * SCAN_SLICE_US <= scan_next) scan_close_slice();
        if (scan_j >= (int)ssd_mux_ratio) scan_j = 0;
        if (ssd_display_on) {
            const int j = scan_j, c = ssd_com_flip ? (j + (int)ssd_disp_offset) & 63 : (j - (int)ssd_disp_offset) & 63, y = (ssd_h - 1) - c;
            if (y >= 0 && y < ssd_h) {
                uint16_t *px = scan_ring[scan_slice % SCAN_SLICES][y];
                for (int x = 0; x < ssd_w; x++)
                    if (ssd1306_eval_row_pixel(x, j)) px[x] = (uint16_t)(px[x] + ssd_contrast);
            }
        }
        scan_j++;
    }
}

// Brightness 0..1 of pixel (x,y): contrast * time lit, over the window, against a pixel that is lit in every row time of a 64-row frame.
static float scan_level(int x, int y)
{
    const double elapsed = (double)now_us() - scan_start;
    double win = (double)(SCAN_SLICES - 1) * SCAN_SLICE_US + (scan_next - (double)scan_slice * SCAN_SLICE_US);
    if (elapsed < win) win = elapsed > scan_row_us ? elapsed : scan_row_us;
    double sum = 0;
    for (int k = 0; k < SCAN_SLICES; k++) sum += scan_ring[k][y][x];
    double lvl = sum * scan_row_us * 64.0 / (win * 255.0);
    return lvl > 1.0 ? 1.0f : (float)lvl;
}

static void ssd1306_capture_plane(void)
{
    if (!ssd_display_on || ssd_mux_ratio < 32) return;
    SsdPlaneSnap *sp = &ssd_hist[ssd_hist_head];
    sp->ts_us = now_us();
    sp->contrast = ssd_contrast;
    sp->valid = true;
    for (int y = 0; y < ssd_h; y++) {
        uint8_t *dst = &sp->bits[y * SSD1306_MAX_W];
        for (int x = 0; x < ssd_w; x++) {
            dst[x] = ssd1306_eval_pixel(x, y) ? 1u : 0u;
        }
    }
    ssd_hist_head = (ssd_hist_head + 1) % SSD1306_PLANE_HIST;
    ssd_dirty_since_cap = false;
}

static void ssd1306_exec_cmd(uint8_t b)
{
    scan_to_now();
    if (ssd_cmd_args_left > 0) {
        if (ssd_cmd_arg_idx < sizeof(ssd_cmd_args)) ssd_cmd_args[ssd_cmd_arg_idx++] = b;
        ssd_cmd_args_left--;
        if (ssd_cmd_args_left == 0) {
            if (ssd_cmd_pending == 0x20) {
                ssd_mem_mode = ssd_cmd_args[0] & 3u;
            } else if (ssd_cmd_pending == 0x21) {
                ssd_col_start = ssd_cmd_args[0] & 0x7Fu;
                ssd_col_end = ssd_cmd_args[1] & 0x7Fu;
                ssd_col = ssd_col_start;
            } else if (ssd_cmd_pending == 0x22) {
                ssd_page_start = ssd_cmd_args[0] & 7u;
                ssd_page_end = ssd_cmd_args[1] & 7u;
                ssd_page = ssd_page_start;
            } else if (ssd_cmd_pending == 0x81) {
                uint8_t nc = ssd_cmd_args[0];
                if (nc != ssd_contrast && ssd_mux_ratio >= 32 && ssd_dirty_since_cap) {
                    ssd1306_capture_plane();
                }
                ssd_contrast = nc;
            } else if (ssd_cmd_pending == 0xA8) {
                uint8_t nm = (uint8_t)((ssd_cmd_args[0] & 0x3Fu) + 1u);
                if (ssd_mux_ratio >= 32 && nm < 32 && ssd_dirty_since_cap) {
                    ssd1306_capture_plane();
                }
                ssd_mux_ratio = nm;
            } else if (ssd_cmd_pending == 0xD3) {
                ssd_disp_offset = ssd_cmd_args[0] & 0x3Fu;
            } else if (ssd_cmd_pending == 0xD6) {
                ssd_zoom = (ssd_cmd_args[0] & 1u) != 0;
            }
        }
        return;
    }
    if (b <= 0x0Fu) {
        ssd_col = (uint8_t)((ssd_col & 0xF0u) | (b & 0x0Fu));
    } else if (b >= 0x10u && b <= 0x1Fu) {
        ssd_col = (uint8_t)((ssd_col & 0x0Fu) | ((b & 0x0Fu) << 4));
    } else if (b >= 0x40u && b <= 0x7Fu) {
        ssd_start_line = b & 0x3Fu;
    } else if (b >= 0xB0u && b <= 0xB7u) {
        ssd_page = b & 7u;
    } else if (b == 0xA0u || b == 0xA1u) {
        ssd_seg_remap = (b == 0xA1u);
    } else if (b == 0xC0u || b == 0xC8u) {
        ssd_com_flip = (b == 0xC8u);
    } else if (b == 0xA4u || b == 0xA5u) {
        ssd_entire_on = (b == 0xA5u);
    } else if (b == 0xA6u || b == 0xA7u) {
        ssd_invert = (b == 0xA7u);
    } else if (b == 0xAEu || b == 0xAFu) {
        ssd_display_on = (b == 0xAFu);
    } else if (b == 0x20u || b == 0x23u || b == 0x81u || b == 0x8Du || b == 0xA8u ||
               b == 0xD3u || b == 0xD5u || b == 0xD6u || b == 0xD9u || b == 0xDAu || b == 0xDBu) {
        ssd_cmd_pending = b;
        ssd_cmd_args_left = 1;
        ssd_cmd_arg_idx = 0;
    } else if (b == 0x21u || b == 0x22u || b == 0xA3u) {
        ssd_cmd_pending = b;
        ssd_cmd_args_left = 2;
        ssd_cmd_arg_idx = 0;
    } else if (b == 0x29u || b == 0x2Au) {
        ssd_cmd_pending = b;
        ssd_cmd_args_left = 5;
        ssd_cmd_arg_idx = 0;
    } else if (b == 0x26u || b == 0x27u) {
        ssd_cmd_pending = b;
        ssd_cmd_args_left = 6;
        ssd_cmd_arg_idx = 0;
    }
}

static void ssd1306_write_data(uint8_t b)
{
    int col_off = (ssd_ctrl == SSD_CTRL_SH1106) ? 2 : 0;
    int dc = (int)ssd_col - col_off;
    if (ssd_page < SSD1306_PAGES && dc >= 0 && dc < SSD1306_MAX_W) {
        scan_to_now();
        ssd_gddram[ssd_page * SSD1306_MAX_W + dc] = b;
        ssd_dirty_since_cap = true;
    }
    ssd_data_bytes++;
    if (ssd_mem_mode == 0) { // Horizontal
        if (ssd_col >= ssd_col_end) {
            ssd_col = ssd_col_start;
            ssd_page = (ssd_page >= ssd_page_end) ? ssd_page_start : (uint8_t)(ssd_page + 1);
        } else {
            ssd_col++;
        }
    } else if (ssd_mem_mode == 1) { // Vertical
        if (ssd_page >= ssd_page_end) {
            ssd_page = ssd_page_start;
            ssd_col = (ssd_col >= ssd_col_end) ? ssd_col_start : (uint8_t)(ssd_col + 1);
        } else {
            ssd_page++;
        }
    } else { // Page addressing
        if (ssd_ctrl == SSD_CTRL_SH1106) ssd_col = (uint8_t)((ssd_col + 1) >= 132 ? 0 : (ssd_col + 1));
        else ssd_col = (uint8_t)((ssd_col + 1) & 0x7Fu);
    }
}

static void ssd1306_i2c_byte(uint8_t b)
{
    if (ssd_ctrl_next) {
        ssd_co = (b & 0x80u) != 0;
        ssd_dc = (b & 0x40u) != 0;
        ssd_ctrl_next = false;
        return;
    }
    if (ssd_dc) ssd1306_write_data(b);
    else ssd1306_exec_cmd(b);
    if (ssd_co) ssd_ctrl_next = true;
}

static int i2c_master_level(int pin)
{
    if (pin < 0 || pin > 15) return 1;
    if (pin_func(pin) == gpio_func_of(pin) && ((gpio_en >> pin) & 1u)) {
        if (!((gpio_out >> pin) & 1u)) return 0;
    }
    return 1;
}

void (*ssd1306_ack_hook)(int low);       // set by a host with more than 16 pins (esp32emu): drives its SDA pad itself

static void ssd_set_ack(int low)
{
    if (ssd1306_ack_hook) { ssd1306_ack_hook(low); return; }
    if (ssd_sda_pin < 0 || ssd_sda_pin > 15) return;
    ext_level[ssd_sda_pin] = low ? 0 : -1;
    if (low) level_now &= ~(1u << ssd_sda_pin);
    else if (pin_level(ssd_sda_pin)) level_now |= (1u << ssd_sda_pin);
    else level_now &= ~(1u << ssd_sda_pin);
}

void ssd1306_spi_byte(uint8_t b, int dc)
{
    ssd_i2c_bytes++;
    if (dc) ssd1306_write_data(b);
    else ssd1306_exec_cmd(b);
}

void soc_bitbang_spi_step(void)
{
    tft_spi_bitbang_step(pin_level, &hspi_tx_bytes);
    if (ssd_enabled && ssd_bus_mode == SSD_BUS_BITBANG_SPI && ssd_mosi_pin >= 0 && ssd_sck_pin >= 0) {
        bool cs_active = (ssd_cs_pin < 0) || (pin_level(ssd_cs_pin) == 0);
        int sck = pin_level(ssd_sck_pin);
        if (!cs_active) {
            ssd_bb_bits = 0;
            ssd_bb_shift = 0;
        } else if (ssd_bb_prev_sck == 0 && sck == 1) {
            ssd_bb_shift = (uint8_t)((ssd_bb_shift << 1) | (uint8_t)(pin_level(ssd_mosi_pin) & 1));
            ssd_bb_bits++;
            if (ssd_bb_bits == 8) {
                int dc = (ssd_dc_pin >= 0) ? (pin_level(ssd_dc_pin) & 1) : 1;
                ssd1306_spi_byte(ssd_bb_shift, dc);
                ssd_bb_bits = 0;
                ssd_bb_shift = 0;
            }
        }
        ssd_bb_prev_sck = sck;
    }
}

void soc_i2c_feed(int sda, int scl)
{
    if (!ssd_enabled || ssd_bus_mode != SSD_BUS_I2C) return;
    if (sda == i2c_prev_sda && scl == i2c_prev_scl) return;

    if (scl == 1 && i2c_prev_scl == 1 && i2c_prev_sda == 1 && sda == 0) {
        // START / Repeated START
        i2c_state = I2C_ADDR;
        i2c_bits = 0;
        i2c_shift = 0;
        ssd_ctrl_next = true;
        ssd_co = false;
        ssd_dc = false;
        ssd_set_ack(0);
    } else if (scl == 1 && i2c_prev_scl == 1 && i2c_prev_sda == 0 && sda == 1) {
        // STOP
        i2c_state = I2C_IDLE;
        i2c_bits = 0;
        ssd_set_ack(0);
    } else if (i2c_prev_scl == 0 && scl == 1) {
        // SCL rising: sample bit
        if (i2c_state == I2C_ADDR || i2c_state == I2C_DATA) {
            i2c_shift = (uint8_t)((i2c_shift << 1) | (uint8_t)sda);
            i2c_bits++;
        }
    } else if (i2c_prev_scl == 1 && scl == 0) {
        // SCL falling: drive or release ACK
        if ((i2c_state == I2C_ADDR || i2c_state == I2C_DATA) && i2c_bits == 8) {
            if (i2c_state == I2C_ADDR) {
                if (((i2c_shift >> 1) == ssd_addr) && ((i2c_shift & 1u) == 0)) {
                    ssd_set_ack(1);
                    i2c_state = I2C_ACK_ADDR;
                } else {
                    ssd_set_ack(0);
                    i2c_state = I2C_IGNORE;
                }
            } else {
                ssd_i2c_bytes++;
                ssd1306_i2c_byte(i2c_shift);
                ssd_set_ack(1);
                i2c_state = I2C_ACK_DATA;
            }
            i2c_bits = 0;
            i2c_shift = 0;
        } else if (i2c_state == I2C_ACK_ADDR || i2c_state == I2C_ACK_DATA) {
            ssd_set_ack(0);
            i2c_state = I2C_DATA;
        }
    }
    i2c_prev_sda = sda;
    i2c_prev_scl = scl;
}

void soc_i2c_step(void)
{
    if (!ssd_enabled || ssd_bus_mode != SSD_BUS_I2C || ssd_sda_pin < 0 || ssd_scl_pin < 0) return;
    // While HSPI drives both lines (dual-line I2C on GPIO13/12) only hspi_phase() feeds the bus. Reading the pins as
    // GPIO here gave SDA = SCL = 1 on any other pin's edge, a false START in the middle of a transaction.
    if (ssd_sda_pin <= 15 && ssd_scl_pin <= 15 && pin_func(ssd_sda_pin) != gpio_func_of(ssd_sda_pin)
        && pin_func(ssd_scl_pin) != gpio_func_of(ssd_scl_pin)) return;
    soc_i2c_feed(i2c_master_level(ssd_sda_pin), i2c_master_level(ssd_scl_pin));
}

static inline float ssd_srgb_to_linear(float c)
{
    return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

static inline float ssd_linear_to_srgb(float l)
{
    if (l <= 0.0f) return 0.0f;
    if (l >= 1.0f) return 1.0f;
    return l <= 0.0031308f ? l * 12.92f : 1.055f * powf(l, 1.0f / 2.4f) - 0.055f;
}

static inline void ssd_lit_rgb(uint32_t base_rgb, float level, uint8_t out[3])
{
    if (level <= 0.0f) {
        out[0] = 0; out[1] = 0; out[2] = 0;
        return;
    }
    if (level >= 1.0f) {
        out[0] = (uint8_t)((base_rgb >> 16) & 0xFFu);
        out[1] = (uint8_t)((base_rgb >> 8) & 0xFFu);
        out[2] = (uint8_t)(base_rgb & 0xFFu);
        return;
    }
    for (int ch = 0; ch < 3; ch++) {
        int sh = 16 - 8 * ch;
        float lin = ssd_srgb_to_linear((float)((base_rgb >> sh) & 0xFFu) / 255.0f) * level;
        float srgb = ssd_linear_to_srgb(lin);
        int v = (int)(srgb * 255.0f + 0.5f);
        out[ch] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
}

bool soc_ssd1306_is_enabled(void)
{
    return ssd_enabled;
}

void soc_ssd1306_render_argb(uint32_t *dst, int *out_w, int *out_h)
{
    int ow = (ssd_rot & 1) ? ssd_h : ssd_w;
    int oh = (ssd_rot & 1) ? ssd_w : ssd_h;
    if (out_w) *out_w = ow;
    if (out_h) *out_h = oh;
    if (!dst) return;
    const bool scanned = scan_frame_us > 0;
    if (scanned) scan_to_now();
    if (!scanned && ssd_display_on && ssd_mux_ratio >= 32 && ssd_dirty_since_cap) {
        ssd1306_capture_plane();
    }
    // Collect most recent snapshot per distinct contrast within the recent window (matches desktop/device_host.h)
    uint64_t tnow = now_us();
    const SsdPlaneSnap *planes[4];
    int n_planes = 0;
    for (int step = 0; step < SSD1306_PLANE_HIST && n_planes < 4; step++) {
        int idx = (ssd_hist_head - 1 - step + SSD1306_PLANE_HIST) % SSD1306_PLANE_HIST;
        const SsdPlaneSnap *sp = &ssd_hist[idx];
        if (!sp->valid) continue;
        if (tnow >= sp->ts_us && (tnow - sp->ts_us) > SSD1306_GREY_WINDOW_US) continue;
        bool dup = false;
        for (int k = 0; k < n_planes; k++) {
            if (planes[k]->contrast == sp->contrast) { dup = true; break; }
        }
        if (!dup) planes[n_planes++] = sp;
    }
    for (int y = 0; y < ssd_h; y++) {
        uint32_t base_rgb = 0x5AC8FFu;
        if (ssd_color_mode == SSD_COLOR_YELLOW_BLUE) base_rgb = (y < 16) ? 0xFFD23Cu : 0x5AC8FFu;
        else if (ssd_color_mode == SSD_COLOR_WHITE)  base_rgb = 0xF2F6FFu;
        else if (ssd_color_mode == SSD_COLOR_BLUE)   base_rgb = 0x4CC3FFu;
        else                                         base_rgb = 0xFFD23Cu;
        for (int x = 0; x < ssd_w; x++) {
            float level = 0.0f;
            if (scanned) {
                level = scan_level(x, y);
            } else if (n_planes >= 2) {
                float sum = 0.0f;
                for (int k = 0; k < n_planes; k++) {
                    if (planes[k]->bits[y * SSD1306_MAX_W + x]) {
                        sum += (float)planes[k]->contrast / 255.0f;
                    }
                }
                level = sum / (float)n_planes;
            } else {
                level = ssd1306_eval_pixel(x, y) ? ((float)ssd_contrast / 255.0f) : 0.0f;
            }
            uint8_t rgb[3];
            ssd_lit_rgb(base_rgb, level, rgb);
            int dx = x, dy = y;
            if (ssd_rot == 1)      { dx = ssd_h - 1 - y; dy = x; }
            else if (ssd_rot == 2) { dx = ssd_w - 1 - x; dy = ssd_h - 1 - y; }
            else if (ssd_rot == 3) { dx = y;             dy = ssd_w - 1 - x; }
            dst[dy * ow + dx] = 0xFF000000u | ((uint32_t)rgb[0] << 16) | ((uint32_t)rgb[1] << 8) | (uint32_t)rgb[2];
        }
    }
}


bool soc_ssd1306_save_png(const char *path)
{
    static uint32_t argb[SSD1306_MAX_W * SSD1306_MAX_H];
    int w = 0, h = 0;
    soc_ssd1306_render_argb(argb, &w, &h);
    return soc_save_argb_as_png(path, argb, w, h);
}

bool soc_ssd1306_save_ppm(const char *path)
{
    if (!path || !*path) return false;
    static uint32_t argb[SSD1306_MAX_W * SSD1306_MAX_H];
    int w = 0, h = 0;
    soc_ssd1306_render_argb(argb, &w, &h);
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) {
        uint32_t p = argb[i];
        uint8_t rgb[3] = { (uint8_t)((p >> 16) & 0xFFu), (uint8_t)((p >> 8) & 0xFFu), (uint8_t)(p & 0xFFu) };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    return true;
}

