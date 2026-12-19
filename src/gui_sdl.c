// Optional SDL2 interactive display window + menu bar for esp8266emu (ST7735 + SSD1306).
// Build with: make gui  (or MSYS2 UCRT64: build-win.bat)
#ifdef HAVE_SDL2

#define SDL_MAIN_HANDLED
#include <SDL.h>
#include "emu.h"
#include "net.h"
#include "components/gpio_expander.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#endif

#define GUI_GAP_PX      8
#define GUI_MENUBAR_H   26
#define GUI_ITEM_H      22
#define GUI_SEP_H       9
#define GUI_DROP_PAD    6

// Compact 5x7 ASCII bitmap font (chars 32..126), column-major 5 bytes/glyph (bit 0 = top row)
static const uint8_t FONT5X7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},{0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},{0x36,0x49,0x55,0x22,0x50},{0x00,0x05,0x03,0x00,0x00},
    {0x00,0x1C,0x22,0x41,0x00},{0x00,0x41,0x22,0x1C,0x00},{0x14,0x08,0x3E,0x08,0x14},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x60,0x60,0x00,0x00},{0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E},{0x00,0x36,0x36,0x00,0x00},{0x00,0x56,0x36,0x00,0x00},
    {0x08,0x14,0x22,0x41,0x00},{0x14,0x14,0x14,0x14,0x14},{0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x51,0x09,0x06},
    {0x32,0x49,0x79,0x41,0x3E},{0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},{0x3E,0x41,0x49,0x49,0x7A},
    {0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},{0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40},{0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},
    {0x01,0x01,0x7F,0x01,0x01},{0x3F,0x40,0x40,0x40,0x3F},{0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63},{0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},{0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x7F,0x00},{0x04,0x02,0x01,0x02,0x04},{0x40,0x40,0x40,0x40,0x40},
    {0x00,0x01,0x02,0x04,0x00},{0x20,0x54,0x54,0x54,0x78},{0x7F,0x48,0x44,0x44,0x38},{0x38,0x44,0x44,0x44,0x20},
    {0x38,0x44,0x44,0x48,0x7F},{0x38,0x54,0x54,0x54,0x18},{0x08,0x7E,0x09,0x01,0x02},{0x0C,0x52,0x52,0x52,0x3E},
    {0x7F,0x08,0x04,0x04,0x78},{0x00,0x44,0x7D,0x40,0x00},{0x20,0x40,0x44,0x3D,0x00},{0x7F,0x10,0x28,0x44,0x00},
    {0x00,0x41,0x7F,0x40,0x00},{0x7C,0x04,0x18,0x04,0x78},{0x7C,0x08,0x04,0x04,0x78},{0x38,0x44,0x44,0x44,0x38},
    {0x7C,0x14,0x14,0x14,0x08},{0x08,0x14,0x14,0x18,0x7C},{0x7C,0x08,0x04,0x04,0x08},{0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3F,0x44,0x40,0x20},{0x3C,0x40,0x40,0x20,0x7C},{0x1C,0x20,0x40,0x20,0x1C},{0x3C,0x40,0x30,0x40,0x3C},
    {0x44,0x28,0x10,0x28,0x44},{0x0C,0x50,0x50,0x50,0x3C},{0x44,0x64,0x54,0x4C,0x44},{0x00,0x08,0x36,0x41,0x00},
    {0x00,0x00,0x7F,0x00,0x00},{0x00,0x41,0x36,0x08,0x00},{0x08,0x04,0x08,0x10,0x08}
};

static void draw_text(SDL_Renderer *ren, int x, int y, const char *txt, int sc, SDL_Color col)
{
    SDL_SetRenderDrawColor(ren, col.r, col.g, col.b, col.a);
    int cx = x;
    for (const unsigned char *p = (const unsigned char *)txt; *p; p++) {
        unsigned char c = *p;
        if (c >= 32 && c <= 126) {
            const uint8_t *g = FONT5X7[c - 32];
            for (int col_i = 0; col_i < 5; col_i++) {
                uint8_t bits = g[col_i];
                for (int row_i = 0; row_i < 7; row_i++) {
                    if (bits & (1u << row_i)) {
                        SDL_Rect r = { cx + col_i * sc, y + row_i * sc, sc, sc };
                        SDL_RenderFillRect(ren, &r);
                    }
                }
            }
        }
        cx += 6 * sc;
    }
}

static int text_width(const char *txt, int sc)
{
    return (int)strlen(txt) * 6 * sc;
}

static SDL_Window   *g_win = NULL;
static SDL_Renderer *g_ren = NULL;
static SDL_Texture  *g_tex = NULL;
static uint32_t     *g_fb  = NULL;
static int g_fb_w = 0, g_fb_h = 0;
static int g_mode = GUI_MODE_AUTO;
static int g_active_layout = GUI_MODE_TFT;
static int g_scale = 4;
static int g_fps_target = 30;
static uint64_t g_frame_ns = 33333333ull;
static uint64_t g_last_draw_ns = 0;
static uint64_t g_last_poll_ns = 0;
static bool g_ready = false;
static SDL_AudioDeviceID g_audio_dev = 0;

// Virtual Pushbuttons (up to 6 concurrent, Force LOW or Force HIGH, any keyboard key)
#define MAX_BUTTONS 6
typedef struct {
    bool        enabled;
    int         pin;         // 0..16
    int         press_level; // 0 = Force LOW, 1 = Force HIGH
    SDL_Keycode key;
    bool        pressed;
} vbtn_t;

static vbtn_t g_btns[MAX_BUTTONS];
static bool   g_btns_inited = false;
static int    g_buzz_slot = 0;
static int    g_btn_slot = 0;
static int    g_btn_bind_slot = -1; // >=0: waiting for next keypress to bind

static void btns_ensure_init(void)
{
    if (g_btns_inited) return;
    g_btns_inited = true;
    static const int DEF_PINS[MAX_BUTTONS] = { 0, 2, 4, 5, 12, 14 };
    static const SDL_Keycode DEF_KEYS[MAX_BUTTONS] = { SDLK_b, SDLK_n, SDLK_m, SDLK_z, SDLK_x, SDLK_c };
    for (int i = 0; i < MAX_BUTTONS; i++) {
        g_btns[i].enabled = false;
        g_btns[i].pin = DEF_PINS[i];
        g_btns[i].press_level = 0; // Force LOW (classic pull-up button)
        g_btns[i].key = DEF_KEYS[i];
        g_btns[i].pressed = false;
    }
}

static void btn_sync_gpio(int i)
{
    if (i < 0 || i >= MAX_BUTTONS || !g_btns[i].enabled) return;
    int lv = g_btns[i].pressed ? g_btns[i].press_level : (g_btns[i].press_level ? 0 : 1);
    soc_set_input(g_btns[i].pin, lv);
}

static bool btn_any_pressed(void)
{
    for (int i = 0; i < MAX_BUTTONS; i++)
        if (g_btns[i].enabled && g_btns[i].pressed) return true;
    return false;
}

static bool btn_key_is_bound(SDL_Keycode sym)
{
    for (int i = 0; i < MAX_BUTTONS; i++)
        if (g_btns[i].enabled && g_btns[i].key == sym) return true;
    return false;
}

// Serial Remote Input (Minespclone web/remote.html protocol: $K:<mask>, $L:<dx>,<dy>, $A:*, $B:1..5, $T)
enum { SER_KB_OFF = 0, SER_KB_ASCII = 1, SER_KB_MINESPCLONE = 2 };
#define SER_ACTION_COUNT 14
typedef struct {
    const char *name;
    int         mask_bit;  // 0..9 for $K:<mask> held bits, -1 for one-shot packet
    const char *oneshot;
    SDL_Keycode key;
    bool        down;
} ser_bind_t;

static ser_bind_t g_ser_binds[SER_ACTION_COUNT] = {
    { "Move Forward",   0, NULL,        SDLK_w,      false },
    { "Move Back",      1, NULL,        SDLK_s,      false },
    { "Strafe Left",    2, NULL,        SDLK_a,      false },
    { "Strafe Right",   3, NULL,        SDLK_d,      false },
    { "Jump / Select",  4, NULL,        SDLK_SPACE,  false },
    { "Sprint",         5, NULL,        SDLK_LSHIFT, false },
    { "Look Left",      6, NULL,        SDLK_LEFT,   false },
    { "Look Right",     7, NULL,        SDLK_RIGHT,  false },
    { "Look Up",        8, NULL,        SDLK_UP,     false },
    { "Look Down",      9, NULL,        SDLK_DOWN,   false },
    { "Mine ($A:M)",   -1, "$A:M\n",    SDLK_e,      false },
    { "Place ($A:P)",  -1, "$A:P\n",    SDLK_q,      false },
    { "Menu ($A:MENU)",-1, "$A:MENU\n", SDLK_m,      false },
    { "Stats ($T)",    -1, "$T\n",      SDLK_TAB,    false },
};

static int      g_ser_kb_mode   = SER_KB_MINESPCLONE;
static int      g_ser_slot      = 0;
static int      g_ser_bind_slot = -1; // >=0: waiting for next keypress to bind serial action
static uint32_t g_ser_mask      = 0;
static uint64_t g_ser_last_k_ns = 0;

static bool     g_mouse_capture  = false;
static int      g_mouse_sens     = 3; // mrad per pixel (matches web/remote.html ~3.0)
static bool     g_mouse_invert_y = false;
static int      g_mouse_dx       = 0;
static int      g_mouse_dy       = 0;
static int      g_hotbar_slot    = 1; // 1..5

static void gui_send_uart_str(const char *str)
{
    if (!str || !emu_is_loaded()) return;
    size_t n = strlen(str);
    if (n > 0) soc_uart_rx(0, (const uint8_t *)str, (int)n);
}

static void ser_send_mask(uint32_t mask, uint64_t now_ns)
{
    g_ser_mask = mask;
    g_ser_last_k_ns = now_ns;
    char pkt[24];
    snprintf(pkt, sizeof pkt, "$K:%u\n", (unsigned)mask);
    gui_send_uart_str(pkt);
}

static void ser_release_all(uint64_t now_ns)
{
    bool any = (g_ser_mask != 0);
    for (int i = 0; i < SER_ACTION_COUNT; i++) {
        if (g_ser_binds[i].down) { g_ser_binds[i].down = false; any = true; }
    }
    if (any) ser_send_mask(0, now_ns);
}

static uint32_t ser_compute_mask(void)
{
    uint32_t m = 0;
    for (int i = 0; i < SER_ACTION_COUNT; i++) {
        if (g_ser_binds[i].mask_bit >= 0 && g_ser_binds[i].down)
            m |= (1u << g_ser_binds[i].mask_bit);
    }
    return m;
}

static void gui_audio_cb(void *userdata, Uint8 *stream, int len)
{
    (void)userdata;
    int samples = len / (int)sizeof(int16_t);
    soc_buzzer_mix_audio((int16_t *)stream, samples, 44100);
}

// Menu bar state
static int g_open_menu = -1; // -1=none, 0=File, 1=Emulation, 2=Module, 3=Debug, 4=Help
static int g_modal = 0;      // 0=none, 1=Controls, 2=Wiring, 3=About
static bool g_dbg_panel = false;
static int  g_dbg_tab = 0; // 0=Disasm, 1=Stack, 2=Memory, 3=SysRegs, 4=MemMap
static int  g_hex_mode = 0; // 0=none, 1=Add BP, 2=Disasm Goto, 3=Memory Goto, 4=MemMap Goto, 5=Byte Edit, 6=MIPS, 7=LA Label, 8=UART0 Send, 9=Open Firmware Path
static char g_bp_hex[64] = "";
static char g_path_input[512] = "";
static SDL_Rect g_idle_btn_open = {0, 0, 0, 0};
static SDL_Rect g_idle_btn_path = {0, 0, 0, 0};
static uint32_t g_dbg_line_addr[18];
static int  g_dbg_line_y[18];
static int  g_dbg_line_cnt = 0;
static SDL_Rect g_dbg_panel_rect;
static SDL_Rect g_dbg_btns[6];
static SDL_Rect g_dbg_tab_rects[9];
static SDL_Rect g_brd_pin_rects[17];
static SDL_Rect g_pcf_pin_rects[8];
static bool     g_con_follow = true;
static int      g_con_scroll = 0;
static int      g_la_pins[LA_CHANNELS] = { 14, 13, 12, 4, 5, 2, 16, 0 };
static int      g_la_trig_pin = 14;
static int      g_la_zoom_idx = 6; // default 1ms
#define LA_ZOOM_COUNT 11
static const uint64_t LA_SPANS_US[LA_ZOOM_COUNT] = { 2, 5, 10, 25, 50, 200, 1000, 5000, 20000, 100000, 500000 };
static const char    *LA_SPAN_LBL[LA_ZOOM_COUNT] = { "2us", "5us", "10us", "25us", "50us", "200us", "1ms", "5ms", "20ms", "100ms", "500ms" };
#define LA_RATE_COUNT 14
static const uint32_t LA_RATE_DIVS[LA_RATE_COUNT] = { 1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192 };
static const char    *LA_RATE_LBL[LA_RATE_COUNT]  = {
    "80MHz", "40MHz", "20MHz", "10MHz", "5MHz", "2.5MHz", "1.25MHz",
    "625kHz", "312kHz", "156kHz", "78.1kHz", "39.1kHz", "19.5kHz", "9.77kHz"
};
static const char    *LA_RATE_MENU[LA_RATE_COUNT] = {
    "80 MHz     (/1)",    "40 MHz     (/2)",    "20 MHz     (/4)",
    "10 MHz     (/8)",    "5 MHz      (/16)",   "2.5 MHz    (/32)",
    "1.25 MHz   (/64)",   "625 kHz    (/128)",  "312.5 kHz  (/256)",
    "156.25 kHz (/512)",  "78.1 kHz   (/1024)", "39.1 kHz   (/2048)",
    "19.5 kHz   (/4096)", "9.77 kHz   (/8192)"
};
#define LA_EXP_COUNT 4
static const char    *LA_EXP_MENU[LA_EXP_COUNT] = {
    "VCD Waveform (.vcd)",
    "CSV with timestamp (.csv)",
    "CSV no timestamp (.csv)",
    "RAW 8-bit binary (.bin)"
};
#define LA_PALETTE_COUNT 12
static const SDL_Color LA_PALETTE[LA_PALETTE_COUNT] = {
    {  56, 189, 248, 255 }, // Sky
    {  74, 222, 128, 255 }, // Emerald
    { 250, 204,  21, 255 }, // Gold
    { 251, 146,  60, 255 }, // Orange
    { 232, 121, 249, 255 }, // Fuchsia
    {  34, 211, 238, 255 }, // Cyan
    { 163, 230,  53, 255 }, // Lime
    { 248, 113, 113, 255 }, // Coral
    { 167, 139, 250, 255 }, // Violet
    {  45, 212, 191, 255 }, // Teal
    { 251, 113, 133, 255 }, // Rose
    { 226, 232, 240, 255 }, // White
};
static int      g_la_col_idx[LA_CHANNELS] = { 0, 1, 2, 3, 4, 5, 6, 7 };
static bool     g_la_hidden[LA_CHANNELS] = { false, false, false, false, false, false, false, false };
static char     g_la_names[LA_CHANNELS][16] = { "CH0", "CH1", "CH2", "CH3", "CH4", "CH5", "CH6", "CH7" };
static int      g_la_edit_ch = -1;
static int      g_la_rate_idx = 0; // 0 = 80 MHz (/1)
static float    g_la_trig_pos = 0.25f; // 0.05..0.95 window trigger alignment
static bool     g_la_trig_sliding = false;
static SDL_Rect g_la_trig_bar_rect = { 0, 0, 0, 0 };
static int64_t  g_la_pan_ticks = 0;
static bool     g_la_panning = false;
static int      g_la_pan_x0 = 0;
static int64_t  g_la_pan_ticks0 = 0;
static SDL_Rect g_la_wave_rect = { 0, 0, 0, 0 };
static uint64_t g_la_last_trig_tick = 0;
static uint64_t g_la_last_base_end = 0;
#define LA_CAP_COUNT 9
static const struct { const char *btn; const char *menu; int edges; uint64_t dur_us; } LA_CAPS[LA_CAP_COUNT] = {
    { "Max",   "Max (Full Ring)",       0,       0 },
    { "1ms",   "Live 1 ms (rolling)",   0,    1000 },
    { "10ms",  "Live 10 ms (rolling)",  0,   10000 },
    { "50ms",  "Live 50 ms (rolling)",  0,   50000 },
    { "200ms", "Live 200 ms (rolling)", 0,  200000 },
    { "1s",    "Live 1 s (rolling)",    0, 1000000 },
    { "256e",  "Cap 256 edges",       256,       0 },
    { "1Ke",   "Cap 1024 edges",     1024,       0 },
    { "4Ke",   "Cap 4096 edges",     4096,       0 },
};
static int      g_la_cap_idx = 0;
static bool     g_la_rate_dd_open = false;
static bool     g_la_exp_dd_open = false;
static bool     g_la_ch_dd_open = false;
static bool     g_la_cap_dd_open = false;
static SDL_Rect g_la_rate_btn = { 0, 0, 0, 0 };
static SDL_Rect g_la_exp_btn  = { 0, 0, 0, 0 };
static SDL_Rect g_la_ch_btn   = { 0, 0, 0, 0 };
static SDL_Rect g_la_cap_btn  = { 0, 0, 0, 0 };
static SDL_Rect g_la_rate_dd_rect = { 0, 0, 0, 0 };
static SDL_Rect g_la_exp_dd_rect  = { 0, 0, 0, 0 };
static SDL_Rect g_la_ch_dd_rect   = { 0, 0, 0, 0 };
static SDL_Rect g_la_cap_dd_rect  = { 0, 0, 0, 0 };
static SDL_Rect g_la_col_rects[LA_CHANNELS];
static SDL_Rect g_la_hide_rects[LA_CHANNELS];
static SDL_Rect g_la_name_rects[LA_CHANNELS];
static SDL_Rect g_la_pin_rects[LA_CHANNELS];
static la_sample_t g_la_snap[4096];

static void la_apply_trig_align(uint64_t trig_tick, uint64_t base_end) {
    uint64_t span_ticks = LA_SPANS_US[g_la_zoom_idx] * 160ull;
    uint64_t desired_end = trig_tick + (uint64_t)((double)span_ticks * (1.0 - (double)g_la_trig_pos));
    g_la_pan_ticks = (int64_t)desired_end - (int64_t)base_end;
}
static uint32_t g_edit_addr = DRAM_BASE;
static uint8_t  g_edit_old = 0;
static int      g_mem_grid_x = 0, g_mem_grid_y = 0, g_mem_grid_rows = 0;
static uint32_t g_prof_row_addr[16];
static int      g_prof_row_y[16];
static int      g_prof_row_cnt = 0;
static int      g_prof_mode = 0; // 0=CPU, 1=iCache
static int      g_prof_unit = 0; // 0=Pct (%), 1=Units (#)
static SDL_Rect g_dbg_sub_btns[16];
static int  g_dbg_sub_cnt = 0;
static int  g_dbg_sub_ids[16];

// Disasm / Stack / Memory viewer state
static bool     g_dis_follow = true;
static uint32_t g_dis_base = IRAM_BASE;
static int32_t  g_stack_off = 0;
static uint32_t g_mem_addr = DRAM_BASE;
static bool     g_mem_dd_open = false;
static SDL_Rect g_mem_dd_btn;
static SDL_Rect g_mem_dd_rect;

// Memory Pixel Canvas (RGB Access Heatmap) state
static uint32_t g_map_addr = DRAM_BASE;
static int      g_map_preset = 0;
static int      g_map_size_idx = 1; // 0=4KB(64x64), 1=8KB(128x64), 2=16KB(128x128)
static bool     g_map_dd_open = false;
static SDL_Rect g_map_dd_btn;
static SDL_Rect g_map_dd_rect;
static SDL_Rect g_map_canvas_rect;
static SDL_Texture *g_map_tex = NULL;
static int      g_map_tex_w = 0, g_map_tex_h = 0;
static float    g_map_r_heat[DBG_MEM_MAX_SIZE];
static float    g_map_b_heat[DBG_MEM_MAX_SIZE];
static uint32_t g_map_last_r[DBG_MEM_MAX_SIZE];
static uint32_t g_map_last_w[DBG_MEM_MAX_SIZE];
static uint32_t g_map_pix[DBG_MEM_MAX_SIZE];
static uint64_t g_map_prev_cycles = 0;
static uint64_t g_map_prev_ns = 0;
static bool     g_map_rel_mode = false;
static uint32_t g_map_max_r = 0, g_map_max_w = 0;

typedef struct { const char *name; uint32_t addr; int mode; } MemRegionPreset;
static const MemRegionPreset MEM_PRESETS[] = {
    { "DRAM (0x3FFE8000)",       DRAM_BASE,     0 },
    { "DRAM Stack (SP)",         DRAM_BASE,     1 },
    { "IRAM (0x40100000)",       IRAM_BASE,     0 },
    { "ICache/Flash (40200000)", FLASHMAP_BASE, 0 },
    { "Boot ROM (0x40000000)",   ROM_BASE,      0 },
    { "RTC Mem (0x60001000)",    RTCMEM_BASE,   0 },
    { "Peripherals (60000000)",  PERI_BASE,     0 },
    { "Follow PC",               IRAM_BASE,     2 },
    { "Custom Hex...",           DRAM_BASE,     3 },
};
#define MEM_PRESET_COUNT ((int)(sizeof(MEM_PRESETS) / sizeof(MEM_PRESETS[0])))

static void map_clear_heat(void)
{
    memset(g_map_r_heat, 0, sizeof g_map_r_heat);
    memset(g_map_b_heat, 0, sizeof g_map_b_heat);
    memset(g_map_last_r, 0, sizeof g_map_last_r);
    memset(g_map_last_w, 0, sizeof g_map_last_w);
    memset(g_mem_watch.r_cnt, 0, sizeof g_mem_watch.r_cnt);
    memset(g_mem_watch.w_cnt, 0, sizeof g_mem_watch.w_cnt);
}

static void map_dims(int *w_out, int *h_out, uint32_t *sz_out)
{
    static const int W[3] = { 64, 128, 128 };
    static const int H[3] = { 64,  64, 128 };
    int idx = (g_map_size_idx >= 0 && g_map_size_idx < 3) ? g_map_size_idx : 1;
    if (w_out)  *w_out  = W[idx];
    if (h_out)  *h_out  = H[idx];
    if (sz_out) *sz_out = (uint32_t)(W[idx] * H[idx]);
}

static void map_sync_watcher(void)
{
    if (!g_dbg_panel || g_dbg_tab != 4) {
        g_mem_watch.active = false;
        return;
    }
    uint32_t sz = 8192u;
    map_dims(NULL, NULL, &sz);
    uint32_t want_base = g_map_addr;
    if (g_map_preset == 1) {
        uint32_t sp = C.a[1];
        want_base = (sp >= DRAM_BASE + sz / 2) ? ((sp - sz / 2) & ~0xFFu) : DRAM_BASE;
        g_map_addr = want_base;
    } else if (g_map_preset == 7) {
        want_base = C.pc & ~0xFFu;
        g_map_addr = want_base;
    }
    if (!g_mem_watch.active || g_mem_watch.base != want_base || g_mem_watch.size != sz) {
        g_mem_watch.base = want_base;
        g_mem_watch.size = sz;
        map_clear_heat();
        g_mem_watch.active = true;
    }
}
static int g_mouse_x = 0, g_mouse_y = 0;
static char g_toast[160] = "";
static uint64_t g_toast_until_ns = 0;

// Telemetry state for window title
static uint64_t g_tel_last_ns = 0;
static uint64_t g_tel_last_cycles = 0;
static uint64_t g_tel_last_virt_us = 0;
static uint32_t g_tel_frames = 0;
static double g_tel_fps = 0.0, g_tel_mips = 0.0, g_tel_pct = 0.0;

static void gui_toast(const char *msg, uint64_t now_ns)
{
    snprintf(g_toast, sizeof(g_toast), "%s", msg ? msg : "");
    g_toast_until_ns = now_ns + 2600000000ull;
}

static void gui_set_mouse_capture(bool on, uint64_t now_ns)
{
    if (g_mouse_capture == on) return;
    g_mouse_capture = on;
    g_mouse_dx = 0;
    g_mouse_dy = 0;
    if (on) {
        g_open_menu = -1;
        g_modal = 0;
    }
    SDL_SetRelativeMouseMode(on ? SDL_TRUE : SDL_FALSE);
    if (now_ns != 0)
        gui_toast(on ? "Mouse captured for Serial Look (F4 / ESC to release)" : "Mouse capture released", now_ns);
}

// Native file open/save dialogs (Win32 GetOpenFileNameA / Linux zenity or kdialog)
static bool gui_pick_file(bool save_mode, const char *title, const char *filter_desc,
                          const char *filter_ext, char *out, size_t out_cap)
{
    if (!out || out_cap < 4) return false;
    out[0] = 0;
#ifdef _WIN32
    OPENFILENAMEA ofn;
    memset(&ofn, 0, sizeof(ofn));
    char filter[256];
    int n = snprintf(filter, sizeof(filter) - 2, "%s", filter_desc);
    filter[n++] = '\0';
    n += snprintf(filter + n, sizeof(filter) - (size_t)n - 2, "%s", filter_ext);
    filter[n++] = '\0';
    n += snprintf(filter + n, sizeof(filter) - (size_t)n - 2, "All Files (*.*)");
    filter[n++] = '\0';
    n += snprintf(filter + n, sizeof(filter) - (size_t)n - 2, "*.*");
    filter[n++] = '\0';
    filter[n] = '\0';

    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = out;
    ofn.nMaxFile = (DWORD)out_cap;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | (save_mode ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    return save_mode ? (GetSaveFileNameA(&ofn) != 0) : (GetOpenFileNameA(&ofn) != 0);
#else
    (void)filter_desc;
    char cmd[512];
    if (save_mode) {
        snprintf(cmd, sizeof(cmd),
            "if command -v zenity >/dev/null 2>&1; then zenity --file-selection --save --confirm-overwrite --title='%s' 2>/dev/null; "
            "elif command -v kdialog >/dev/null 2>&1; then kdialog --getsavefilename . '%s' 2>/dev/null; fi",
            title, filter_ext);
    } else {
        snprintf(cmd, sizeof(cmd),
            "if command -v zenity >/dev/null 2>&1; then zenity --file-selection --title='%s' --file-filter='%s' --file-filter='All files | *' 2>/dev/null; "
            "elif command -v kdialog >/dev/null 2>&1; then kdialog --getopenfilename . '%s' 2>/dev/null; fi",
            title, filter_ext, filter_ext);
    }
    FILE *fp = popen(cmd, "r");
    if (!fp) return false;
    if (fgets(out, (int)out_cap, fp)) {
        size_t l = strlen(out);
        while (l > 0 && (out[l - 1] == '\n' || out[l - 1] == '\r')) out[--l] = 0;
    }
    pclose(fp);
    return out[0] != 0;
#endif
}

static int resolve_layout(int requested)
{
    if (requested != GUI_MODE_AUTO) return requested;
    bool tft = soc_st7735_is_enabled();
    bool oled = soc_ssd1306_is_enabled();
    if (!oled) return GUI_MODE_TFT;
    if (!tft) return GUI_MODE_OLED;
    uint64_t tx = 0, px = 0;
    soc_hspi_stats(&tx, &px);
    return (px > 0) ? GUI_MODE_DUAL : GUI_MODE_OLED;
}

static void gui_resize_window(int fb_w, int fb_h)
{
    int win_w = fb_w * g_scale;
    int win_h = fb_h * g_scale + GUI_MENUBAR_H;
    if (win_w < 460) win_w = 460;
    if (win_h < 320) win_h = 320;
    if (win_w > 1600) { win_h = (win_h - GUI_MENUBAR_H) * 1600 / win_w + GUI_MENUBAR_H; win_w = 1600; }
    if (win_h > 980)  { win_w = win_w * (980 - GUI_MENUBAR_H) / (win_h - GUI_MENUBAR_H); win_h = 980; }
    SDL_SetWindowSize(g_win, win_w, win_h);
}

static bool gui_rebuild_surface(int layout, bool do_resize)
{
    int st_w = 128, st_h = 128;
    int ssd_w = 128, ssd_h = 64;
    soc_st7735_render_argb(NULL, &st_w, &st_h);
    soc_ssd1306_render_argb(NULL, &ssd_w, &ssd_h);

    int w = st_w, h = st_h;
    if (layout == GUI_MODE_OLED) {
        w = ssd_w; h = ssd_h;
    } else if (layout == GUI_MODE_DUAL) {
        w = st_w + GUI_GAP_PX + ssd_w;
        h = (st_h > ssd_h) ? st_h : ssd_h;
    }

    if (w == g_fb_w && h == g_fb_h && g_tex && g_fb) {
        g_active_layout = layout;
        if (do_resize) gui_resize_window(w, h);
        return true;
    }

    g_mem_watch.active = false;
    if (g_map_tex) { SDL_DestroyTexture(g_map_tex); g_map_tex = NULL; }
    if (g_tex) { SDL_DestroyTexture(g_tex); g_tex = NULL; }
    free(g_fb);
    g_fb = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!g_fb) return false;

    g_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888,
                              SDL_TEXTUREACCESS_STREAMING, w, h);
    if (!g_tex) return false;

    g_fb_w = w;
    g_fb_h = h;
    g_active_layout = layout;
    if (do_resize) gui_resize_window(w, h);
    return true;
}

// ---- Menu Definitions ----
typedef enum {
    MI_SEP = 0,
    MI_FILE_OPEN, MI_FILE_BOOTLOADER, MI_FILE_PART_1000, MI_FILE_PART_10000,
    MI_FILE_CLOSE, MI_FILE_SHOT_PNG, MI_FILE_SHOT_PNG_AS, MI_FILE_SHOT, MI_FILE_SAVE_FLASH, MI_FILE_EXIT,
    MI_EMU_PAUSE, MI_EMU_HARD_RESET, MI_EMU_SOFT_RESET,
    MI_EMU_SPEED, MI_EMU_HALF, MI_EMU_DOUBLE, MI_EMU_SET_MIPS, MI_EMU_CPU, MI_EMU_LAYOUT, MI_EMU_SCALE, MI_EMU_FPS,
    MI_MOD_ST_EN, MI_MOD_ST_CTRL, MI_MOD_ST_RES, MI_MOD_ST_ROT, MI_MOD_ST_BUS, MI_MOD_ST_DC, MI_MOD_ST_CS, MI_MOD_ST_MOSI, MI_MOD_ST_SCK,
    MI_MOD_ST_WIN, MI_MOD_ST_OFFX, MI_MOD_ST_OFFY, MI_MOD_ST_FLIP, MI_MOD_ST_BL, MI_MOD_ST_BL_LVL, MI_MOD_ST_GRAM,
    MI_MOD_SSD_EN, MI_MOD_SSD_CTRL, MI_MOD_SSD_BUS, MI_MOD_SSD_RES, MI_MOD_SSD_ROT, MI_MOD_SSD_COLOR, MI_MOD_SSD_PRESET,
    MI_MOD_SSD_PIN1, MI_MOD_SSD_PIN2, MI_MOD_SSD_PIN3, MI_MOD_SSD_PIN4,
    MI_MOD_HC595_EN, MI_MOD_HC595_BUS, MI_MOD_HC595_CNT, MI_MOD_PCF_EN, MI_MOD_PCF_ADDR, MI_MOD_LA,
    MI_IO_BZ_SLOT, MI_IO_BZ_EN, MI_IO_BZ_TYPE, MI_IO_BZ_PIN, MI_IO_BZ_FREQ, MI_IO_BZ_POL,
    MI_IO_BTN_SLOT, MI_IO_BTN_EN, MI_IO_BTN_PIN, MI_IO_BTN_LVL, MI_IO_BTN_KEY,
    MI_IO_SER_MODE, MI_IO_SER_SLOT, MI_IO_SER_KEY, MI_IO_MOUSE_CAP, MI_IO_MOUSE_SENS, MI_IO_MOUSE_INVY,
    MI_DBG_PANEL, MI_DBG_MEMMAP, MI_DBG_PROF, MI_DBG_LOAD_MAP, MI_DBG_STEP1, MI_DBG_STEP10, MI_DBG_PAUSE, MI_DBG_SPEED,
    MI_DBG_BP_PC, MI_DBG_BP_HEX, MI_DBG_BP_CLR, MI_DBG_DUMP,
    MI_HELP_CONTROLS, MI_HELP_WIRING, MI_HELP_ABOUT
} MenuItemId;

typedef struct {
    MenuItemId id;
    bool keep_open;
} MenuEntry;

static const MenuEntry MENU_FILE[] = {
    { MI_FILE_OPEN, false },
    { MI_FILE_BOOTLOADER, false },
    { MI_FILE_PART_1000, false },
    { MI_FILE_PART_10000, false },
    { MI_SEP, true },
    { MI_FILE_CLOSE, false },
    { MI_FILE_SHOT_PNG, false },
    { MI_FILE_SHOT_PNG_AS, false },
    { MI_FILE_SHOT, false },
    { MI_FILE_SAVE_FLASH, false },
    { MI_SEP, true },
    { MI_FILE_EXIT, false },
};

static const MenuEntry MENU_EMU[] = {
    { MI_EMU_PAUSE, false },
    { MI_EMU_HARD_RESET, false },
    { MI_EMU_SOFT_RESET, false },
    { MI_SEP, true },
    { MI_EMU_SPEED, true },
    { MI_EMU_HALF, true },
    { MI_EMU_DOUBLE, true },
    { MI_EMU_SET_MIPS, false },
    { MI_EMU_CPU, true },
    { MI_SEP, true },
    { MI_EMU_LAYOUT, true },
    { MI_EMU_SCALE, true },
    { MI_EMU_FPS, true },
};

static const MenuEntry MENU_MOD[] = {
    { MI_MOD_ST_EN, true },
    { MI_MOD_ST_CTRL, true },
    { MI_MOD_ST_RES, true },
    { MI_MOD_ST_ROT, true },
    { MI_MOD_ST_BUS, true },
    { MI_MOD_ST_DC, true },
    { MI_MOD_ST_CS, true },
    { MI_MOD_ST_MOSI, true },
    { MI_MOD_ST_SCK, true },
    { MI_MOD_ST_WIN, true },
    { MI_MOD_ST_OFFX, true },
    { MI_MOD_ST_OFFY, true },
    { MI_MOD_ST_FLIP, true },
    { MI_MOD_ST_BL, true },
    { MI_MOD_ST_BL_LVL, true },
    { MI_MOD_ST_GRAM, true },
    { MI_SEP, true },
    { MI_MOD_SSD_EN, true },
    { MI_MOD_SSD_CTRL, true },
    { MI_MOD_SSD_BUS, true },
    { MI_MOD_SSD_RES, true },
    { MI_MOD_SSD_ROT, true },
    { MI_MOD_SSD_COLOR, true },
    { MI_MOD_SSD_PRESET, true },
    { MI_MOD_SSD_PIN1, true },
    { MI_MOD_SSD_PIN2, true },
    { MI_MOD_SSD_PIN3, true },
    { MI_MOD_SSD_PIN4, true },
    { MI_SEP, true },
    { MI_MOD_HC595_EN, true },
    { MI_MOD_HC595_BUS, true },
    { MI_MOD_HC595_CNT, true },
    { MI_MOD_PCF_EN, true },
    { MI_MOD_PCF_ADDR, true },
    { MI_SEP, true },
    { MI_MOD_LA, false },
};

static const MenuEntry MENU_IO[] = {
    { MI_IO_SER_MODE, true },
    { MI_IO_SER_SLOT, true },
    { MI_IO_SER_KEY, false },
    { MI_IO_MOUSE_CAP, false },
    { MI_IO_MOUSE_SENS, true },
    { MI_IO_MOUSE_INVY, true },
    { MI_SEP, true },
    { MI_IO_BZ_SLOT, true },
    { MI_IO_BZ_EN, true },
    { MI_IO_BZ_TYPE, true },
    { MI_IO_BZ_PIN, true },
    { MI_IO_BZ_FREQ, true },
    { MI_IO_BZ_POL, true },
    { MI_SEP, true },
    { MI_IO_BTN_SLOT, true },
    { MI_IO_BTN_EN, true },
    { MI_IO_BTN_PIN, true },
    { MI_IO_BTN_LVL, true },
    { MI_IO_BTN_KEY, false },
};

static const MenuEntry MENU_HELP[] = {
    { MI_HELP_CONTROLS, false },
    { MI_HELP_WIRING, false },
    { MI_SEP, true },
    { MI_HELP_ABOUT, false },
};

static const MenuEntry MENU_DBG[] = {
    { MI_DBG_PANEL, false },
    { MI_DBG_MEMMAP, false },
    { MI_DBG_PROF, false },
    { MI_DBG_LOAD_MAP, false },
    { MI_SEP, true },
    { MI_DBG_STEP1, true },
    { MI_DBG_STEP10, true },
    { MI_DBG_PAUSE, false },
    { MI_DBG_SPEED, true },
    { MI_SEP, true },
    { MI_DBG_BP_PC, true },
    { MI_DBG_BP_HEX, false },
    { MI_DBG_BP_CLR, true },
    { MI_SEP, true },
    { MI_DBG_DUMP, false },
};

static const char *TOP_LABELS[6] = { "File", "Emulation", "Module", "I/O", "Debug", "Help" };
static const int   TOP_X[6]      = { 6, 46, 118, 174, 208, 256 };
static const int   TOP_W[6]      = { 36, 68, 52, 30, 44, 38 };

static const MenuEntry *get_menu_entries(int m, int *count)
{
    if (m == 0) { *count = (int)(sizeof(MENU_FILE) / sizeof(MENU_FILE[0])); return MENU_FILE; }
    if (m == 1) { *count = (int)(sizeof(MENU_EMU)  / sizeof(MENU_EMU[0]));  return MENU_EMU; }
    if (m == 2) { *count = (int)(sizeof(MENU_MOD)  / sizeof(MENU_MOD[0]));  return MENU_MOD; }
    if (m == 3) { *count = (int)(sizeof(MENU_IO)   / sizeof(MENU_IO[0]));   return MENU_IO; }
    if (m == 4) { *count = (int)(sizeof(MENU_DBG)  / sizeof(MENU_DBG[0]));  return MENU_DBG; }
    if (m == 5) { *count = (int)(sizeof(MENU_HELP) / sizeof(MENU_HELP[0])); return MENU_HELP; }
    *count = 0; return NULL;
}

typedef struct { uint32_t ipf; double spd; const char *label; } SpeedStep;
static const SpeedStep DBG_SPEED_LADDER[] = {
    {       1u, 0.0, "1 insn/f" },
    {       2u, 0.0, "2 insn/f" },
    {       4u, 0.0, "4 insn/f" },
    {       8u, 0.0, "8 insn/f" },
    {      16u, 0.0, "16 insn/f" },
    {      32u, 0.0, "32 insn/f" },
    {      64u, 0.0, "64 insn/f" },
    {     128u, 0.0, "128 insn/f" },
    {     256u, 0.0, "256 insn/f" },
    {     512u, 0.0, "512 insn/f" },
    {    1024u, 0.0, "1K insn/f" },
    {    2048u, 0.0, "2K insn/f" },
    {    4096u, 0.0, "4K insn/f" },
    {    8192u, 0.0, "8K insn/f" },
    {   16384u, 0.0, "16K insn/f" },
    {   32768u, 0.0, "32K insn/f" },
    {   65536u, 0.0, "64K insn/f" },
    {  131072u, 0.0, "128K insn/f" },
    {  262144u, 0.0, "256K insn/f" },
    {  524288u, 0.0, "512K insn/f" },
    { 1048576u, 0.0, "1M insn/f" },
    {       0u, 0.5, "0.5x (40MHz)" },
    {       0u, 1.0, "1.0x (80MHz/RT)" },
};
#define DBG_SPEED_N ((int)(sizeof(DBG_SPEED_LADDER) / sizeof(DBG_SPEED_LADDER[0])))

static int dbg_speed_idx(void)
{
    uint32_t ipf = emu_get_insns_per_frame();
    double spd = emu_get_speed();
    for (int i = 0; i < DBG_SPEED_N; i++) {
        if (ipf > 0) {
            if (DBG_SPEED_LADDER[i].ipf == ipf) return i;
        } else if (DBG_SPEED_LADDER[i].ipf == 0 && DBG_SPEED_LADDER[i].spd == spd) {
            return i;
        }
    }
    return DBG_SPEED_N - 1;
}

static void dbg_speed_step(int dir, uint64_t now_ns)
{
    int idx = dbg_speed_idx();
    idx = (idx + dir + DBG_SPEED_N) % DBG_SPEED_N;
    emu_set_insns_per_frame(DBG_SPEED_LADDER[idx].ipf);
    emu_set_speed(DBG_SPEED_LADDER[idx].spd);
    char m[64];
    snprintf(m, sizeof m, "Debug Speed: %s", DBG_SPEED_LADDER[idx].label);
    gui_toast(m, now_ns);
}

static const char *gpio_pin_label(int pin)
{
    static const char *LABELS[17] = {
        "GPIO0 / D3 (FLASH)",
        "GPIO1 / TX (UART0)",
        "GPIO2 / D4 (TX1/LED)",
        "GPIO3 / RX (UART0)",
        "GPIO4 / D2 (I2C SDA)",
        "GPIO5 / D1 (I2C SCL)",
        "GPIO6 (SPI Flash)",
        "GPIO7 (SPI Flash)",
        "GPIO8 (SPI Flash)",
        "GPIO9 / SD2",
        "GPIO10 / SD3",
        "GPIO11 (SPI Flash)",
        "GPIO12 / D6 (HSPI MISO)",
        "GPIO13 / D7 (HSPI MOSI)",
        "GPIO14 / D5 (HSPI SCK)",
        "GPIO15 / D8 (HSPI CS)",
        "GPIO16 / D0 (WAKE)",
    };
    if (pin < 0) return "Always Active";
    if (pin <= 16) return LABELS[pin];
    return "GPIO ?";
}

static void format_menu_label(MenuItemId id, char *buf, size_t cap)
{
    st7735_cfg_t st;  soc_st7735_get_config(&st);
    ssd1306_cfg_t ol; soc_ssd1306_get_config(&ol);
    double spd = emu_get_speed();

    switch (id) {
    case MI_FILE_OPEN:        snprintf(buf, cap, "Open Firmware (.bin/.elf)...  Ctrl+O"); break;
    case MI_FILE_BOOTLOADER:  snprintf(buf, cap, "Load Bootloader @ 0x00000..."); break;
    case MI_FILE_PART_1000:   snprintf(buf, cap, "Load Partial .bin @ 0x01000..."); break;
    case MI_FILE_PART_10000:  snprintf(buf, cap, "Load Partial .bin @ 0x10000..."); break;
    case MI_FILE_CLOSE:       snprintf(buf, cap, "Close Firmware                Ctrl+W"); break;
    case MI_FILE_SHOT_PNG:    snprintf(buf, cap, "Capture PNG Screenshot           F12"); break;
    case MI_FILE_SHOT_PNG_AS: snprintf(buf, cap, "Capture PNG As..."); break;
    case MI_FILE_SHOT:        snprintf(buf, cap, "Save PPM Snapshot"); break;
    case MI_FILE_SAVE_FLASH:  snprintf(buf, cap, "Save Flash Image (.bin)..."); break;
    case MI_FILE_EXIT:        snprintf(buf, cap, "Exit                          Ctrl+Q"); break;

    case MI_EMU_PAUSE:        snprintf(buf, cap, "%s Emulation                     F6", emu_is_paused() ? "Resume" : "Pause "); break;
    case MI_EMU_HARD_RESET:   snprintf(buf, cap, "Hard Reset (Power Cycle)          F5"); break;
    case MI_EMU_SOFT_RESET:   snprintf(buf, cap, "Soft Reset                  Shift+F5"); break;
    case MI_EMU_SPEED:
        if (emu_get_insns_per_frame() > 0)
            snprintf(buf, cap, "Speed:        < %u insn/f >", (unsigned)emu_get_insns_per_frame());
        else if (spd <= 0.0)
            snprintf(buf, cap, "Speed:        < Unlimited (Max) >");
        else
            snprintf(buf, cap, "Speed:        < %.3gx (%.2f MIPS) >", spd, spd * (double)emu_get_cpu_mhz());
        break;
    case MI_EMU_HALF:         snprintf(buf, cap, "  Halve Emulation Speed (/2)"); break;
    case MI_EMU_DOUBLE:       snprintf(buf, cap, "  Double Emulation Speed (x2)"); break;
    case MI_EMU_SET_MIPS:     snprintf(buf, cap, "  Set Target MIPS (Keyboard)..."); break;
    case MI_EMU_CPU:          snprintf(buf, cap, "Guest CPU:    < %u MHz >", (unsigned)emu_get_cpu_mhz()); break;
    case MI_EMU_LAYOUT: {
        const char *ln = g_mode == GUI_MODE_AUTO ? "Auto" : g_mode == GUI_MODE_TFT ? "TFT Only" :
                         g_mode == GUI_MODE_OLED ? "OLED Only" : "Dual";
        snprintf(buf, cap, "Layout:       < %s >", ln);
        break;
    }
    case MI_EMU_SCALE:        snprintf(buf, cap, "Scale:        < %dx >", g_scale); break;
    case MI_EMU_FPS:          snprintf(buf, cap, "GUI FPS:      < %d Hz >", g_fps_target); break;

    case MI_MOD_ST_EN:        snprintf(buf, cap, "SPI TFT:      [%s]", st.enabled ? "ON " : "OFF"); break;
    case MI_MOD_ST_CTRL: {
        static const char *cn[] = { "ST7735", "ST7789", "ILI9341", "ILI9488", "GC9A01", "ST7796" };
        int c = (st.controller >= 0 && st.controller < 6) ? st.controller : 0;
        snprintf(buf, cap, "  Controller: < %s >", cn[c]);
        break;
    }
    case MI_MOD_ST_RES:       snprintf(buf, cap, "  Resolution: < %dx%d >", st.w, st.h); break;
    case MI_MOD_ST_ROT:       snprintf(buf, cap, "  Rotation:   < %d deg >", (st.rotation & 3) * 90); break;
    case MI_MOD_ST_BUS:       snprintf(buf, cap, "  SPI Bus:    < %s >", st.bus_mode == ST_BUS_HSPI ? "Hardware HSPI" : "Bit-bang SPI"); break;
    case MI_MOD_ST_DC:        snprintf(buf, cap, "  DC Pin:     < %s >", gpio_pin_label(st.dc_pin)); break;
    case MI_MOD_ST_CS:
        if (st.cs_pin < 0)    snprintf(buf, cap, "  CS Pin:     < Always Active >");
        else                  snprintf(buf, cap, "  CS Pin:     < %s >", gpio_pin_label(st.cs_pin));
        break;
    case MI_MOD_ST_MOSI:      snprintf(buf, cap, "  MOSI (BB):  < %s >", gpio_pin_label(st.mosi_pin)); break;
    case MI_MOD_ST_SCK:       snprintf(buf, cap, "  SCK  (BB):  < %s >", gpio_pin_label(st.sck_pin)); break;
    case MI_MOD_ST_WIN:       snprintf(buf, cap, "  Window:     < %s >", st.window_fixed ? "Fixed (GRAM)" : "Follow MADCTL"); break;
    case MI_MOD_ST_OFFX:      snprintf(buf, cap, "  Offset X:   < %d >", st.x_off); break;
    case MI_MOD_ST_OFFY:      snprintf(buf, cap, "  Offset Y:   < %d >", st.y_off); break;
    case MI_MOD_ST_FLIP: {
        static const char *fl[] = { "None", "X (mirror)", "Y (mirror)", "X+Y" };
        snprintf(buf, cap, "  Glass Flip: < %s >", fl[st.flip & 3]);
        break;
    }
    case MI_MOD_ST_BL:
        if (st.bl_pin < 0)    snprintf(buf, cap, "  Backlight:  < None (always lit) >");
        else                  snprintf(buf, cap, "  Backlight:  < %s >", gpio_pin_label(st.bl_pin));
        break;
    case MI_MOD_ST_BL_LVL:    snprintf(buf, cap, "  BL Active:  < %s >", st.bl_active_low ? "Low" : "High"); break;
    case MI_MOD_ST_GRAM:      snprintf(buf, cap, "  Power-on RAM: < %s >", st.gram_random ? "Noise" : "Black"); break;

    case MI_MOD_SSD_EN:       snprintf(buf, cap, "OLED Display: [%s]", ol.enabled ? "ON " : "OFF"); break;
    case MI_MOD_SSD_CTRL: {
        static const char *on[] = { "SSD1306", "SH1106", "SSD1309" };
        int c = (ol.controller >= 0 && ol.controller < 3) ? ol.controller : 0;
        snprintf(buf, cap, "  Controller: < %s >", on[c]);
        break;
    }
    case MI_MOD_SSD_BUS: {
        const char *bn = ol.bus_mode == SSD_BUS_I2C ? "I2C" : ol.bus_mode == SSD_BUS_HSPI ? "Hardware HSPI" : "Bit-bang SPI";
        snprintf(buf, cap, "  Bus:        < %s >", bn);
        break;
    }
    case MI_MOD_SSD_RES:      snprintf(buf, cap, "  Resolution: < %dx%d >", ol.w, ol.h); break;
    case MI_MOD_SSD_ROT:      snprintf(buf, cap, "  Rotation:   < %d deg >", (ol.rotation & 3) * 90); break;
    case MI_MOD_SSD_COLOR: {
        const char *cn = ol.color_mode == SSD_COLOR_YELLOW_BLUE ? "Yellow+Blue" :
                         ol.color_mode == SSD_COLOR_WHITE ? "White" :
                         ol.color_mode == SSD_COLOR_BLUE ? "Blue" : "Yellow";
        snprintf(buf, cap, "  Color:      < %s >", cn);
        break;
    }
    case MI_MOD_SSD_PRESET:   snprintf(buf, cap, "  I2C Preset: < Cycle (4,5 / 2,12 / 13,12) >"); break;
    case MI_MOD_SSD_PIN1:
        if (ol.bus_mode == SSD_BUS_I2C) snprintf(buf, cap, "  SDA Pin:    < %s >", gpio_pin_label(ol.sda_pin));
        else                             snprintf(buf, cap, "  MOSI Pin:   < %s >", gpio_pin_label(ol.mosi_pin));
        break;
    case MI_MOD_SSD_PIN2:
        if (ol.bus_mode == SSD_BUS_I2C) snprintf(buf, cap, "  SCL Pin:    < %s >", gpio_pin_label(ol.scl_pin));
        else                             snprintf(buf, cap, "  SCK Pin:    < %s >", gpio_pin_label(ol.sck_pin));
        break;
    case MI_MOD_SSD_PIN3:
        if (ol.bus_mode == SSD_BUS_I2C) snprintf(buf, cap, "  I2C Addr:   < 0x%02X >", (unsigned)ol.addr);
        else                             snprintf(buf, cap, "  DC Pin:     < %s >", gpio_pin_label(ol.dc_pin));
        break;
    case MI_MOD_SSD_PIN4:
        if (ol.bus_mode == SSD_BUS_I2C) snprintf(buf, cap, "  (SPI CS unused in I2C)");
        else if (ol.cs_pin < 0)          snprintf(buf, cap, "  CS Pin:     < Always Active >");
        else                             snprintf(buf, cap, "  CS Pin:     < %s >", gpio_pin_label(ol.cs_pin));
        break;
    case MI_MOD_HC595_EN: {
        hc595_cfg_t hc; soc_hc595_get_config(&hc);
        snprintf(buf, cap, "74HC595 Exp:  [%s]", hc.enabled ? "ON " : "OFF");
        break;
    }
    case MI_MOD_HC595_BUS: {
        hc595_cfg_t hc; soc_hc595_get_config(&hc);
        snprintf(buf, cap, "  595 Bus:    < %s >", hc.bus_mode == HC595_BUS_HSPI ? "Hardware HSPI" : "Bit-bang SPI");
        break;
    }
    case MI_MOD_HC595_CNT: {
        hc595_cfg_t hc; soc_hc595_get_config(&hc);
        snprintf(buf, cap, "  595 Chips:  < %dx (%d bits) >", hc.count, hc.count * 8);
        break;
    }
    case MI_MOD_PCF_EN: {
        pcf8574_cfg_t pcf; soc_pcf8574_get_config(&pcf);
        snprintf(buf, cap, "PCF8574 I2C:  [%s]", pcf.enabled ? "ON " : "OFF");
        break;
    }
    case MI_MOD_PCF_ADDR: {
        pcf8574_cfg_t pcf; soc_pcf8574_get_config(&pcf);
        snprintf(buf, cap, "  PCF Addr:   < 0x%02X >", pcf.addr);
        break;
    }
    case MI_MOD_LA:
        snprintf(buf, cap, "Logic Analyzer (8-Ch)...   [%s] F3", soc_la_is_enabled() ? "RUN" : "OFF");
        break;
    case MI_IO_BZ_SLOT: {
        buzzer_cfg_t bz; soc_buzzer_get_config(g_buzz_slot, &bz);
        snprintf(buf, cap, "Buzzer Slot:  < #%d / %d > [%s]", g_buzz_slot + 1, MAX_BUZZERS, bz.enabled ? "ON " : "OFF");
        break;
    }
    case MI_IO_BZ_EN: {
        buzzer_cfg_t bz; soc_buzzer_get_config(g_buzz_slot, &bz);
        snprintf(buf, cap, "  Enabled:    [%s]", bz.enabled ? "ON " : "OFF");
        break;
    }
    case MI_IO_BZ_TYPE: {
        buzzer_cfg_t bz; soc_buzzer_get_config(g_buzz_slot, &bz);
        snprintf(buf, cap, "  Type:       < %s >", bz.type == BUZZ_ACTIVE ? "Active Buzzer" : "Passive Buzzer");
        break;
    }
    case MI_IO_BZ_PIN: {
        buzzer_cfg_t bz; soc_buzzer_get_config(g_buzz_slot, &bz);
        snprintf(buf, cap, "  Pin:        < %s >", gpio_pin_label(bz.pin));
        break;
    }
    case MI_IO_BZ_FREQ: {
        buzzer_cfg_t bz; soc_buzzer_get_config(g_buzz_slot, &bz);
        if (bz.type == BUZZ_ACTIVE) snprintf(buf, cap, "  Freq (Act): < %d Hz >", bz.active_freq);
        else                        snprintf(buf, cap, "  Freq:       (Passive = GPIO freq)");
        break;
    }
    case MI_IO_BZ_POL: {
        buzzer_cfg_t bz; soc_buzzer_get_config(g_buzz_slot, &bz);
        if (bz.type == BUZZ_ACTIVE) snprintf(buf, cap, "  Polarity:   < %s >", bz.active_high ? "Active HIGH" : "Active LOW");
        else                        snprintf(buf, cap, "  Polarity:   (N/A for Passive)");
        break;
    }
    case MI_IO_BTN_SLOT:
        btns_ensure_init();
        snprintf(buf, cap, "Button Slot:  < #%d / %d > [%s]", g_btn_slot + 1, MAX_BUTTONS, g_btns[g_btn_slot].enabled ? "ON " : "OFF");
        break;
    case MI_IO_BTN_EN:
        btns_ensure_init();
        snprintf(buf, cap, "  Enabled:    [%s]", g_btns[g_btn_slot].enabled ? "ON " : "OFF");
        break;
    case MI_IO_BTN_PIN:
        btns_ensure_init();
        snprintf(buf, cap, "  Pin:        < %s >", gpio_pin_label(g_btns[g_btn_slot].pin));
        break;
    case MI_IO_BTN_LVL:
        btns_ensure_init();
        snprintf(buf, cap, "  On Press:   < %s >", g_btns[g_btn_slot].press_level ? "Force HIGH (1)" : "Force LOW (0)");
        break;
    case MI_IO_BTN_KEY:
        btns_ensure_init();
        snprintf(buf, cap, "  Keybind:    < %s > (Bind...)", SDL_GetKeyName(g_btns[g_btn_slot].key));
        break;
    case MI_IO_SER_MODE: {
        const char *ms = (g_ser_kb_mode == SER_KB_OFF) ? "Off" :
                         (g_ser_kb_mode == SER_KB_ASCII) ? "Plain ASCII" : "Minespclone ($K/$A)";
        snprintf(buf, cap, "Serial KB:    < %s >", ms);
        break;
    }
    case MI_IO_SER_SLOT:
        snprintf(buf, cap, "  Action:     < %s >", g_ser_binds[g_ser_slot].name);
        break;
    case MI_IO_SER_KEY:
        snprintf(buf, cap, "  Keybind:    < %s > (Bind...)", SDL_GetKeyName(g_ser_binds[g_ser_slot].key));
        break;
    case MI_IO_MOUSE_CAP:
        snprintf(buf, cap, "Mouse Serial: [%s] ($L/$A)   F4", g_mouse_capture ? "ON " : "OFF");
        break;
    case MI_IO_MOUSE_SENS:
        snprintf(buf, cap, "  Mouse Sens: < %d mrad/px >", g_mouse_sens);
        break;
    case MI_IO_MOUSE_INVY:
        snprintf(buf, cap, "  Invert Y:   [%s]", g_mouse_invert_y ? "ON " : "OFF");
        break;
    case MI_DBG_PANEL:        snprintf(buf, cap, "Debugger Panel: [%s]             F9", g_dbg_panel ? "ON " : "OFF"); break;
    case MI_DBG_MEMMAP:       snprintf(buf, cap, "Memory Pixel Canvas...            F8"); break;
    case MI_DBG_PROF:         snprintf(buf, cap, "CPU Hotspot Profiler...           F7"); break;
    case MI_DBG_LOAD_MAP:     snprintf(buf, cap, "Import .map Symbols... (%d)", emu_sym_count()); break;
    case MI_DBG_STEP1:        snprintf(buf, cap, "Step 1 Instruction               F10"); break;
    case MI_DBG_STEP10:       snprintf(buf, cap, "Step 10 Instructions       Shift+F10"); break;
    case MI_DBG_PAUSE:        snprintf(buf, cap, "%s Execution                     F6", emu_is_paused() ? "Continue" : "Pause   "); break;
    case MI_DBG_SPEED:        snprintf(buf, cap, "Run Speed: < %s >  [/]", DBG_SPEED_LADDER[dbg_speed_idx()].label); break;
    case MI_DBG_BP_PC:        snprintf(buf, cap, "Toggle Breakpoint @ PC            F2"); break;
    case MI_DBG_BP_HEX:       snprintf(buf, cap, "Add Breakpoint (Hex)..."); break;
    case MI_DBG_BP_CLR:       snprintf(buf, cap, "Clear All Breakpoints"); break;
    case MI_DBG_DUMP:         snprintf(buf, cap, "Dump Registers to Console"); break;
    case MI_HELP_CONTROLS:    snprintf(buf, cap, "Controls & Shortcuts...           F1"); break;
    case MI_HELP_WIRING:      snprintf(buf, cap, "Firmware & Wiring Guide..."); break;
    case MI_HELP_ABOUT:       snprintf(buf, cap, "About esp8266emu..."); break;
    default: buf[0] = 0; break;
    }
}

static int wrap_pin(int cur, int delta, bool allow_neg1)
{
    int lo = allow_neg1 ? -1 : 0;
    int hi = 16;
    int span = hi - lo + 1;
    int v = ((cur - lo + delta) % span + span) % span + lo;
    return v;
}

static int handle_menu_click(MenuItemId id, int dir, uint64_t now_ns)
{
    char path[512], err[256];
    st7735_cfg_t st;  soc_st7735_get_config(&st);
    ssd1306_cfg_t ol; soc_ssd1306_get_config(&ol);

    switch (id) {
    case MI_FILE_OPEN:
        if (gui_pick_file(false, "Open Firmware (.bin / .elf)", "Firmware (*.bin;*.elf)", "*.bin;*.elf", path, sizeof path)) {
            if (emu_load_firmware(path, 0, false, err, sizeof err)) {
                gui_toast("Loaded firmware", now_ns);
                return GUI_ACT_REBOOT_FIRMWARE;
            }
            gui_toast(err, now_ns);
        } else {
            gui_toast("Tip: drag & drop .bin or .elf onto window", now_ns);
        }
        return GUI_ACT_NONE;

    case MI_FILE_BOOTLOADER:
        if (gui_pick_file(false, "Load Bootloader (.bin @ 0x00000)", "Binary (*.bin)", "*.bin", path, sizeof path)) {
            if (emu_load_firmware(path, 0x00000u, true, err, sizeof err)) {
                gui_toast("Bootloader flashed @ 0x00000", now_ns);
                return GUI_ACT_REBOOT_FIRMWARE;
            }
            gui_toast(err, now_ns);
        }
        return GUI_ACT_NONE;

    case MI_FILE_PART_1000:
        if (gui_pick_file(false, "Load Partial .bin @ 0x01000", "Binary (*.bin)", "*.bin", path, sizeof path)) {
            if (emu_load_firmware(path, 0x01000u, true, err, sizeof err)) {
                gui_toast("Partial .bin flashed @ 0x01000", now_ns);
                return GUI_ACT_REBOOT_FIRMWARE;
            }
            gui_toast(err, now_ns);
        }
        return GUI_ACT_NONE;

    case MI_FILE_PART_10000:
        if (gui_pick_file(false, "Load Partial .bin @ 0x10000", "Binary (*.bin)", "*.bin", path, sizeof path)) {
            if (emu_load_firmware(path, 0x10000u, true, err, sizeof err)) {
                gui_toast("Partial .bin flashed @ 0x10000", now_ns);
                return GUI_ACT_REBOOT_FIRMWARE;
            }
            gui_toast(err, now_ns);
        }
        return GUI_ACT_NONE;

    case MI_FILE_CLOSE:
        gui_toast("Firmware closed", now_ns);
        return GUI_ACT_CLOSE_FIRMWARE;

    case MI_FILE_SHOT_PNG:
        gui_toast("PNG screenshot saved", now_ns);
        return GUI_ACT_SNAPSHOT_PNG;

    case MI_FILE_SHOT_PNG_AS:
        if (gui_pick_file(true, "Save PNG Screenshot", "PNG Image (*.png)", "*.png", path, sizeof path)) {
            bool ok = (g_active_layout == GUI_MODE_OLED) ? soc_ssd1306_save_png(path) : soc_st7735_save_png(path);
            gui_toast(ok ? "PNG saved" : "Failed to save PNG", now_ns);
        }
        return GUI_ACT_NONE;

    case MI_FILE_SHOT:
        gui_toast("PPM snapshot saved", now_ns);
        return GUI_ACT_SNAPSHOT;

    case MI_FILE_SAVE_FLASH:
        if (gui_pick_file(true, "Save Flash Image (.bin)", "Binary (*.bin)", "*.bin", path, sizeof path)) {
            if (emu_save_flash_to(path, err, sizeof err)) gui_toast("Flash image saved", now_ns);
            else gui_toast(err, now_ns);
        }
        return GUI_ACT_NONE;

    case MI_FILE_EXIT:
        return GUI_ACT_QUIT;

    case MI_EMU_PAUSE:
        emu_set_paused(!emu_is_paused());
        gui_toast(emu_is_paused() ? "Emulation paused" : "Emulation resumed", now_ns);
        return GUI_ACT_NONE;

    case MI_EMU_HARD_RESET:
        gui_toast("Hard reset", now_ns);
        return GUI_ACT_HARD_RESET;

    case MI_EMU_SOFT_RESET:
        gui_toast("Soft reset", now_ns);
        return GUI_ACT_RESET;

    case MI_EMU_SPEED: {
        static const double speeds[] = { 0.25, 0.5, 1.0, 2.0, 4.0, 0.0 };
        int n = (int)(sizeof(speeds) / sizeof(speeds[0]));
        double cur = emu_get_speed();
        int idx = 2;
        for (int i = 0; i < n; i++) if (cur == speeds[i]) { idx = i; break; }
        idx = (idx + dir + n) % n;
        emu_set_insns_per_frame(0);
        emu_set_speed(speeds[idx]);
        return GUI_ACT_NONE;
    }
    case MI_EMU_HALF: {
        uint32_t ipf = emu_get_insns_per_frame();
        if (ipf > 0) {
            uint32_t nipf = (ipf > 1u) ? (ipf >> 1) : 1u;
            emu_set_insns_per_frame(nipf);
            char m[64]; snprintf(m, sizeof m, "Speed: %u insn/f", (unsigned)nipf);
            gui_toast(m, now_ns);
        } else {
            double s = emu_get_speed();
            double ns = (s <= 0.0) ? 1.0 : (s * 0.5);
            if (ns < 0.0001) ns = 0.0001;
            emu_set_speed(ns);
            char m[64]; snprintf(m, sizeof m, "Speed: %.4gx (%.3f MIPS)", ns, ns * (double)emu_get_cpu_mhz());
            gui_toast(m, now_ns);
        }
        return GUI_ACT_NONE;
    }
    case MI_EMU_DOUBLE: {
        uint32_t ipf = emu_get_insns_per_frame();
        if (ipf > 0) {
            if (ipf >= 1048576u) {
                emu_set_insns_per_frame(0);
                emu_set_speed(0.5);
                gui_toast("Speed: 0.5x", now_ns);
            } else {
                uint32_t nipf = ipf << 1;
                emu_set_insns_per_frame(nipf);
                char m[64]; snprintf(m, sizeof m, "Speed: %u insn/f", (unsigned)nipf);
                gui_toast(m, now_ns);
            }
        } else {
            double s = emu_get_speed();
            double ns = (s <= 0.0) ? 0.0 : (s * 2.0);
            if (ns > 32.0) ns = 0.0; // cap -> Unlimited
            emu_set_speed(ns);
            char m[64];
            if (ns <= 0.0) snprintf(m, sizeof m, "Speed: Unlimited (Max)");
            else           snprintf(m, sizeof m, "Speed: %.4gx (%.2f MIPS)", ns, ns * (double)emu_get_cpu_mhz());
            gui_toast(m, now_ns);
        }
        return GUI_ACT_NONE;
    }
    case MI_EMU_SET_MIPS:
        g_hex_mode = 6;
        g_bp_hex[0] = 0;
        return GUI_ACT_NONE;
    case MI_EMU_CPU:
        emu_set_cpu_mhz(emu_get_cpu_mhz() == 160u ? 80u : 160u);
        return GUI_ACT_NONE;

    case MI_EMU_LAYOUT:
        g_mode = (g_mode + dir + 4) % 4;
        gui_rebuild_surface(resolve_layout(g_mode), true);
        return GUI_ACT_NONE;

    case MI_EMU_SCALE:
        g_scale = ((g_scale - 2 + dir + 5) % 5) + 2; // 2..6
        gui_rebuild_surface(g_active_layout, true);
        return GUI_ACT_NONE;

    case MI_EMU_FPS:
        g_fps_target = (g_fps_target == 30) ? 60 : 30;
        g_frame_ns = 1000000000ull / (uint64_t)g_fps_target;
        return GUI_ACT_NONE;

    case MI_MOD_ST_EN:
        st.enabled = !st.enabled;
        soc_st7735_config_ex(&st);
        gui_rebuild_surface(resolve_layout(g_mode), true);
        return GUI_ACT_NONE;

    case MI_MOD_ST_CTRL: {
        st.controller = (st.controller + dir + 6) % 6;
        st.panel_bgr = (st.controller != TFT_CTRL_ST7789);
        st.panel_inv = (st.controller == TFT_CTRL_ST7789 || st.controller == TFT_CTRL_GC9A01);
        if (st.controller == TFT_CTRL_GC9A01) { st.w = 240; st.h = 240; }
        else if (st.controller == TFT_CTRL_ILI9488 || st.controller == TFT_CTRL_ST7796) { st.w = 320; st.h = 480; }
        else if (st.controller == TFT_CTRL_ILI9341 || st.controller == TFT_CTRL_ST7789) { st.w = 240; st.h = 320; }
        else { st.w = 128; st.h = 160; }
        soc_st7735_config_ex(&st);
        gui_rebuild_surface(resolve_layout(g_mode), true);
        return GUI_ACT_NONE;
    }
    case MI_MOD_ST_RES: {
        static const int res[][2] = {
            {128,128}, {128,160}, {160,128}, {80,160}, {160,80},
            {240,240}, {240,280}, {280,240}, {240,320}, {320,240},
            {135,240}, {240,135}, {170,320}, {320,170}, {172,320}, {320,172},
            {320,480}, {480,320}, {480,480}
        };
        const int n = (int)(sizeof(res) / sizeof(res[0]));
        int idx = 0;
        for (int i = 0; i < n; i++) if (st.w == res[i][0] && st.h == res[i][1]) { idx = i; break; }
        idx = (idx + dir + n) % n;
        st.w = res[idx][0]; st.h = res[idx][1];
        soc_st7735_config_ex(&st);
        gui_rebuild_surface(resolve_layout(g_mode), true);
        return GUI_ACT_NONE;
    }
    case MI_MOD_ST_ROT:
        st.rotation = (st.rotation + dir + 4) % 4;
        soc_st7735_config_ex(&st);
        gui_rebuild_surface(resolve_layout(g_mode), true);
        return GUI_ACT_NONE;

    case MI_MOD_ST_BUS:
        st.bus_mode = (st.bus_mode == ST_BUS_HSPI) ? ST_BUS_BITBANG : ST_BUS_HSPI;
        soc_st7735_config_ex(&st);
        return GUI_ACT_NONE;

    case MI_MOD_ST_DC:   st.dc_pin = wrap_pin(st.dc_pin, dir, false); soc_st7735_config_ex(&st); return GUI_ACT_NONE;
    case MI_MOD_ST_CS:   st.cs_pin = wrap_pin(st.cs_pin, dir, true);  soc_st7735_config_ex(&st); return GUI_ACT_NONE;
    case MI_MOD_ST_MOSI: st.mosi_pin = wrap_pin(st.mosi_pin, dir, false); soc_st7735_config_ex(&st); return GUI_ACT_NONE;
    case MI_MOD_ST_SCK:  st.sck_pin = wrap_pin(st.sck_pin, dir, false); soc_st7735_config_ex(&st); return GUI_ACT_NONE;
    case MI_MOD_ST_WIN:
        st.window_fixed = !st.window_fixed;
        soc_st7735_config_ex(&st);
        gui_rebuild_surface(resolve_layout(g_mode), true);
        return GUI_ACT_NONE;
    case MI_MOD_ST_OFFX: st.x_off = (st.x_off + dir + 241) % 241; soc_st7735_config_ex(&st); return GUI_ACT_NONE;
    case MI_MOD_ST_OFFY: st.y_off = (st.y_off + dir + 241) % 241; soc_st7735_config_ex(&st); return GUI_ACT_NONE;
    case MI_MOD_ST_FLIP: st.flip = (st.flip + dir + 4) & 3; soc_st7735_config_ex(&st); return GUI_ACT_NONE;
    case MI_MOD_ST_BL:   st.bl_pin = wrap_pin(st.bl_pin, dir, true); soc_st7735_config_ex(&st); return GUI_ACT_NONE;
    case MI_MOD_ST_BL_LVL: st.bl_active_low = !st.bl_active_low; soc_st7735_config_ex(&st); return GUI_ACT_NONE;
    case MI_MOD_ST_GRAM:   st.gram_random = !st.gram_random; soc_st7735_config_ex(&st); return GUI_ACT_NONE;

    case MI_MOD_SSD_EN:
        ol.enabled = !ol.enabled;
        soc_ssd1306_config_ex(&ol);
        gui_rebuild_surface(resolve_layout(g_mode), true);
        return GUI_ACT_NONE;

    case MI_MOD_SSD_CTRL:
        ol.controller = (ol.controller + dir + 3) % 3;
        soc_ssd1306_config_ex(&ol);
        return GUI_ACT_NONE;

    case MI_MOD_SSD_BUS:
        ol.bus_mode = (ol.bus_mode + dir + 3) % 3;
        soc_ssd1306_config_ex(&ol);
        return GUI_ACT_NONE;

    case MI_MOD_SSD_RES: {
        static const int res[][2] = { {128,64}, {128,32}, {64,48}, {64,32}, {72,40} };
        const int n = (int)(sizeof(res) / sizeof(res[0]));
        int idx = 0;
        for (int i = 0; i < n; i++) if (ol.w == res[i][0] && ol.h == res[i][1]) { idx = i; break; }
        idx = (idx + dir + n) % n;
        ol.w = res[idx][0]; ol.h = res[idx][1];
        soc_ssd1306_config_ex(&ol);
        gui_rebuild_surface(resolve_layout(g_mode), true);
        return GUI_ACT_NONE;
    }
    case MI_MOD_SSD_ROT:
        ol.rotation = (ol.rotation + dir + 4) % 4;
        soc_ssd1306_config_ex(&ol);
        gui_rebuild_surface(resolve_layout(g_mode), true);
        return GUI_ACT_NONE;

    case MI_MOD_SSD_COLOR:
        ol.color_mode = (ol.color_mode + dir + 4) % 4;
        soc_ssd1306_config_ex(&ol);
        return GUI_ACT_NONE;

    case MI_MOD_SSD_PRESET: {
        static const int pre[3][2] = { {4,5}, {2,12}, {13,12} };
        int idx = 0;
        for (int i = 0; i < 3; i++) if (ol.sda_pin == pre[i][0] && ol.scl_pin == pre[i][1]) { idx = i; break; }
        idx = (idx + dir + 3) % 3;
        ol.enabled = true; ol.bus_mode = SSD_BUS_I2C;
        ol.sda_pin = pre[idx][0]; ol.scl_pin = pre[idx][1]; ol.addr = 0x3C;
        soc_ssd1306_config_ex(&ol);
        gui_rebuild_surface(resolve_layout(g_mode), true);
        return GUI_ACT_NONE;
    }
    case MI_MOD_SSD_PIN1:
        if (ol.bus_mode == SSD_BUS_I2C) ol.sda_pin = wrap_pin(ol.sda_pin, dir, false);
        else ol.mosi_pin = wrap_pin(ol.mosi_pin, dir, false);
        soc_ssd1306_config_ex(&ol);
        return GUI_ACT_NONE;

    case MI_MOD_SSD_PIN2:
        if (ol.bus_mode == SSD_BUS_I2C) ol.scl_pin = wrap_pin(ol.scl_pin, dir, false);
        else ol.sck_pin = wrap_pin(ol.sck_pin, dir, false);
        soc_ssd1306_config_ex(&ol);
        return GUI_ACT_NONE;

    case MI_MOD_SSD_PIN3:
        if (ol.bus_mode == SSD_BUS_I2C) ol.addr = (ol.addr == 0x3C) ? 0x3D : 0x3C;
        else ol.dc_pin = wrap_pin(ol.dc_pin, dir, false);
        soc_ssd1306_config_ex(&ol);
        return GUI_ACT_NONE;

    case MI_MOD_SSD_PIN4:
        if (ol.bus_mode != SSD_BUS_I2C) {
            ol.cs_pin = wrap_pin(ol.cs_pin, dir, true);
            soc_ssd1306_config_ex(&ol);
        }
        return GUI_ACT_NONE;

    case MI_IO_BZ_SLOT:
        g_buzz_slot = (g_buzz_slot + dir + MAX_BUZZERS) % MAX_BUZZERS;
        return GUI_ACT_NONE;
    case MI_IO_BZ_EN: {
        buzzer_cfg_t bz; soc_buzzer_get_config(g_buzz_slot, &bz);
        bz.enabled = !bz.enabled;
        soc_buzzer_set_config(g_buzz_slot, &bz);
        return GUI_ACT_NONE;
    }
    case MI_IO_BZ_TYPE: {
        buzzer_cfg_t bz; soc_buzzer_get_config(g_buzz_slot, &bz);
        bz.type = (bz.type == BUZZ_ACTIVE) ? BUZZ_PASSIVE : BUZZ_ACTIVE;
        soc_buzzer_set_config(g_buzz_slot, &bz);
        return GUI_ACT_NONE;
    }
    case MI_IO_BZ_PIN: {
        buzzer_cfg_t bz; soc_buzzer_get_config(g_buzz_slot, &bz);
        bz.pin = wrap_pin(bz.pin, dir, false);
        soc_buzzer_set_config(g_buzz_slot, &bz);
        return GUI_ACT_NONE;
    }
    case MI_IO_BZ_FREQ: {
        buzzer_cfg_t bz; soc_buzzer_get_config(g_buzz_slot, &bz);
        if (bz.type == BUZZ_ACTIVE) {
            static const int FREQS[] = { 1000, 1500, 2000, 2300, 2700, 3000, 3500, 4000 };
            int n = (int)(sizeof(FREQS) / sizeof(FREQS[0]));
            int idx = 3;
            for (int i = 0; i < n; i++) if (bz.active_freq == FREQS[i]) { idx = i; break; }
            idx = (idx + dir + n) % n;
            bz.active_freq = FREQS[idx];
            soc_buzzer_set_config(g_buzz_slot, &bz);
        }
        return GUI_ACT_NONE;
    }
    case MI_IO_BZ_POL: {
        buzzer_cfg_t bz; soc_buzzer_get_config(g_buzz_slot, &bz);
        if (bz.type == BUZZ_ACTIVE) {
            bz.active_high = !bz.active_high;
            soc_buzzer_set_config(g_buzz_slot, &bz);
        }
        return GUI_ACT_NONE;
    }
    case MI_IO_BTN_SLOT:
        btns_ensure_init();
        g_btn_slot = (g_btn_slot + dir + MAX_BUTTONS) % MAX_BUTTONS;
        return GUI_ACT_NONE;
    case MI_IO_BTN_EN:
        btns_ensure_init();
        g_btns[g_btn_slot].enabled = !g_btns[g_btn_slot].enabled;
        g_btns[g_btn_slot].pressed = false;
        btn_sync_gpio(g_btn_slot);
        return GUI_ACT_NONE;
    case MI_IO_BTN_PIN:
        btns_ensure_init();
        g_btns[g_btn_slot].pin = wrap_pin(g_btns[g_btn_slot].pin, dir, false);
        btn_sync_gpio(g_btn_slot);
        return GUI_ACT_NONE;
    case MI_IO_BTN_LVL:
        btns_ensure_init();
        g_btns[g_btn_slot].press_level = g_btns[g_btn_slot].press_level ? 0 : 1;
        btn_sync_gpio(g_btn_slot);
        return GUI_ACT_NONE;
    case MI_IO_BTN_KEY:
        btns_ensure_init();
        g_btn_bind_slot = g_btn_slot;
        return GUI_ACT_NONE;
    case MI_IO_SER_MODE:
        ser_release_all(now_ns);
        g_ser_kb_mode = (g_ser_kb_mode + dir + 3) % 3;
        return GUI_ACT_NONE;
    case MI_IO_SER_SLOT:
        g_ser_slot = (g_ser_slot + dir + SER_ACTION_COUNT) % SER_ACTION_COUNT;
        return GUI_ACT_NONE;
    case MI_IO_SER_KEY:
        g_ser_bind_slot = g_ser_slot;
        return GUI_ACT_NONE;
    case MI_IO_MOUSE_CAP:
        gui_set_mouse_capture(!g_mouse_capture, now_ns);
        return GUI_ACT_NONE;
    case MI_IO_MOUSE_SENS: {
        static const int SENS[] = { 1, 2, 3, 4, 6, 8, 12 };
        int n = (int)(sizeof(SENS) / sizeof(SENS[0]));
        int idx = 2;
        for (int i = 0; i < n; i++) if (g_mouse_sens == SENS[i]) { idx = i; break; }
        idx = (idx + dir + n) % n;
        g_mouse_sens = SENS[idx];
        return GUI_ACT_NONE;
    }
    case MI_IO_MOUSE_INVY:
        g_mouse_invert_y = !g_mouse_invert_y;
        return GUI_ACT_NONE;
    case MI_DBG_PANEL:
        g_dbg_panel = !g_dbg_panel;
        map_sync_watcher();
        return GUI_ACT_NONE;

    case MI_DBG_MEMMAP:
        g_dbg_panel = true;
        g_dbg_tab = 4;
        map_sync_watcher();
        return GUI_ACT_NONE;

    case MI_MOD_HC595_EN: {
        hc595_cfg_t hc; soc_hc595_get_config(&hc);
        hc.enabled = !hc.enabled;
        soc_hc595_config(&hc);
        gui_toast(hc.enabled ? "74HC595 enabled (see Board tab)" : "74HC595 disabled", now_ns);
        return GUI_ACT_NONE;
    }
    case MI_MOD_HC595_BUS: {
        hc595_cfg_t hc; soc_hc595_get_config(&hc);
        hc.bus_mode = (hc.bus_mode == HC595_BUS_HSPI) ? HC595_BUS_SPI : HC595_BUS_HSPI;
        hc.enabled = true;
        soc_hc595_config(&hc);
        return GUI_ACT_NONE;
    }
    case MI_MOD_HC595_CNT: {
        hc595_cfg_t hc; soc_hc595_get_config(&hc);
        hc.count = (hc.count % 4) + 1;
        hc.enabled = true;
        soc_hc595_config(&hc);
        return GUI_ACT_NONE;
    }
    case MI_MOD_PCF_EN: {
        pcf8574_cfg_t pcf; soc_pcf8574_get_config(&pcf);
        pcf.enabled = !pcf.enabled;
        soc_pcf8574_config(&pcf);
        gui_toast(pcf.enabled ? "PCF8574 enabled (see Board tab)" : "PCF8574 disabled", now_ns);
        return GUI_ACT_NONE;
    }
    case MI_MOD_PCF_ADDR: {
        static const uint8_t addrs[16] = {
            0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,
            0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F
        };
        pcf8574_cfg_t pcf; soc_pcf8574_get_config(&pcf);
        int idx = 0;
        for (int k = 0; k < 16; k++) if (addrs[k] == pcf.addr) { idx = (k + 1) & 15; break; }
        pcf.addr = addrs[idx];
        pcf.enabled = true;
        soc_pcf8574_config(&pcf);
        return GUI_ACT_NONE;
    }
    case MI_MOD_LA:
        g_dbg_panel = true;
        g_dbg_tab = 6;
        if (!soc_la_is_enabled()) soc_la_set_enabled(true);
        map_sync_watcher();
        return GUI_ACT_NONE;

    case MI_DBG_PROF:
        g_dbg_panel = true;
        g_dbg_tab = 5;
        map_sync_watcher();
        return GUI_ACT_NONE;

    case MI_DBG_LOAD_MAP:
        if (gui_pick_file(false, "Import Linker Map (.map)", "Map Files (*.map)", "*.map", path, sizeof path)) {
            int n = emu_sym_load_map(path, err, sizeof err);
            if (n > 0) {
                char m[80];
                snprintf(m, sizeof m, "Loaded %d symbols from .map", n);
                gui_toast(m, now_ns);
            } else {
                gui_toast(err[0] ? err : "Failed to load .map", now_ns);
            }
        }
        return GUI_ACT_NONE;

    case MI_DBG_STEP1:
        emu_dbg_step(1);
        return GUI_ACT_NONE;

    case MI_DBG_STEP10:
        emu_dbg_step(10);
        return GUI_ACT_NONE;

    case MI_DBG_PAUSE:
        emu_set_paused(!emu_is_paused());
        return GUI_ACT_NONE;

    case MI_DBG_SPEED:
        dbg_speed_step(dir, now_ns);
        return GUI_ACT_NONE;

    case MI_DBG_BP_PC: {
        bool added = emu_dbg_bp_toggle(C.pc);
        char m[64];
        snprintf(m, sizeof m, "%s BP @ 0x%08X", added ? "Added" : "Removed", C.pc);
        gui_toast(m, now_ns);
        return GUI_ACT_NONE;
    }
    case MI_DBG_BP_HEX:
        g_hex_mode = 1;
        g_bp_hex[0] = 0;
        g_dbg_panel = true;
        return GUI_ACT_NONE;

    case MI_DBG_BP_CLR:
        emu_dbg_bp_clear();
        gui_toast("Breakpoints cleared", now_ns);
        return GUI_ACT_NONE;

    case MI_DBG_DUMP:
        emu_dbg_dump_regs();
        gui_toast("Registers dumped to console", now_ns);
        return GUI_ACT_NONE;

    case MI_HELP_CONTROLS: g_modal = 1; return GUI_ACT_NONE;
    case MI_HELP_WIRING:   g_modal = 2; return GUI_ACT_NONE;
    case MI_HELP_ABOUT:    g_modal = 3; return GUI_ACT_NONE;
    default: return GUI_ACT_NONE;
    }
}

static void dropdown_rect(int m, SDL_Rect *out)
{
    int cnt = 0;
    const MenuEntry *e = get_menu_entries(m, &cnt);
    int h = GUI_DROP_PAD * 2;
    for (int i = 0; i < cnt; i++) h += (e[i].id == MI_SEP) ? GUI_SEP_H : GUI_ITEM_H;
    int w = (m == 2) ? 280 : 254;
    out->x = TOP_X[m];
    out->y = GUI_MENUBAR_H;
    out->w = w;
    out->h = h;
}

static void gui_update_title(uint64_t wall_now_ns)
{
    if (g_tel_last_ns == 0) {
        g_tel_last_ns = wall_now_ns;
        emu_get_stats(&g_tel_last_cycles, &g_tel_last_virt_us, NULL);
        g_tel_frames = 0;
        return;
    }
    uint64_t dt_ns = wall_now_ns - g_tel_last_ns;
    if (dt_ns < 500000000ull) return;

    uint64_t cur_cyc = 0, cur_vus = 0;
    emu_get_stats(&cur_cyc, &cur_vus, NULL);
    double dt_s = (double)dt_ns * 1e-9;
    g_tel_fps = (double)g_tel_frames / dt_s;
    if (cur_cyc >= g_tel_last_cycles)
        g_tel_mips = (double)(cur_cyc - g_tel_last_cycles) / (dt_s * 1e6);
    else
        g_tel_mips = 0.0;
    if (cur_vus >= g_tel_last_virt_us)
        g_tel_pct = ((double)(cur_vus - g_tel_last_virt_us) / (dt_s * 1e6)) * 100.0;
    else
        g_tel_pct = 0.0;

    g_tel_last_ns = wall_now_ns;
    g_tel_last_cycles = cur_cyc;
    g_tel_last_virt_us = cur_vus;
    g_tel_frames = 0;

    char title[256];
    if (!emu_is_loaded()) {
        snprintf(title, sizeof(title), "esp8266emu - No Firmware (File > Open or drop .bin/.elf)");
    } else if (emu_is_paused()) {
        snprintf(title, sizeof(title), "esp8266emu - %s [PAUSED] | %.1f FPS | %u MHz",
                 emu_get_firmware_name(), g_tel_fps, (unsigned)emu_get_cpu_mhz());
    } else {
        snprintf(title, sizeof(title), "esp8266emu - %s | %.1f FPS | %.2f MIPS | %.0f%% | %u MHz",
                 emu_get_firmware_name(), g_tel_fps, g_tel_mips, g_tel_pct, (unsigned)emu_get_cpu_mhz());
    }
    SDL_SetWindowTitle(g_win, title);
}

bool gui_init(int mode, int scale, int fps, const char *title)
{
    g_mode = mode;
    g_scale = (scale < 1) ? 1 : (scale > 12 ? 12 : scale);
    g_fps_target = (fps < 5) ? 5 : (fps > 120 ? 120 : fps);
    g_frame_ns = 1000000000ull / (uint64_t)g_fps_target;

    SDL_SetMainReady();
    btns_ensure_init();
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "gui: SDL_Init failed: %s\n", SDL_GetError());
        return false;
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");

    int layout = resolve_layout(g_mode);
    int st_w = 128, st_h = 128, ssd_w = 128, ssd_h = 64;
    soc_st7735_render_argb(NULL, &st_w, &st_h);
    soc_ssd1306_render_argb(NULL, &ssd_w, &ssd_h);

    int init_w = (layout == GUI_MODE_OLED) ? ssd_w
               : (layout == GUI_MODE_DUAL) ? (st_w + GUI_GAP_PX + ssd_w)
               : st_w;
    int init_h = (layout == GUI_MODE_OLED) ? ssd_h
               : (layout == GUI_MODE_DUAL) ? ((st_h > ssd_h) ? st_h : ssd_h)
               : st_h;
    int win_w = init_w * g_scale; if (win_w < 460) win_w = 460;
    int win_h = init_h * g_scale + GUI_MENUBAR_H; if (win_h < 320) win_h = 320;

    g_win = SDL_CreateWindow(title ? title : "esp8266emu",
                             SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                             win_w, win_h,
                             SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!g_win) {
        fprintf(stderr, "gui: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return false;
    }
    g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!g_ren) g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_SOFTWARE);
    if (!g_ren) {
        fprintf(stderr, "gui: SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(g_win); g_win = NULL;
        SDL_Quit();
        return false;
    }
    SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_BLEND);
    if (!gui_rebuild_surface(layout, false)) {
        fprintf(stderr, "gui: failed to create display texture: %s\n", SDL_GetError());
        gui_shutdown();
        return false;
    }
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
    SDL_StartTextInput();
    g_last_draw_ns = 0;
    g_last_poll_ns = 0;
    g_tel_last_ns = 0;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) {
        SDL_AudioSpec want, have;
        SDL_zero(want);
        want.freq = 44100;
        want.format = AUDIO_S16SYS;
        want.channels = 1;
        want.samples = 512;
        want.callback = gui_audio_cb;
        g_audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (g_audio_dev != 0) SDL_PauseAudioDevice(g_audio_dev, 0);
    }
    g_ready = true;
    return true;
}

static void gui_send_uart_byte(uint8_t b)
{
    soc_uart_rx(0, &b, 1);
}

static void gui_draw_menubar_and_overlays(int win_w, int win_h, uint64_t wall_now_ns)
{
    // Menu bar background
    SDL_Rect bar = { 0, 0, win_w, GUI_MENUBAR_H };
    SDL_SetRenderDrawColor(g_ren, 24, 29, 38, 255);
    SDL_RenderFillRect(g_ren, &bar);
    SDL_SetRenderDrawColor(g_ren, 48, 58, 74, 255);
    SDL_RenderDrawLine(g_ren, 0, GUI_MENUBAR_H - 1, win_w, GUI_MENUBAR_H - 1);

    SDL_Color fg = { 226, 232, 240, 255 };
    SDL_Color dim = { 148, 163, 184, 255 };

    for (int i = 0; i < 6; i++) {
        bool hover = (g_mouse_y >= 0 && g_mouse_y < GUI_MENUBAR_H &&
                      g_mouse_x >= TOP_X[i] && g_mouse_x < TOP_X[i] + TOP_W[i]);
        if (g_open_menu == i || hover) {
            SDL_Rect hi = { TOP_X[i], 2, TOP_W[i], GUI_MENUBAR_H - 4 };
            SDL_SetRenderDrawColor(g_ren, g_open_menu == i ? 45 : 36, g_open_menu == i ? 90 : 46, g_open_menu == i ? 156 : 62, 255);
            SDL_RenderFillRect(g_ren, &hi);
        }
        draw_text(g_ren, TOP_X[i] + 6, 9, TOP_LABELS[i], 1, fg);
    }

    // Right-aligned live status pill
    const char *st_txt = !emu_is_loaded() ? "IDLE" : emu_is_paused() ? "PAUSED" : "RUNNING";
    SDL_Color st_col = !emu_is_loaded() ? dim : emu_is_paused() ? (SDL_Color){250, 204, 21, 255} : (SDL_Color){74, 222, 128, 255};
    int rx = win_w - 10;
    int sw = text_width(st_txt, 1);
    rx -= sw;
    draw_text(g_ren, rx, 9, st_txt, 1, st_col);
    if (soc_buzzer_any_sounding()) {
        rx -= text_width("BZ ", 1) + 4;
        draw_text(g_ren, rx, 9, "BZ", 1, (SDL_Color){250, 204, 21, 255});
    }
    if (btn_any_pressed()) {
        rx -= text_width("BTN ", 1) + 4;
        draw_text(g_ren, rx, 9, "BTN", 1, (SDL_Color){56, 189, 248, 255});
    }
    if (g_mouse_capture) {
        rx -= text_width("MOUSE[F4/ESC] ", 1) + 4;
        draw_text(g_ren, rx, 9, "MOUSE[F4/ESC]", 1, (SDL_Color){250, 204, 21, 255});
    }

    // Idle splash when no firmware is loaded
    g_idle_btn_open = (SDL_Rect){0, 0, 0, 0};
    g_idle_btn_path = (SDL_Rect){0, 0, 0, 0};
    if (!emu_is_loaded()) {
        const char *l1 = "esp8266emu";
        const char *l2 = "Open a firmware (.bin / .elf) or drag-and-drop it here";
        int cy = GUI_MENUBAR_H + (win_h - GUI_MENUBAR_H) / 2;
        draw_text(g_ren, (win_w - text_width(l1, 2)) / 2, cy - 42, l1, 2, (SDL_Color){147, 197, 253, 255});
        draw_text(g_ren, (win_w - text_width(l2, 1)) / 2, cy - 14, l2, 1, dim);

        const char *b1 = "Browse Firmware...";
        const char *b2 = "Enter Flash Path...";
        int b1w = text_width(b1, 1) + 20;
        int b2w = text_width(b2, 1) + 20;
        int bh = 24, gap = 10;
        int totw = b1w + gap + b2w;
        int bx = (win_w - totw) / 2;
        int by = cy + 12;
        g_idle_btn_open = (SDL_Rect){ bx, by, b1w, bh };
        g_idle_btn_path = (SDL_Rect){ bx + b1w + gap, by, b2w, bh };

        bool h1 = (g_mouse_x >= g_idle_btn_open.x && g_mouse_x < g_idle_btn_open.x + g_idle_btn_open.w &&
                   g_mouse_y >= g_idle_btn_open.y && g_mouse_y < g_idle_btn_open.y + g_idle_btn_open.h);
        bool h2 = (g_mouse_x >= g_idle_btn_path.x && g_mouse_x < g_idle_btn_path.x + g_idle_btn_path.w &&
                   g_mouse_y >= g_idle_btn_path.y && g_mouse_y < g_idle_btn_path.y + g_idle_btn_path.h);

        SDL_SetRenderDrawColor(g_ren, h1 ? 37 : 26, h1 ? 99 : 66, h1 ? 175 : 122, 255);
        SDL_RenderFillRect(g_ren, &g_idle_btn_open);
        SDL_SetRenderDrawColor(g_ren, 96, 165, 250, 255);
        SDL_RenderDrawRect(g_ren, &g_idle_btn_open);
        draw_text(g_ren, g_idle_btn_open.x + 10, g_idle_btn_open.y + 8, b1, 1, fg);

        SDL_SetRenderDrawColor(g_ren, h2 ? 42 : 28, h2 ? 52 : 35, h2 ? 70 : 48, 255);
        SDL_RenderFillRect(g_ren, &g_idle_btn_path);
        SDL_SetRenderDrawColor(g_ren, 100, 116, 139, 255);
        SDL_RenderDrawRect(g_ren, &g_idle_btn_path);
        draw_text(g_ren, g_idle_btn_path.x + 10, g_idle_btn_path.y + 8, b2, 1, fg);
    }

    // Live CPU Debugger panel (F9) — 5 Tabs: Disasm | Stack | Memory | SysRegs | MemMap
    g_dbg_line_cnt = 0;
    g_dbg_sub_cnt = 0;
    map_sync_watcher();

    if (g_dbg_panel) {
        int pw = (win_w >= 452) ? 440 : (win_w - 8);
        int ph = win_h - GUI_MENUBAR_H - 8;
        if (ph < 220) ph = 220;
        if (ph > win_h - GUI_MENUBAR_H - 4) ph = win_h - GUI_MENUBAR_H - 4;
        int px = win_w - pw - 4;
        int py = GUI_MENUBAR_H + 4;
        g_dbg_panel_rect = (SDL_Rect){ px, py, pw, ph };

        SDL_SetRenderDrawColor(g_ren, 14, 19, 27, 242);
        SDL_RenderFillRect(g_ren, &g_dbg_panel_rect);
        SDL_SetRenderDrawColor(g_ren, 64, 86, 118, 255);
        SDL_RenderDrawRect(g_ren, &g_dbg_panel_rect);

        SDL_Color cyan  = { 125, 211, 252, 255 };
        SDL_Color gold  = { 250, 204, 21, 255 };
        SDL_Color red   = { 248, 113, 113, 255 };
        SDL_Color green = {  74, 222, 128, 255 };

        // Row 1: Debugger toolbar buttons
        static const char *BTNS[6] = { "Step", "+10", "Run", "BP@PC", "+BP", "Clr" };
        int bx = px + 6, by = py + 5;
        for (int i = 0; i < 6; i++) {
            const char *bl = (i == 2) ? (emu_is_paused() ? "Run" : "Brk") : BTNS[i];
            int bw = text_width(bl, 1) + 10;
            SDL_Rect br = { bx, by, bw, 17 };
            g_dbg_btns[i] = br;
            bool hov = (g_mouse_x >= br.x && g_mouse_x < br.x + br.w && g_mouse_y >= br.y && g_mouse_y < br.y + br.h);
            SDL_SetRenderDrawColor(g_ren, hov ? 48 : 28, hov ? 92 : 40, hov ? 158 : 58, 255);
            SDL_RenderFillRect(g_ren, &br);
            SDL_SetRenderDrawColor(g_ren, 82, 106, 140, 255);
            SDL_RenderDrawRect(g_ren, &br);
            draw_text(g_ren, br.x + 5, br.y + 5, bl, 1, fg);
            bx += bw + 4;
        }

        // Row 2: 9 Tabs
        static const char *TABS[9] = { "Dis", "Stk", "Mem", "Reg", "Map", "Prf", "LA", "Board", "Ser" };
        int tx = px + 6, ty = by + 21;
        for (int i = 0; i < 9; i++) {
            int tw = text_width(TABS[i], 1) + 10;
            SDL_Rect tr = { tx, ty, tw, 18 };
            g_dbg_tab_rects[i] = tr;
            bool act = (g_dbg_tab == i);
            bool hov = (g_mouse_x >= tr.x && g_mouse_x < tr.x + tr.w && g_mouse_y >= tr.y && g_mouse_y < tr.y + tr.h);
            SDL_SetRenderDrawColor(g_ren, act ? 36 : (hov ? 30 : 20), act ? 76 : (hov ? 44 : 28), act ? 136 : (hov ? 64 : 40), 255);
            SDL_RenderFillRect(g_ren, &tr);
            SDL_SetRenderDrawColor(g_ren, act ? 96 : 56, act ? 165 : 72, act ? 250 : 96, 255);
            SDL_RenderDrawRect(g_ren, &tr);
            draw_text(g_ren, tr.x + 5, tr.y + 5, TABS[i], 1, act ? gold : fg);
            tx += tw + 3;
        }
        g_prof_row_cnt = 0;
        g_mem_grid_rows = 0;
        SDL_SetRenderDrawColor(g_ren, 52, 68, 92, 255);
        SDL_RenderDrawLine(g_ren, px + 4, ty + 20, px + pw - 4, ty + 20);

        int cy = ty + 25;
        char ln[128];

        #define ADD_SUB_BTN(ID, X, Y, LABEL) do { \
            int _w = text_width((LABEL), 1) + 10; \
            SDL_Rect _r = { (X), (Y), _w, 16 }; \
            if (g_dbg_sub_cnt < 16) { g_dbg_sub_btns[g_dbg_sub_cnt] = _r; g_dbg_sub_ids[g_dbg_sub_cnt] = (ID); g_dbg_sub_cnt++; } \
            bool _h = (g_mouse_x >= _r.x && g_mouse_x < _r.x + _r.w && g_mouse_y >= _r.y && g_mouse_y < _r.y + _r.h); \
            SDL_SetRenderDrawColor(g_ren, _h ? 48 : 26, _h ? 90 : 36, _h ? 152 : 52, 255); \
            SDL_RenderFillRect(g_ren, &_r); \
            SDL_SetRenderDrawColor(g_ren, 74, 96, 128, 255); \
            SDL_RenderDrawRect(g_ren, &_r); \
            draw_text(g_ren, _r.x + 5, _r.y + 4, (LABEL), 1, fg); \
            (X) += _w + 4; \
        } while (0)

        if (g_dbg_tab == 0) {
            // ---- TAB 0: DISASM (Program Viewer + Core Regs) ----
            if (g_dis_follow) g_dis_base = C.pc;
            int sx = px + 6;
            ADD_SUB_BTN(101, sx, cy, "< -16");
            ADD_SUB_BTN(102, sx, cy, "+16 >");
            ADD_SUB_BTN(103, sx, cy, g_dis_follow ? "Follow:ON" : "Follow:OFF");
            ADD_SUB_BTN(104, sx, cy, "Goto...");
            cy += 20;

            uint32_t sym_a = 0;
            const char *pcsym = emu_sym_lookup(C.pc, &sym_a);
            if (pcsym) snprintf(ln, sizeof ln, "PC:%08X <%s+0x%X>", C.pc, pcsym, C.pc - sym_a);
            else       snprintf(ln, sizeof ln, "PC:%08X SP:%08X RA:%08X PS:%04X", C.pc, C.a[1], C.a[0], C.ps & 0xFFFFu);
            draw_text(g_ren, px + 8, cy, ln, 1, gold); cy += 12;

            // Compact a0..a15 in 4 rows x 4 cols
            for (int r = 0; r < 4 && cy < py + ph - 90; r++) {
                int i = r * 4;
                snprintf(ln, sizeof ln, "a%-2d:%08X a%-2d:%08X a%-2d:%08X", i, C.a[i], i + 1, C.a[i + 1], i + 2, C.a[i + 2]);
                draw_text(g_ren, px + 8, cy, ln, 1, fg);
                cy += 10;
            }
            snprintf(ln, sizeof ln, "a3 :%08X a7 :%08X a11:%08X a15:%08X", C.a[3], C.a[7], C.a[11], C.a[15]);
            draw_text(g_ren, px + 8, cy, ln, 1, dim); cy += 12;

            SDL_SetRenderDrawColor(g_ren, 52, 66, 88, 255);
            SDL_RenderDrawLine(g_ren, px + 6, cy, px + pw - 6, cy);
            cy += 5;
            draw_text(g_ren, px + 8, cy, "Program Viewer (click line = toggle BP, wheel=scroll):", 1, cyan);
            cy += 11;

            uint32_t dpc = g_dis_base;
            for (int i = 0; i < 16 && cy < py + ph - 24; i++) {
                char dis[64];
                int ilen = emu_disasm_at(dpc, dis, sizeof dis);
                bool is_pc = (dpc == C.pc);
                bool is_bp = emu_dbg_bp_has(dpc);
                if (g_dbg_line_cnt < 18) {
                    g_dbg_line_addr[g_dbg_line_cnt] = dpc;
                    g_dbg_line_y[g_dbg_line_cnt] = cy;
                    g_dbg_line_cnt++;
                }
                if (is_pc) {
                    SDL_Rect hi = { px + 4, cy - 1, pw - 8, 11 };
                    SDL_SetRenderDrawColor(g_ren, 34, 68, 112, 220);
                    SDL_RenderFillRect(g_ren, &hi);
                }
                snprintf(ln, sizeof ln, "%c%c%08X %s", is_bp ? '*' : ' ', is_pc ? '>' : ' ', dpc, dis);
                draw_text(g_ren, px + 6, cy, ln, 1, is_bp ? red : is_pc ? gold : fg);
                dpc += (uint32_t)ilen;
                cy += 11;
            }
        } else if (g_dbg_tab == 1) {
            // ---- TAB 1: STACK VIEWER ----
            int sx = px + 6;
            ADD_SUB_BTN(201, sx, cy, "-0x20");
            ADD_SUB_BTN(202, sx, cy, "+0x20");
            ADD_SUB_BTN(203, sx, cy, "Reset SP");
            cy += 20;

            uint32_t sp = C.a[1];
            snprintf(ln, sizeof ln, "SP(a1):%08X  RA(a0):%08X  off:%+d", sp, C.a[0], (int)g_stack_off);
            draw_text(g_ren, px + 8, cy, ln, 1, gold); cy += 13;
            draw_text(g_ren, px + 8, cy, "Offset  Address    Value      ASCII  Hint", 1, cyan); cy += 12;

            uint32_t base = (uint32_t)((int64_t)sp + g_stack_off) & ~3u;
            for (int i = 0; i < 20 && cy < py + ph - 24; i++) {
                uint32_t a = base + (uint32_t)(i * 4);
                uint32_t v = 0;
                bool ok = emu_peek_u32(a, &v);
                int32_t rel = (int32_t)(a - sp);
                char asc[5] = "....";
                for (int b = 0; b < 4; b++) {
                    uint8_t ch = (uint8_t)((v >> (b * 8)) & 0xFFu);
                    asc[b] = (ok && ch >= 32 && ch < 127) ? (char)ch : '.';
                }
                const char *tag = "";
                SDL_Color lc = fg;
                if (!ok) { tag = "unmap"; lc = dim; }
                else if (v - IRAM_BASE < IRAM_SIZE) { const char *s = emu_sym_lookup(v, NULL); tag = s ? s : "<IRAM>"; lc = green; }
                else if (v - FLASHMAP_BASE < FLASHMAP_SIZE) { const char *s = emu_sym_lookup(v, NULL); tag = s ? s : "<IROM>"; lc = green; }
                else if (v - ROM_BASE < ROM_SIZE) { tag = "<ROM>"; lc = cyan; }
                else if (v - DRAM_BASE < DRAM_SIZE) { tag = "<DRAM>"; lc = gold; }
                if (rel == 0) {
                    SDL_Rect hi = { px + 4, cy - 1, pw - 8, 11 };
                    SDL_SetRenderDrawColor(g_ren, 34, 68, 112, 200);
                    SDL_RenderFillRect(g_ren, &hi);
                }
                char sgn = (rel < 0) ? '-' : '+';
                uint32_t arel = (uint32_t)(rel < 0 ? -rel : rel);
                if (ok) snprintf(ln, sizeof ln, "%c%04X  %08X  %08X  %s  %s", sgn, arel, a, v, asc, tag);
                else    snprintf(ln, sizeof ln, "%c%04X  %08X  --------  ----  %s", sgn, arel, a, tag);
                draw_text(g_ren, px + 8, cy, ln, 1, lc);
                cy += 11;
            }
        } else if (g_dbg_tab == 2) {
            // ---- TAB 2: MEMORY HEX + ASCII VIEWER ----
            int sx = px + 6;
            char dd_lbl[40];
            snprintf(dd_lbl, sizeof dd_lbl, "Region v (%08X)", g_mem_addr);
            int ddw = text_width(dd_lbl, 1) + 12;
            g_mem_dd_btn = (SDL_Rect){ sx, cy, ddw, 16 };
            SDL_SetRenderDrawColor(g_ren, 28, 42, 64, 255);
            SDL_RenderFillRect(g_ren, &g_mem_dd_btn);
            SDL_SetRenderDrawColor(g_ren, 86, 116, 156, 255);
            SDL_RenderDrawRect(g_ren, &g_mem_dd_btn);
            draw_text(g_ren, g_mem_dd_btn.x + 6, g_mem_dd_btn.y + 4, dd_lbl, 1, cyan);
            sx += ddw + 4;
            ADD_SUB_BTN(301, sx, cy, "-100");
            ADD_SUB_BTN(302, sx, cy, "+100");
            ADD_SUB_BTN(303, sx, cy, "Goto");
            ADD_SUB_BTN(304, sx, cy, "Edit");
            cy += 21;

            draw_text(g_ren, px + 8, cy, "Address   00 01 02 03  04 05 06 07  ASCII (click byte=edit)", 1, cyan); cy += 12;
            g_mem_grid_x = px + 8 + 10 * 6; // start of byte 00
            g_mem_grid_y = cy;
            g_mem_grid_rows = 0;
            for (int r = 0; r < 18 && cy < py + ph - 24; r++) {
                uint32_t row_a = g_mem_addr + (uint32_t)(r * 8);
                char hexp[40], ascp[12];
                int ho = 0;
                for (int c = 0; c < 8; c++) {
                    uint8_t b = 0;
                    bool ok = emu_peek_byte(row_a + (uint32_t)c, &b);
                    if (c == 4) hexp[ho++] = ' ';
                    if (ok) ho += snprintf(hexp + ho, sizeof(hexp) - (size_t)ho, "%02X ", b);
                    else    ho += snprintf(hexp + ho, sizeof(hexp) - (size_t)ho, "-- ");
                    ascp[c] = (ok && b >= 32 && b < 127) ? (char)b : '.';
                    // Highlight hovered byte cell
                    int bx_c = g_mem_grid_x + (c * 3 + (c >= 4 ? 1 : 0)) * 6;
                    if (!g_mem_dd_open && g_mouse_x >= bx_c - 1 && g_mouse_x < bx_c + 13 &&
                        g_mouse_y >= cy - 1 && g_mouse_y < cy + 10) {
                        SDL_Rect hcell = { bx_c - 1, cy - 1, 14, 10 };
                        SDL_SetRenderDrawColor(g_ren, 56, 108, 178, 220);
                        SDL_RenderFillRect(g_ren, &hcell);
                    }
                }
                ascp[8] = 0;
                snprintf(ln, sizeof ln, "%08X  %s %s", row_a, hexp, ascp);
                draw_text(g_ren, px + 8, cy, ln, 1, fg);
                cy += 11;
                g_mem_grid_rows++;
            }

            if (g_mem_dd_open) {
                int dw = 190, dh = MEM_PRESET_COUNT * 16 + 6;
                g_mem_dd_rect = (SDL_Rect){ g_mem_dd_btn.x, g_mem_dd_btn.y + g_mem_dd_btn.h + 2, dw, dh };
                SDL_SetRenderDrawColor(g_ren, 18, 24, 34, 252);
                SDL_RenderFillRect(g_ren, &g_mem_dd_rect);
                SDL_SetRenderDrawColor(g_ren, 96, 148, 220, 255);
                SDL_RenderDrawRect(g_ren, &g_mem_dd_rect);
                for (int i = 0; i < MEM_PRESET_COUNT; i++) {
                    int iy = g_mem_dd_rect.y + 3 + i * 16;
                    bool hov = (g_mouse_x >= g_mem_dd_rect.x && g_mouse_x < g_mem_dd_rect.x + dw &&
                                g_mouse_y >= iy && g_mouse_y < iy + 16);
                    if (hov) {
                        SDL_Rect hi = { g_mem_dd_rect.x + 2, iy, dw - 4, 16 };
                        SDL_SetRenderDrawColor(g_ren, 42, 86, 150, 255);
                        SDL_RenderFillRect(g_ren, &hi);
                    }
                    draw_text(g_ren, g_mem_dd_rect.x + 8, iy + 4, MEM_PRESETS[i].name, 1, fg);
                }
            }
        } else if (g_dbg_tab == 3) {
            // ---- TAB 3: FULL SYSTEM & CPU REGISTERS ----
            snprintf(ln, sizeof ln, "PC :%08X  PS :%08X (IL=%u EX=%u UM=%u)",
                     C.pc, C.ps, C.ps & PS_INTLEVEL, (C.ps & PS_EXCM) ? 1u : 0u, (C.ps & PS_UM) ? 1u : 0u);
            draw_text(g_ren, px + 8, cy, ln, 1, gold); cy += 12;
            snprintf(ln, sizeof ln, "SAR:%02u  CCOUNT:%08X  CCOMP0:%08X", C.sar, cpu_ccount(), C.ccompare);
            draw_text(g_ren, px + 8, cy, ln, 1, cyan); cy += 12;
            snprintf(ln, sizeof ln, "INTEN:%04X INTPND:%04X IRQL:%04X IRQR:%04X",
                     C.intenable & 0xFFFFu, C.intpend & 0xFFFFu, E.irq_lines & 0xFFFFu, E.irq_req & 0xFFFFu);
            draw_text(g_ren, px + 8, cy, ln, 1, cyan); cy += 12;
            snprintf(ln, sizeof ln, "VECBASE:%08X  LITBASE:%08X", C.vecbase, C.litbase);
            draw_text(g_ren, px + 8, cy, ln, 1, fg); cy += 11;
            snprintf(ln, sizeof ln, "EPC1:%08X EPC2:%08X EPC3:%08X", C.epc[1], C.epc[2], C.epc[3]);
            draw_text(g_ren, px + 8, cy, ln, 1, fg); cy += 11;
            snprintf(ln, sizeof ln, "EPS2:%08X EPS3:%08X DEPC:%08X", C.eps[2], C.eps[3], C.depc);
            draw_text(g_ren, px + 8, cy, ln, 1, fg); cy += 11;
            snprintf(ln, sizeof ln, "EXCCAUSE:%02u EXCVADDR:%08X DBG:%04X", C.exccause, C.excvaddr, C.debugcause & 0xFFFFu);
            draw_text(g_ren, px + 8, cy, ln, 1, red); cy += 11;
            snprintf(ln, sizeof ln, "EXCS1:%08X EXCS2:%08X EXCS3:%08X", C.excsave[1], C.excsave[2], C.excsave[3]);
            draw_text(g_ren, px + 8, cy, ln, 1, fg); cy += 11;
            snprintf(ln, sizeof ln, "SCOMP1:%08X THRPTR:%08X WAITI:%d", C.scompare1, C.threadptr, C.waiting);
            draw_text(g_ren, px + 8, cy, ln, 1, dim); cy += 11;
            snprintf(ln, sizeof ln, "MISC0:%08X MISC1:%08X MHz:%u", C.misc[0], C.misc[1], emu_get_cpu_mhz());
            draw_text(g_ren, px + 8, cy, ln, 1, dim); cy += 13;

            SDL_SetRenderDrawColor(g_ren, 52, 66, 88, 255);
            SDL_RenderDrawLine(g_ren, px + 6, cy, px + pw - 6, cy);
            cy += 5;
            for (int i = 0; i < 8 && cy < py + ph - 24; i++) {
                const char *n0 = (i == 0) ? "RA" : (i == 1) ? "SP" : "  ";
                snprintf(ln, sizeof ln, "a%-2d%s:%08X     a%-2d  :%08X", i, n0, C.a[i], i + 8, C.a[i + 8]);
                draw_text(g_ren, px + 8, cy, ln, 1, (i <= 1) ? gold : fg);
                cy += 11;
            }
        } else if (g_dbg_tab == 4) {
            // ---- TAB 4: MEMORY PIXEL CANVAS (RGB Access Heatmap) ----
            int cw = 128, ch = 64;
            uint32_t csz = 8192u;
            map_dims(&cw, &ch, &csz);

            int sx = px + 6;
            const char *pname = (g_map_preset >= 0 && g_map_preset < MEM_PRESET_COUNT) ? MEM_PRESETS[g_map_preset].name : "Custom";
            char dd_lbl[44];
            snprintf(dd_lbl, sizeof dd_lbl, "%s v", pname);
            int ddw = text_width(dd_lbl, 1) + 10;
            if (ddw > 180) ddw = 180;
            g_map_dd_btn = (SDL_Rect){ sx, cy, ddw, 16 };
            SDL_SetRenderDrawColor(g_ren, 28, 42, 64, 255);
            SDL_RenderFillRect(g_ren, &g_map_dd_btn);
            SDL_SetRenderDrawColor(g_ren, 86, 116, 156, 255);
            SDL_RenderDrawRect(g_ren, &g_map_dd_btn);
            draw_text(g_ren, g_map_dd_btn.x + 5, g_map_dd_btn.y + 4, dd_lbl, 1, cyan);
            sx += ddw + 4;
            ADD_SUB_BTN(401, sx, cy, "-Pg");
            ADD_SUB_BTN(402, sx, cy, "+Pg");
            static const char *SZ_LBL[3] = { "4K", "8K", "16K" };
            ADD_SUB_BTN(403, sx, cy, SZ_LBL[g_map_size_idx]);
            ADD_SUB_BTN(404, sx, cy, "Clr");
            cy += 20;

            // Update adaptive RGB heatmap
            uint64_t d_insns = (E.cycles >= g_map_prev_cycles) ? (E.cycles - g_map_prev_cycles) : 0;
            g_map_prev_cycles = E.cycles;
            double dt_s = (g_map_prev_ns > 0 && wall_now_ns > g_map_prev_ns)
                          ? ((double)(wall_now_ns - g_map_prev_ns) * 1e-9) : 0.033;
            if (dt_s > 0.25) dt_s = 0.25;
            g_map_prev_ns = wall_now_ns;

            // Time-based decay factor (~1.5s fadeout)
            float decay = powf(0.22f, (float)dt_s);

            uint32_t max_r = 0, max_w = 0;
            for (uint32_t i = 0; i < csz; i++) {
                uint32_t rc = g_mem_watch.r_cnt[i];
                uint32_t wc = g_mem_watch.w_cnt[i];
                g_map_last_r[i] = rc;
                g_map_last_w[i] = wc;
                g_mem_watch.r_cnt[i] = 0;
                g_mem_watch.w_cnt[i] = 0;
                if (rc > max_r) max_r = rc;
                if (wc > max_w) max_w = wc;
            }
            g_map_max_r = max_r;
            g_map_max_w = max_w;
            // High-speed relative frequency mode when many instructions ran & cells have multi-hits
            bool rel_mode = (d_insns >= 2000u && (max_r > 1u || max_w > 1u));
            g_map_rel_mode = rel_mode;

            float log_mr = (max_r > 0) ? log1pf((float)max_r) : 1.0f;
            float log_mw = (max_w > 0) ? log1pf((float)max_w) : 1.0f;

            for (uint32_t i = 0; i < csz; i++) {
                uint32_t rc = g_map_last_r[i];
                uint32_t wc = g_map_last_w[i];

                float rh = g_map_r_heat[i] * decay;
                float bh = g_map_b_heat[i] * decay;
                if (wc > 0) {
                    float target = rel_mode ? (log1pf((float)wc) / log_mw * 255.0f) : 255.0f;
                    rh = rel_mode ? (rh * 0.55f + target * 0.45f) : fmaxf(rh, target);
                    if (rh > 255.0f) rh = 255.0f;
                }
                if (rc > 0) {
                    float target = rel_mode ? (log1pf((float)rc) / log_mr * 255.0f) : 255.0f;
                    bh = rel_mode ? (bh * 0.55f + target * 0.45f) : fmaxf(bh, target);
                    if (bh > 255.0f) bh = 255.0f;
                }
                g_map_r_heat[i] = rh;
                g_map_b_heat[i] = bh;

                uint8_t val = 0;
                bool ok = emu_peek_byte(g_map_addr + i, &val);
                uint8_t r8 = (uint8_t)(rh + 0.5f);
                uint8_t g8 = ok ? val : 0u;
                uint8_t b8 = (uint8_t)(bh + 0.5f);
                g_map_pix[i] = 0xFF000000u | ((uint32_t)r8 << 16) | ((uint32_t)g8 << 8) | (uint32_t)b8;
            }

            if (!g_map_tex || g_map_tex_w != cw || g_map_tex_h != ch) {
                if (g_map_tex) SDL_DestroyTexture(g_map_tex);
                g_map_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, cw, ch);
                g_map_tex_w = cw; g_map_tex_h = ch;
            }
            if (g_map_tex) SDL_UpdateTexture(g_map_tex, NULL, g_map_pix, cw * (int)sizeof(uint32_t));

            snprintf(ln, sizeof ln, "Base:%08X..%08X  %s",
                     g_map_addr, g_map_addr + csz - 1u,
                     rel_mode ? "Mode:RelFreq" : "Mode:TimeFade");
            draw_text(g_ren, px + 8, cy, ln, 1, gold); cy += 12;

            // Fit canvas inside panel
            int avail_w = pw - 16;
            int avail_h = (py + ph - 46) - cy;
            if (avail_h < 64) avail_h = 64;
            int sc = avail_w / cw;
            if (avail_h / ch < sc) sc = avail_h / ch;
            if (sc < 1) sc = 1;
            int dst_w = cw * sc, dst_h = ch * sc;
            g_map_canvas_rect = (SDL_Rect){ px + (pw - dst_w) / 2, cy, dst_w, dst_h };
            SDL_SetRenderDrawColor(g_ren, 60, 76, 102, 255);
            SDL_Rect border = { g_map_canvas_rect.x - 1, g_map_canvas_rect.y - 1, dst_w + 2, dst_h + 2 };
            SDL_RenderDrawRect(g_ren, &border);
            if (g_map_tex) SDL_RenderCopy(g_ren, g_map_tex, NULL, &g_map_canvas_rect);

            int ly = g_map_canvas_rect.y + g_map_canvas_rect.h + 5;
            draw_text(g_ren, px + 8, ly, "R=Write  G=ByteVal(0-255)  B=Read (click=Hex)", 1, dim);
            ly += 11;

            // Hover byte inspector
            if (g_mouse_x >= g_map_canvas_rect.x && g_mouse_x < g_map_canvas_rect.x + g_map_canvas_rect.w &&
                g_mouse_y >= g_map_canvas_rect.y && g_mouse_y < g_map_canvas_rect.y + g_map_canvas_rect.h &&
                !g_map_dd_open) {
                int bx_i = (g_mouse_x - g_map_canvas_rect.x) / sc;
                int by_i = (g_mouse_y - g_map_canvas_rect.y) / sc;
                if (bx_i >= 0 && bx_i < cw && by_i >= 0 && by_i < ch) {
                    uint32_t off = (uint32_t)(by_i * cw + bx_i);
                    uint8_t bv = 0;
                    bool ok = emu_peek_byte(g_map_addr + off, &bv);
                    snprintf(ln, sizeof ln, "Hover %08X: %s%02X (%3u) R:%u W:%u",
                             g_map_addr + off, ok ? "0x" : "--", bv, bv, g_map_last_r[off], g_map_last_w[off]);
                    draw_text(g_ren, px + 8, ly, ln, 1, cyan);
                }
            } else {
                snprintf(ln, sizeof ln, "Peak/frame: R=%u  W=%u  (%dx%d = %uB)",
                         g_map_max_r, g_map_max_w, cw, ch, csz);
                draw_text(g_ren, px + 8, ly, ln, 1, cyan);
            }

            if (g_map_dd_open) {
                int dw = 190, dh = MEM_PRESET_COUNT * 16 + 6;
                g_map_dd_rect = (SDL_Rect){ g_map_dd_btn.x, g_map_dd_btn.y + g_map_dd_btn.h + 2, dw, dh };
                SDL_SetRenderDrawColor(g_ren, 18, 24, 34, 252);
                SDL_RenderFillRect(g_ren, &g_map_dd_rect);
                SDL_SetRenderDrawColor(g_ren, 96, 148, 220, 255);
                SDL_RenderDrawRect(g_ren, &g_map_dd_rect);
                for (int i = 0; i < MEM_PRESET_COUNT; i++) {
                    int iy = g_map_dd_rect.y + 3 + i * 16;
                    bool hov = (g_mouse_x >= g_map_dd_rect.x && g_mouse_x < g_map_dd_rect.x + dw &&
                                g_mouse_y >= iy && g_mouse_y < iy + 16);
                    if (hov) {
                        SDL_Rect hi = { g_map_dd_rect.x + 2, iy, dw - 4, 16 };
                        SDL_SetRenderDrawColor(g_ren, 42, 86, 150, 255);
                        SDL_RenderFillRect(g_ren, &hi);
                    }
                    draw_text(g_ren, g_map_dd_rect.x + 8, iy + 4, MEM_PRESETS[i].name, 1, (i == g_map_preset) ? gold : fg);
                }
            }
        } else if (g_dbg_tab == 5) {
            // ---- TAB 5: OPTIONAL PROFILERS (CPU / iCache Hit-Miss Call-Stack) ----
            int sx = px + 6;
            bool active = (g_prof_mode == 1) ? ic_prof_is_active() : emu_prof_is_active();
            ADD_SUB_BTN(504, sx, cy, (g_prof_mode == 1) ? "iCache" : "CPU");
            ADD_SUB_BTN(501, sx, cy, active ? "Stop" : "Start");
            ADD_SUB_BTN(502, sx, cy, "Reset");
            ADD_SUB_BTN(505, sx, cy, (g_prof_unit == 1) ? "#" : "%");
            ADD_SUB_BTN(503, sx, cy, ".map");
            cy += 20;

            int hist_w = pw - 16;
            if (hist_w < 48) hist_w = 48;

            if (g_prof_mode == 0) {
                prof_entry_t top[14];
                uint64_t total = 0;
                int ntop = emu_prof_top(top, 12, &total);

                if (total >= 1000000ull)
                    snprintf(ln, sizeof ln, "CPU:%s  Syms:%d  Samples:%.2fM", active ? "REC " : "OFF ", emu_sym_count(), (double)total / 1e6);
                else if (total >= 1000ull)
                    snprintf(ln, sizeof ln, "CPU:%s  Syms:%d  Samples:%.1fK", active ? "REC " : "OFF ", emu_sym_count(), (double)total / 1e3);
                else
                    snprintf(ln, sizeof ln, "CPU:%s  Syms:%d  Samples:%llu", active ? "REC " : "OFF ", emu_sym_count(), (unsigned long long)total);
                draw_text(g_ren, px + 8, cy, ln, 1, active ? green : gold); cy += 13;

                draw_text(g_ren, px + 8, cy, (g_prof_unit == 0) ? "Pct     Symbol / Address (click=Disasm)" : "Hits    Symbol / Address (click=Disasm)", 1, cyan); cy += 12;
                if (ntop == 0) {
                    draw_text(g_ren, px + 8, cy + 6, "Click [Start] to record CPU hotspots (off=0% cost).", 1, dim);
                } else {
                    for (int i = 0; i < ntop && cy < py + ph - 26; i++) {
                        double pct = (total > 0) ? (100.0 * (double)top[i].hits / (double)total) : 0.0;
                        if (g_prof_unit == 0) snprintf(ln, sizeof ln, "%5.1f%%  %.40s", pct, top[i].name);
                        else if (top[i].hits >= 1000000ull) snprintf(ln, sizeof ln, "%5.1fM  %.40s", (double)top[i].hits / 1e6, top[i].name);
                        else if (top[i].hits >= 1000ull) snprintf(ln, sizeof ln, "%5.1fK  %.40s", (double)top[i].hits / 1e3, top[i].name);
                        else snprintf(ln, sizeof ln, "%6llu  %.40s", (unsigned long long)top[i].hits, top[i].name);
                        draw_text(g_ren, px + 8, cy, ln, 1, (i == 0) ? gold : fg);
                        SDL_Rect bg = { px + 8, cy + 9, hist_w, 5 };
                        SDL_SetRenderDrawColor(g_ren, 28, 34, 46, 220);
                        SDL_RenderFillRect(g_ren, &bg);
                        int fw = (int)((double)hist_w * (pct / 100.0));
                        if (fw > hist_w) fw = hist_w;
                        if (fw > 0) {
                            SDL_Rect bf = { px + 8, cy + 9, fw, 5 };
                            SDL_SetRenderDrawColor(g_ren, (pct > 25.0) ? 235 : 70, (pct > 25.0) ? 95 : 155, (pct > 25.0) ? 80 : 230, 230);
                            SDL_RenderFillRect(g_ren, &bf);
                        }
                        if (g_prof_row_cnt < 16) {
                            g_prof_row_addr[g_prof_row_cnt] = top[i].addr;
                            g_prof_row_y[g_prof_row_cnt] = cy;
                            g_prof_row_cnt++;
                        }
                        cy += 16;
                    }
                }
            } else {
                ic_prof_entry_t top[12];
                ic_prof_summary_t sum;
                int ntop = ic_prof_top(top, 10, &sum);
                uint64_t gtot = sum.total_hits + sum.total_misses;
                double hit_rate = gtot ? (100.0 * (double)sum.total_hits / (double)gtot) : 0.0;
                snprintf(ln, sizeof ln, "iC:%s Hit:%.1f%% M:%llu D:%llu SP:%d",
                         active ? "REC" : "OFF", hit_rate,
                         (unsigned long long)sum.total_misses,
                         (unsigned long long)sum.total_data_misses,
                         sum.stack_depth);
                draw_text(g_ren, px + 8, cy, ln, 1, active ? green : gold); cy += 13;

                draw_text(g_ren, px + 8, cy, (g_prof_unit == 0) ? "Hit%/Miss%  Incl Symbol (peak->root)" : "Incl H/M    Symbol (peak->root)", 1, cyan); cy += 12;
                if (ntop == 0) {
                    draw_text(g_ren, px + 8, cy + 6, "Click [Start] to record flash cache call-stack hits.", 1, dim);
                } else {
                    for (int i = 0; i < ntop && cy < py + ph - 26; i++) {
                        uint64_t etot = top[i].incl_hits + top[i].incl_misses;
                        if (g_prof_unit == 0) {
                            double hp = etot ? (100.0 * (double)top[i].incl_hits / (double)etot) : 0.0;
                            double mp = etot ? (100.0 * (double)top[i].incl_misses / (double)etot) : 0.0;
                            snprintf(ln, sizeof ln, "%4.1f/%4.1f%%  %.32s", hp, mp, top[i].name);
                        } else {
                            snprintf(ln, sizeof ln, "%5llu/%-4llu  %.32s",
                                     (unsigned long long)top[i].incl_hits,
                                     (unsigned long long)top[i].incl_misses,
                                     top[i].name);
                        }
                        draw_text(g_ren, px + 8, cy, ln, 1, (i == 0) ? gold : fg);

                        SDL_Rect bg = { px + 8, cy + 9, hist_w, 6 };
                        SDL_SetRenderDrawColor(g_ren, 26, 30, 42, 230);
                        SDL_RenderFillRect(g_ren, &bg);
                        uint32_t max_b = 1;
                        for (int b = 0; b < IC_PROF_HIST; b++) {
                            uint32_t s_b = top[i].hist_hits[b] + top[i].hist_misses[b];
                            if (s_b > max_b) max_b = s_b;
                        }
                        int bw = hist_w / IC_PROF_HIST;
                        if (bw < 2) bw = 2;
                        for (int b = 0; b < IC_PROF_HIST; b++) {
                            uint32_t bh = top[i].hist_hits[b];
                            uint32_t bm = top[i].hist_misses[b];
                            uint32_t bt = bh + bm;
                            if (!bt) continue;
                            int bx = px + 8 + (b * hist_w) / IC_PROF_HIST;
                            int th = (int)(((uint64_t)bt * 6u) / max_b);
                            if (th < 1) th = 1;
                            int mh = (int)(((uint64_t)bm * (uint64_t)th) / bt);
                            if (bm > 0 && mh < 1) mh = 1;
                            int hh = th - mh;
                            if (hh > 0) {
                                SDL_Rect r_h = { bx, cy + 9 + (6 - th), (bw > 1 ? bw - 1 : 1), hh };
                                SDL_SetRenderDrawColor(g_ren, 52, 211, 153, 235);
                                SDL_RenderFillRect(g_ren, &r_h);
                            }
                            if (mh > 0) {
                                SDL_Rect r_m = { bx, cy + 9 + (6 - mh), (bw > 1 ? bw - 1 : 1), mh };
                                SDL_SetRenderDrawColor(g_ren, 248, 113, 113, 235);
                                SDL_RenderFillRect(g_ren, &r_m);
                            }
                        }
                        if (g_prof_row_cnt < 16) {
                            g_prof_row_addr[g_prof_row_cnt] = top[i].addr;
                            g_prof_row_y[g_prof_row_cnt] = cy;
                            g_prof_row_cnt++;
                        }
                        cy += 17;
                    }
                }
            }
        } else if (g_dbg_tab == 6) {
            // ---- TAB 6: 8-CHANNEL LOGIC ANALYZER ----
            int tmode = 0, tpin = g_la_trig_pin; bool triggered = false, armed = false;
            uint64_t trig_tick = 0;
            soc_la_get_trigger(&tmode, &tpin, &triggered, &armed, &trig_tick);
            static const char *TMODES[4] = { "Free", "Rise", "Fall", "Any" };

            // Row 1: Run/Hold, Arm, Clr, Rate dropdown, Zoom -/+, Export dropdown
            int sx = px + 6;
            ADD_SUB_BTN(601, sx, cy, soc_la_is_enabled() ? "Hold" : "Run");
            ADD_SUB_BTN(602, sx, cy, "Arm");
            ADD_SUB_BTN(611, sx, cy, "Clr");
            char tb[28];
            snprintf(tb, sizeof tb, "%s v", LA_RATE_LBL[g_la_rate_idx]);
            int r_idx = g_dbg_sub_cnt;
            ADD_SUB_BTN(606, sx, cy, tb);
            if (r_idx < g_dbg_sub_cnt) g_la_rate_btn = g_dbg_sub_btns[r_idx];
            ADD_SUB_BTN(607, sx, cy, "-");
            ADD_SUB_BTN(608, sx, cy, "+");
            int e_idx = g_dbg_sub_cnt;
            ADD_SUB_BTN(605, sx, cy, "Exp v");
            if (e_idx < g_dbg_sub_cnt) g_la_exp_btn = g_dbg_sub_btns[e_idx];
            cy += 19;

            // Row 2: Trigger mode, Trigger GPIO pin, Align (0-100%), Channels dropdown, Cap/Duration dropdown
            sx = px + 6;
            snprintf(tb, sizeof tb, "Trg:%s", TMODES[tmode & 3]);
            ADD_SUB_BTN(603, sx, cy, tb);
            snprintf(tb, sizeof tb, "G%d", g_la_trig_pin);
            ADD_SUB_BTN(604, sx, cy, tb);
            snprintf(tb, sizeof tb, "T:%d%%", (int)(g_la_trig_pos * 100.0f + 0.5f));
            ADD_SUB_BTN(609, sx, cy, tb);
            int vis_cnt = 0;
            for (int c = 0; c < LA_CHANNELS; c++) if (!g_la_hidden[c]) vis_cnt++;
            snprintf(tb, sizeof tb, "Ch:%d v", vis_cnt);
            int c_idx = g_dbg_sub_cnt;
            ADD_SUB_BTN(610, sx, cy, tb);
            if (c_idx < g_dbg_sub_cnt) g_la_ch_btn = g_dbg_sub_btns[c_idx];
            snprintf(tb, sizeof tb, "Cap:%s v", LA_CAPS[g_la_cap_idx].btn);
            int cap_i = g_dbg_sub_cnt;
            ADD_SUB_BTN(612, sx, cy, tb);
            if (cap_i < g_dbg_sub_cnt) g_la_cap_btn = g_dbg_sub_btns[cap_i];
            cy += 19;

            uint64_t now_tick = 0;
            int nsnap = soc_la_snapshot(g_la_snap, 4096, &now_tick);
            uint32_t live_mask = soc_la_live_mask();

            uint64_t span_ticks = LA_SPANS_US[g_la_zoom_idx] * 160ull;
            uint64_t base_end = (soc_la_is_enabled() || nsnap == 0) ? now_tick : g_la_snap[nsnap - 1].tick;
            if (nsnap > 0 && base_end < g_la_snap[nsnap - 1].tick) base_end = g_la_snap[nsnap - 1].tick;
            g_la_last_base_end = base_end;

            // Auto-align window when a new trigger fires (place trigger at g_la_trig_pos)
            if (triggered && trig_tick != 0 && trig_tick != g_la_last_trig_tick) {
                g_la_last_trig_tick = trig_tick;
                la_apply_trig_align(trig_tick, base_end);
            }
            if (!triggered) g_la_last_trig_tick = 0;

            int64_t t_end_s = (int64_t)base_end + g_la_pan_ticks;
            if (t_end_s < (int64_t)span_ticks) t_end_s = (int64_t)span_ticks;
            uint64_t t_end = (uint64_t)t_end_s;
            uint64_t t_start = (t_end > span_ticks) ? (t_end - span_ticks) : 0;

            const char *st = triggered ? "TRIG" : armed ? "ARM " : soc_la_is_enabled() ? "RUN " : "HOLD";
            SDL_Color stc = triggered ? gold : armed ? cyan : soc_la_is_enabled() ? green : dim;
            snprintf(ln, sizeof ln, "%s Win:%s %s Edges:%d%s",
                     st, LA_SPAN_LBL[g_la_zoom_idx], LA_RATE_LBL[g_la_rate_idx],
                     nsnap, (g_la_pan_ticks != 0) ? " [PAN]" : "");
            draw_text(g_ren, px + 8, cy, ln, 1, stc);
            cy += 12;

            int lbl_w = 104;
            int wx = px + 6 + lbl_w;
            int ww = pw - 12 - lbl_w;
            if (ww < 80) ww = 80;

            // Slideable Trigger Alignment Rail above waveform
            SDL_Rect tbar = { wx, cy, ww, 11 };
            g_la_trig_bar_rect = tbar;
            draw_text(g_ren, px + 8, cy + 2, "Trig Align:", 1, dim);
            SDL_SetRenderDrawColor(g_ren, 16, 22, 32, 255);
            SDL_RenderFillRect(g_ren, &tbar);
            SDL_SetRenderDrawColor(g_ren, 44, 58, 78, 255);
            SDL_RenderDrawRect(g_ren, &tbar);
            for (int g = 1; g < 4; g++) {
                int gx = wx + (ww * g) / 4;
                SDL_SetRenderDrawColor(g_ren, 42, 54, 72, 255);
                SDL_RenderDrawLine(g_ren, gx, cy + 2, gx, cy + 9);
            }
            int tx_pos = wx + (int)(g_la_trig_pos * (float)(ww - 1) + 0.5f);
            int th_x = tx_pos - 5;
            if (th_x < wx + 1) th_x = wx + 1;
            if (th_x > wx + ww - 12) th_x = wx + ww - 12;
            SDL_Rect thumb = { th_x, cy + 1, 11, 9 };
            SDL_SetRenderDrawColor(g_ren, g_la_trig_sliding ? 250 : 239, g_la_trig_sliding ? 204 : 68, g_la_trig_sliding ? 21 : 68, 255);
            SDL_RenderFillRect(g_ren, &thumb);
            draw_text(g_ren, th_x + 3, cy + 2, "T", 1, (SDL_Color){ 10, 14, 20, 255 });
            cy += 13;

            int avail_h = (py + ph - 34) - cy;
            int row_h = (vis_cnt > 0) ? (avail_h / vis_cnt) : 20;
            if (row_h < 16) row_h = 16;
            if (row_h > 34) row_h = 34;
            int wave_top = cy;
            int wave_h = (vis_cnt > 0) ? (row_h * vis_cnt) : (avail_h > 40 ? avail_h : 40);

            SDL_Rect wbg = { wx, wave_top, ww, wave_h };
            g_la_wave_rect = wbg;
            SDL_SetRenderDrawColor(g_ren, 10, 14, 20, 255);
            SDL_RenderFillRect(g_ren, &wbg);
            SDL_SetRenderDrawColor(g_ren, 34, 46, 62, 255);
            for (int g = 1; g < 4; g++) {
                int gx = wx + (ww * g) / 4;
                SDL_RenderDrawLine(g_ren, gx, wave_top, gx, wave_top + wave_h);
            }
            // Subtle vertical alignment guide when sliding or armed
            if (g_la_trig_sliding || armed) {
                SDL_SetRenderDrawColor(g_ren, 239, 68, 68, 90);
                for (int gy = wave_top; gy < wave_top + wave_h; gy += 6) {
                    int gy2 = gy + 3; if (gy2 > wave_top + wave_h) gy2 = wave_top + wave_h;
                    SDL_RenderDrawLine(g_ren, tx_pos, gy, tx_pos, gy2);
                }
            }

            bool dd_any = (g_la_rate_dd_open || g_la_exp_dd_open || g_la_ch_dd_open || g_la_cap_dd_open);
            bool hover_in = (!dd_any && vis_cnt > 0 && g_mouse_x >= wx && g_mouse_x < wx + ww && g_mouse_y >= wave_top && g_mouse_y < wave_top + wave_h);
            int vis_map[LA_CHANNELS];
            int vr = 0;
            for (int c = 0; c < LA_CHANNELS; c++) {
                g_la_col_rects[c]  = (SDL_Rect){ 0, 0, 0, 0 };
                g_la_hide_rects[c] = (SDL_Rect){ 0, 0, 0, 0 };
                g_la_name_rects[c] = (SDL_Rect){ 0, 0, 0, 0 };
                g_la_pin_rects[c]  = (SDL_Rect){ 0, 0, 0, 0 };
                if (!g_la_hidden[c]) vis_map[vr++] = c;
            }
            int hov_row = hover_in ? ((g_mouse_y - wave_top) / row_h) : -1;
            int hov_ch = (hov_row >= 0 && hov_row < vis_cnt) ? vis_map[hov_row] : -1;
            uint64_t hov_tick = hover_in ? (t_start + (uint64_t)(g_mouse_x - wx) * span_ticks / (uint64_t)ww) : 0;
            uint64_t hov_prev_edge = 0, hov_next_edge = 0;

            if (vis_cnt == 0) {
                draw_text(g_ren, wx + 12, wave_top + wave_h / 2 - 4, "All channels hidden - click Ch v", 1, dim);
            }

            for (int r = 0; r < vis_cnt; r++) {
                int c = vis_map[r];
                int ry = wave_top + r * row_h;
                int y_hi = ry + 3;
                int y_lo = ry + row_h - 4;
                int pin = g_la_pins[c];
                SDL_Color col = LA_PALETTE[g_la_col_idx[c] % LA_PALETTE_COUNT];

                SDL_Rect lr = { px + 6, ry + 1, lbl_w - 3, row_h - 2 };
                SDL_SetRenderDrawColor(g_ren, 18, 24, 34, 255);
                SDL_RenderFillRect(g_ren, &lr);
                SDL_SetRenderDrawColor(g_ren, 44, 58, 78, 255);
                SDL_RenderDrawRect(g_ren, &lr);

                // [■] Color swatch (click cycles 12 colors)
                SDL_Rect cr = { lr.x + 2, ry + (row_h - 10) / 2, 10, 10 };
                g_la_col_rects[c] = cr;
                SDL_SetRenderDrawColor(g_ren, col.r, col.g, col.b, 255);
                SDL_RenderFillRect(g_ren, &cr);
                SDL_SetRenderDrawColor(g_ren, 200, 210, 224, 200);
                SDL_RenderDrawRect(g_ren, &cr);

                // [x] Hide button
                SDL_Rect hr = { cr.x + cr.w + 2, ry + (row_h - 10) / 2, 10, 10 };
                g_la_hide_rects[c] = hr;
                bool hhov = (!dd_any && g_mouse_x >= hr.x && g_mouse_x < hr.x + hr.w && g_mouse_y >= hr.y && g_mouse_y < hr.y + hr.h);
                SDL_SetRenderDrawColor(g_ren, hhov ? 120 : 30, hhov ? 38 : 40, hhov ? 44 : 54, 255);
                SDL_RenderFillRect(g_ren, &hr);
                draw_text(g_ren, hr.x + 2, hr.y + 1, "x", 1, hhov ? red : dim);

                // [G14] Pin pill on right side of gutter
                SDL_Rect pr = { lr.x + lr.w - 28, ry + 2, 26, row_h - 4 };
                g_la_pin_rects[c] = pr;
                bool phov = (!dd_any && g_mouse_x >= pr.x && g_mouse_x < pr.x + pr.w && g_mouse_y >= pr.y && g_mouse_y < pr.y + pr.h);
                SDL_SetRenderDrawColor(g_ren, phov ? 38 : 24, phov ? 64 : 34, phov ? 102 : 48, 255);
                SDL_RenderFillRect(g_ren, &pr);
                char pl[8];
                snprintf(pl, sizeof pl, "%sG%d", (pin == g_la_trig_pin && tmode != LA_TRIG_FREE) ? "*" : "", pin);
                draw_text(g_ren, pr.x + 2, ry + (row_h - 8) / 2, pl, 1, (pin == g_la_trig_pin && tmode != LA_TRIG_FREE) ? gold : fg);

                // Editable channel label in the middle
                SDL_Rect nr = { hr.x + hr.w + 2, ry + 2, pr.x - (hr.x + hr.w + 4), row_h - 4 };
                g_la_name_rects[c] = nr;
                bool nhov = (!dd_any && g_mouse_x >= nr.x && g_mouse_x < nr.x + nr.w && g_mouse_y >= nr.y && g_mouse_y < nr.y + nr.h);
                if (nhov) {
                    SDL_SetRenderDrawColor(g_ren, 30, 44, 66, 255);
                    SDL_RenderFillRect(g_ren, &nr);
                }
                char cl[10];
                snprintf(cl, sizeof cl, "%.7s", g_la_names[c]);
                draw_text(g_ren, nr.x + 2, ry + (row_h - 8) / 2, cl, 1, col);

                SDL_SetRenderDrawColor(g_ren, 26, 34, 46, 255);
                SDL_RenderDrawLine(g_ren, wx, ry + row_h - 1, wx + ww, ry + row_h - 1);

                int cur_lv = (int)((live_mask >> (pin & 31)) & 1u);
                int idx = 0;
                if (nsnap > 0) {
                    cur_lv = (int)((g_la_snap[0].gpio_mask >> (pin & 31)) & 1u);
                    while (idx < nsnap && g_la_snap[idx].tick <= t_start) {
                        cur_lv = (int)((g_la_snap[idx].gpio_mask >> (pin & 31)) & 1u);
                        idx++;
                    }
                }
                int prev_x = wx;
                SDL_SetRenderDrawColor(g_ren, col.r, col.g, col.b, 255);
                for (; idx < nsnap; idx++) {
                    uint64_t tk = g_la_snap[idx].tick;
                    if (tk > t_end) break;
                    int lv = (int)((g_la_snap[idx].gpio_mask >> (pin & 31)) & 1u);
                    if (lv == cur_lv) continue;
                    if (c == hov_ch) {
                        if (tk <= hov_tick) hov_prev_edge = tk;
                        else if (hov_next_edge == 0) hov_next_edge = tk;
                    }
                    int x = wx + (int)(((tk - t_start) * (uint64_t)ww) / span_ticks);
                    if (x < wx) x = wx;
                    if (x > wx + ww - 1) x = wx + ww - 1;
                    int y_cur = cur_lv ? y_hi : y_lo;
                    int y_new = lv ? y_hi : y_lo;
                    if (x > prev_x) SDL_RenderDrawLine(g_ren, prev_x, y_cur, x, y_cur);
                    SDL_RenderDrawLine(g_ren, x, y_cur, x, y_new);
                    prev_x = x;
                    cur_lv = lv;
                }
                int y_end = cur_lv ? y_hi : y_lo;
                SDL_RenderDrawLine(g_ren, prev_x, y_end, wx + ww - 1, y_end);
            }

            // Trigger marker vertical line
            if (triggered && trig_tick >= t_start && trig_tick <= t_end) {
                int tx = wx + (int)(((trig_tick - t_start) * (uint64_t)ww) / span_ticks);
                SDL_SetRenderDrawColor(g_ren, 248, 113, 113, 230);
                SDL_RenderDrawLine(g_ren, tx, wave_top, tx, wave_top + wave_h);
                draw_text(g_ren, tx + 2, wave_top + 2, "T", 1, red);
            }

            SDL_SetRenderDrawColor(g_ren, 56, 72, 96, 255);
            SDL_RenderDrawRect(g_ren, &wbg);

            if (hover_in && hov_ch >= 0) {
                SDL_SetRenderDrawColor(g_ren, 250, 204, 21, 180);
                SDL_RenderDrawLine(g_ren, g_mouse_x, wave_top, g_mouse_x, wave_top + wave_h);
                if (hov_prev_edge > 0 && hov_next_edge > hov_prev_edge) {
                    double dt_us = (double)(hov_next_edge - hov_prev_edge) / 160.0;
                    double hz = (dt_us > 0.0) ? (500000.0 / dt_us) : 0.0;
                    snprintf(ln, sizeof ln, "%s(G%d) pulse:%.2fus (~%.1fHz)", g_la_names[hov_ch], g_la_pins[hov_ch], dt_us, hz);
                } else if (triggered && trig_tick > 0) {
                    double rel_us = ((double)hov_tick - (double)trig_tick) / 160.0;
                    snprintf(ln, sizeof ln, "%s(G%d) T%+.2fus  Drag=Pan Wheel=Zoom", g_la_names[hov_ch], g_la_pins[hov_ch], rel_us);
                } else {
                    double rel_us = (double)(t_end - hov_tick) / 160.0;
                    snprintf(ln, sizeof ln, "%s(G%d) -%.2fus  Drag=Pan Wheel=Zoom", g_la_names[hov_ch], g_la_pins[hov_ch], rel_us);
                }
                draw_text(g_ren, px + 8, wave_top + wave_h + 3, ln, 1, gold);
            } else {
                draw_text(g_ren, px + 8, wave_top + wave_h + 3, "Swatch=Color  Name=Rename  x=Hide  Slide T=Align", 1, dim);
            }

            // Capture Rate Dropdown overlay
            if (g_la_rate_dd_open) {
                int dw = 152, ih = 13, dh = LA_RATE_COUNT * ih + 6;
                int dx = g_la_rate_btn.x;
                int dy = g_la_rate_btn.y + g_la_rate_btn.h + 2;
                if (dx + dw > px + pw - 4) dx = px + pw - dw - 4;
                if (dy + dh > py + ph - 4) dy = py + ph - dh - 4;
                g_la_rate_dd_rect = (SDL_Rect){ dx, dy, dw, dh };
                SDL_SetRenderDrawColor(g_ren, 18, 24, 34, 252);
                SDL_RenderFillRect(g_ren, &g_la_rate_dd_rect);
                SDL_SetRenderDrawColor(g_ren, 96, 148, 220, 255);
                SDL_RenderDrawRect(g_ren, &g_la_rate_dd_rect);
                for (int i = 0; i < LA_RATE_COUNT; i++) {
                    int iy = dy + 3 + i * ih;
                    bool hov = (g_mouse_x >= dx && g_mouse_x < dx + dw && g_mouse_y >= iy && g_mouse_y < iy + ih);
                    if (hov || i == g_la_rate_idx) {
                        SDL_Rect hi = { dx + 2, iy, dw - 4, ih };
                        SDL_SetRenderDrawColor(g_ren, hov ? 42 : 26, hov ? 86 : 52, hov ? 150 : 96, 255);
                        SDL_RenderFillRect(g_ren, &hi);
                    }
                    draw_text(g_ren, dx + 6, iy + 3, LA_RATE_MENU[i], 1, (i == g_la_rate_idx) ? gold : fg);
                }
            }
            // Export Format Dropdown overlay
            if (g_la_exp_dd_open) {
                int dw = 178, ih = 15, dh = LA_EXP_COUNT * ih + 6;
                int dx = g_la_exp_btn.x;
                int dy = g_la_exp_btn.y + g_la_exp_btn.h + 2;
                if (dx + dw > px + pw - 4) dx = px + pw - dw - 4;
                if (dy + dh > py + ph - 4) dy = py + ph - dh - 4;
                g_la_exp_dd_rect = (SDL_Rect){ dx, dy, dw, dh };
                SDL_SetRenderDrawColor(g_ren, 18, 24, 34, 252);
                SDL_RenderFillRect(g_ren, &g_la_exp_dd_rect);
                SDL_SetRenderDrawColor(g_ren, 96, 148, 220, 255);
                SDL_RenderDrawRect(g_ren, &g_la_exp_dd_rect);
                for (int i = 0; i < LA_EXP_COUNT; i++) {
                    int iy = dy + 3 + i * ih;
                    bool hov = (g_mouse_x >= dx && g_mouse_x < dx + dw && g_mouse_y >= iy && g_mouse_y < iy + ih);
                    if (hov) {
                        SDL_Rect hi = { dx + 2, iy, dw - 4, ih };
                        SDL_SetRenderDrawColor(g_ren, 42, 86, 150, 255);
                        SDL_RenderFillRect(g_ren, &hi);
                    }
                    draw_text(g_ren, dx + 6, iy + 4, LA_EXP_MENU[i], 1, fg);
                }
            }
            // Channels Show/Hide Dropdown overlay
            if (g_la_ch_dd_open) {
                int dw = 164, ih = 15, dh = (LA_CHANNELS + 1) * ih + 6;
                int dx = g_la_ch_btn.x;
                int dy = g_la_ch_btn.y + g_la_ch_btn.h + 2;
                if (dx + dw > px + pw - 4) dx = px + pw - dw - 4;
                if (dy + dh > py + ph - 4) dy = py + ph - dh - 4;
                g_la_ch_dd_rect = (SDL_Rect){ dx, dy, dw, dh };
                SDL_SetRenderDrawColor(g_ren, 18, 24, 34, 252);
                SDL_RenderFillRect(g_ren, &g_la_ch_dd_rect);
                SDL_SetRenderDrawColor(g_ren, 96, 148, 220, 255);
                SDL_RenderDrawRect(g_ren, &g_la_ch_dd_rect);
                for (int i = 0; i < LA_CHANNELS; i++) {
                    int iy = dy + 3 + i * ih;
                    bool hov = (g_mouse_x >= dx && g_mouse_x < dx + dw && g_mouse_y >= iy && g_mouse_y < iy + ih);
                    if (hov) {
                        SDL_Rect hi = { dx + 2, iy, dw - 4, ih };
                        SDL_SetRenderDrawColor(g_ren, 42, 86, 150, 255);
                        SDL_RenderFillRect(g_ren, &hi);
                    }
                    SDL_Color cc = LA_PALETTE[g_la_col_idx[i] % LA_PALETTE_COUNT];
                    SDL_Rect sw = { dx + 6, iy + 3, 9, 9 };
                    SDL_SetRenderDrawColor(g_ren, cc.r, cc.g, cc.b, g_la_hidden[i] ? 90 : 255);
                    SDL_RenderFillRect(g_ren, &sw);
                    char cln[40];
                    snprintf(cln, sizeof cln, "[%c] %-8.8s G%d", g_la_hidden[i] ? ' ' : 'x', g_la_names[i], g_la_pins[i]);
                    draw_text(g_ren, dx + 20, iy + 4, cln, 1, g_la_hidden[i] ? dim : fg);
                }
                int iy = dy + 3 + LA_CHANNELS * ih;
                bool hov = (g_mouse_x >= dx && g_mouse_x < dx + dw && g_mouse_y >= iy && g_mouse_y < iy + ih);
                if (hov) {
                    SDL_Rect hi = { dx + 2, iy, dw - 4, ih };
                    SDL_SetRenderDrawColor(g_ren, 42, 86, 150, 255);
                    SDL_RenderFillRect(g_ren, &hi);
                }
                draw_text(g_ren, dx + 20, iy + 4, "Show All Channels", 1, cyan);
            }
            // Capture Cap / Rolling Duration Dropdown overlay
            if (g_la_cap_dd_open) {
                int dw = 166, ih = 15, dh = LA_CAP_COUNT * ih + 6;
                int dx = g_la_cap_btn.x;
                int dy = g_la_cap_btn.y + g_la_cap_btn.h + 2;
                if (dx + dw > px + pw - 4) dx = px + pw - dw - 4;
                if (dy + dh > py + ph - 4) dy = py + ph - dh - 4;
                g_la_cap_dd_rect = (SDL_Rect){ dx, dy, dw, dh };
                SDL_SetRenderDrawColor(g_ren, 18, 24, 34, 252);
                SDL_RenderFillRect(g_ren, &g_la_cap_dd_rect);
                SDL_SetRenderDrawColor(g_ren, 96, 148, 220, 255);
                SDL_RenderDrawRect(g_ren, &g_la_cap_dd_rect);
                for (int i = 0; i < LA_CAP_COUNT; i++) {
                    int iy = dy + 3 + i * ih;
                    bool hov = (g_mouse_x >= dx && g_mouse_x < dx + dw && g_mouse_y >= iy && g_mouse_y < iy + ih);
                    if (hov || i == g_la_cap_idx) {
                        SDL_Rect hi = { dx + 2, iy, dw - 4, ih };
                        SDL_SetRenderDrawColor(g_ren, hov ? 42 : 26, hov ? 86 : 52, hov ? 150 : 96, 255);
                        SDL_RenderFillRect(g_ren, &hi);
                    }
                    draw_text(g_ren, dx + 6, iy + 4, LA_CAPS[i].menu, 1, (i == g_la_cap_idx) ? gold : fg);
                }
            }
        } else if (g_dbg_tab == 7) {
            // ---- TAB 7: BOARD (ESP-12F GPIO PADS, BOOT TIMELINE, NETWORK) ----
            int sx = px + 6;
            ADD_SUB_BTN(701, sx, cy, "Rel All");
            ADD_SUB_BTN(702, sx, cy, "Reset");
            ADD_SUB_BTN(703, sx, cy, "Power");
            cy += 20;

            uint64_t cyc = 0, vus = 0; int stg = 0;
            emu_get_stats(&cyc, &vus, &stg);
            static const char *RNAME[5] = { "-", "PWR", "RST", "SW", "WDT" };
            int rsn = (E.reset_reason >= 0 && E.reset_reason <= 4) ? E.reset_reason : 0;
            snprintf(ln, sizeof ln, "Boot #%llu (%s)  Up:%.2fs",
                     (unsigned long long)E.boot_count, RNAME[rsn], (double)vus / 1e6);
            draw_text(g_ren, px + 8, cy, ln, 1, gold);
            cy += 13;

            // Boot stage timeline pills: ROM -> EBOOT -> APP -> SDK -> SETUP -> LOOP
            static const char *STGS[6] = { "ROM", "EBOOT", "APP", "SDK", "SETUP", "LOOP" };
            int bx2 = px + 6;
            for (int s = 0; s < 6; s++) {
                int sw2 = text_width(STGS[s], 1) + 8;
                SDL_Rect sr = { bx2, cy, sw2, 14 };
                bool cur = (stg == s + 1);
                bool done = (stg > s + 1);
                SDL_SetRenderDrawColor(g_ren, cur ? 36 : done ? 20 : 16, cur ? 76 : done ? 58 : 22, cur ? 136 : done ? 44 : 30, 255);
                SDL_RenderFillRect(g_ren, &sr);
                SDL_SetRenderDrawColor(g_ren, cur ? 250 : done ? 74 : 48, cur ? 204 : done ? 222 : 58, cur ? 21 : done ? 128 : 74, 255);
                SDL_RenderDrawRect(g_ren, &sr);
                draw_text(g_ren, sr.x + 4, sr.y + 3, STGS[s], 1, cur ? gold : done ? green : dim);
                bx2 += sw2 + 3;
            }
            cy += 18;

            // Network status readout
            if (net_is_enabled()) {
                net_stats_t ns = net_get_stats();
                snprintf(ln, sizeof ln, "Net:%s IP:%u.%u.%u.%u TX:%llu RX:%llu",
                         ns.connected ? "UP" : "DOWN",
                         ns.ip & 255u, (ns.ip >> 8) & 255u, (ns.ip >> 16) & 255u, (ns.ip >> 24) & 255u,
                         (unsigned long long)ns.tx_packets, (unsigned long long)ns.rx_packets);
                draw_text(g_ren, px + 8, cy, ln, 1, ns.connected ? green : cyan);
            } else {
                draw_text(g_ren, px + 8, cy, "Net: Offline (start with --net for virtual Wi-Fi)", 1, dim);
            }
            cy += 14;

            // Interactive GPIO0..16 Pad Grid (3 cols x 6 rows)
            draw_text(g_ren, px + 8, cy, "GPIO Pads (click: LOW -> HIGH -> Release):", 1, dim);
            cy += 12;
            int cols = 3;
            int cw = (pw - 18) / cols;
            int ch = 22;
            for (int p = 0; p <= 16; p++) {
                int r = p / cols, col_i = p % cols;
                SDL_Rect pr = { px + 6 + col_i * (cw + 3), cy + r * (ch + 3), cw, ch };
                g_brd_pin_rects[p] = pr;
                bool is_flash = (p >= 6 && p <= 11);
                int lv = 0; char md = 'z';
                soc_pin_state(p, &lv, &md);
                int drv = soc_get_input(p);
                bool hov = (!is_flash && g_mouse_x >= pr.x && g_mouse_x < pr.x + pr.w && g_mouse_y >= pr.y && g_mouse_y < pr.y + pr.h);
                if (is_flash) SDL_SetRenderDrawColor(g_ren, 16, 18, 24, 255);
                else if (lv)  SDL_SetRenderDrawColor(g_ren, hov ? 34 : 20, hov ? 78 : 54, hov ? 54 : 38, 255);
                else          SDL_SetRenderDrawColor(g_ren, hov ? 32 : 20, hov ? 44 : 26, hov ? 64 : 36, 255);
                SDL_RenderFillRect(g_ren, &pr);
                if (drv >= 0) SDL_SetRenderDrawColor(g_ren, 250, 204, 21, 255);
                else if (lv && !is_flash) SDL_SetRenderDrawColor(g_ren, 74, 222, 128, 255);
                else SDL_SetRenderDrawColor(g_ren, 48, 60, 80, 255);
                SDL_RenderDrawRect(g_ren, &pr);

                const char *ms = (md == 's') ? "SD" : (md == 'o') ? "OUT" : (md == 'p') ? "IN^" : (md == 'u') ? "FN" : "IN~";
                char pl[32];
                if (is_flash) snprintf(pl, sizeof pl, "G%-2d FLASH", p);
                else if (drv >= 0) snprintf(pl, sizeof pl, "G%-2d %s D%d", p, ms, drv);
                else if (md == 's') snprintf(pl, sizeof pl, "G%-2d SD %d%%", p, soc_sd_duty(p));
                else snprintf(pl, sizeof pl, "G%-2d %s %s", p, ms, lv ? "HI" : "LO");
                draw_text(g_ren, pr.x + 4, pr.y + 7, pl, 1, is_flash ? dim : (drv >= 0) ? gold : lv ? green : fg);
            }
            cy += 6 * (ch + 3) + 6;
            memset(g_pcf_pin_rects, 0, sizeof g_pcf_pin_rects);
            if (soc_hc595_is_enabled()) {
                int hbits = 8; bool hoe = true;
                uint32_t hv = soc_hc595_outputs(&hbits, &hoe);
                char hdr[64];
                snprintf(hdr, sizeof hdr, "74HC595 (%db, 0x%0*X, OE:%s):", hbits, hbits / 4, hv, hoe ? "ON" : "HiZ");
                draw_text(g_ren, px + 8, cy, hdr, 1, cyan);
                cy += 11;
                int lcols = 8;
                int lw = (pw - 12 - (lcols - 1) * 2) / lcols;
                int lh = 15;
                int rows = (hbits + 7) / 8;
                for (int i = 0; i < hbits; i++) {
                    int r = i / lcols, c = i % lcols;
                    SDL_Rect lr = { px + 6 + c * (lw + 2), cy + r * (lh + 2), lw, lh };
                    bool hi = hoe && (((hv >> i) & 1u) != 0);
                    SDL_SetRenderDrawColor(g_ren, hi ? 20 : 16, hi ? 64 : 22, hi ? 36 : 32, 255);
                    SDL_RenderFillRect(g_ren, &lr);
                    SDL_SetRenderDrawColor(g_ren, hi ? 74 : 46, hi ? 222 : 58, hi ? 128 : 76, 255);
                    SDL_RenderDrawRect(g_ren, &lr);
                    char ql[8]; snprintf(ql, sizeof ql, "Q%d", i);
                    draw_text(g_ren, lr.x + 3, lr.y + 4, ql, 1, hi ? green : dim);
                }
                cy += rows * (lh + 2) + 5;
            }
            if (soc_pcf8574_is_enabled()) {
                uint8_t platch = 0, pext = 0, paddr = 0;
                uint8_t pv = soc_pcf8574_state(&platch, &pext, &paddr);
                char hdr[72];
                snprintf(hdr, sizeof hdr, "PCF8574 0x%02X (val 0x%02X, click P0-P7 = pull LOW):", paddr, pv);
                draw_text(g_ren, px + 8, cy, hdr, 1, cyan);
                cy += 11;
                int pcols = 4;
                int pw_c = (pw - 18) / pcols;
                int ph_c = 20;
                for (int i = 0; i < 8; i++) {
                    int r = i / pcols, c = i % pcols;
                    SDL_Rect pr = { px + 6 + c * (pw_c + 2), cy + r * (ph_c + 2), pw_c, ph_c };
                    g_pcf_pin_rects[i] = pr;
                    bool hi = ((pv >> i) & 1u) != 0;
                    int ext_v = soc_pcf8574_get_input(i);
                    bool hov = (g_mouse_x >= pr.x && g_mouse_x < pr.x + pr.w && g_mouse_y >= pr.y && g_mouse_y < pr.y + pr.h);
                    if (hi) SDL_SetRenderDrawColor(g_ren, hov ? 34 : 20, hov ? 78 : 54, hov ? 54 : 38, 255);
                    else    SDL_SetRenderDrawColor(g_ren, hov ? 32 : 20, hov ? 44 : 26, hov ? 64 : 36, 255);
                    SDL_RenderFillRect(g_ren, &pr);
                    if (ext_v == 0) SDL_SetRenderDrawColor(g_ren, 250, 204, 21, 255);
                    else if (hi)    SDL_SetRenderDrawColor(g_ren, 74, 222, 128, 255);
                    else            SDL_SetRenderDrawColor(g_ren, 48, 60, 80, 255);
                    SDL_RenderDrawRect(g_ren, &pr);
                    char pl[20];
                    snprintf(pl, sizeof pl, "P%d %s", i, ext_v == 0 ? "BTN0" : hi ? "HI" : "LO");
                    draw_text(g_ren, pr.x + 4, pr.y + 6, pl, 1, ext_v == 0 ? gold : hi ? green : fg);
                }
            }
        } else if (g_dbg_tab == 8) {
            // ---- TAB 8: SERIAL CONSOLE (UART0 TX LOG + RX SEND LINE) ----
            int sx = px + 6;
            ADD_SUB_BTN(801, sx, cy, "Send...");
            ADD_SUB_BTN(802, sx, cy, g_con_follow ? "Follow:ON" : "Follow:OFF");
            ADD_SUB_BTN(803, sx, cy, "Clear");
            cy += 20;

            int box_h = (py + ph - 22) - cy;
            if (box_h < 60) box_h = 60;
            SDL_Rect cb = { px + 6, cy, pw - 12, box_h };
            SDL_SetRenderDrawColor(g_ren, 10, 14, 20, 255);
            SDL_RenderFillRect(g_ren, &cb);
            SDL_SetRenderDrawColor(g_ren, 48, 62, 84, 255);
            SDL_RenderDrawRect(g_ren, &cb);

            int lh = 11;
            int vis_lines = (box_h - 6) / lh;
            int total = emu_console_count();
            int max_scroll = (total > vis_lines) ? (total - vis_lines) : 0;
            if (g_con_follow) g_con_scroll = max_scroll;
            if (g_con_scroll < 0) g_con_scroll = 0;
            if (g_con_scroll > max_scroll) g_con_scroll = max_scroll;

            int max_chars = (cb.w - 10) / 6;
            if (max_chars > 95) max_chars = 95;
            if (max_chars < 16) max_chars = 16;
            for (int i = 0; i < vis_lines && (g_con_scroll + i) < total; i++) {
                const char *line_s = emu_console_line(g_con_scroll + i);
                char trunc[100];
                snprintf(trunc, sizeof trunc, "%.*s", max_chars, line_s);
                draw_text(g_ren, cb.x + 5, cb.y + 3 + i * lh, trunc, 1, fg);
            }
        }
        #undef ADD_SUB_BTN

        // Breakpoints footer
        uint32_t bps[EMU_MAX_BPS];
        int nbp = emu_dbg_bp_list(bps, EMU_MAX_BPS);
        if (nbp == 0) {
            draw_text(g_ren, px + 8, py + ph - 14, "BPs: none (F2=BP@PC  F9=Dbg  F8=MemMap)", 1, dim);
        } else {
            int o = snprintf(ln, sizeof ln, "BPs(%d):", nbp);
            for (int i = 0; i < nbp && o < (int)sizeof(ln) - 10; i++)
                o += snprintf(ln + o, sizeof(ln) - (size_t)o, " %08X", bps[i]);
            draw_text(g_ren, px + 8, py + ph - 14, ln, 1, red);
        }
    }

    // Inline Input dialog (BP / Goto / Byte Edit / MIPS / LA Label / UART0 / Firmware Path)
    if (g_hex_mode != 0) {
        int bw = (g_hex_mode == 9) ? (win_w >= 460 ? 440 : (win_w - 16)) : 276;
        if (bw < 240) bw = 240;
        int bh = 74;
        SDL_Rect br = { (win_w - bw) / 2, GUI_MENUBAR_H + (win_h - GUI_MENUBAR_H - bh) / 2, bw, bh };
        SDL_SetRenderDrawColor(g_ren, 18, 24, 34, 252);
        SDL_RenderFillRect(g_ren, &br);
        SDL_SetRenderDrawColor(g_ren, 56, 189, 248, 255);
        SDL_RenderDrawRect(g_ren, &br);
        char htitle_buf[64];
        if (g_hex_mode == 5)
            snprintf(htitle_buf, sizeof htitle_buf, "Edit Byte @ %08X (cur %02X):", g_edit_addr, g_edit_old);
        else if (g_hex_mode == 7)
            snprintf(htitle_buf, sizeof htitle_buf, "Relabel CH%d (GPIO%d):", g_la_edit_ch, g_la_pins[g_la_edit_ch >= 0 ? g_la_edit_ch : 0]);
        else if (g_hex_mode == 8)
            snprintf(htitle_buf, sizeof htitle_buf, "Send text to UART0 RX (+CRLF):");
        else if (g_hex_mode == 9)
            snprintf(htitle_buf, sizeof htitle_buf, "Open Firmware Path (.bin / .elf):");
        const char *htitle = (g_hex_mode == 1) ? "Add Breakpoint (Hex Address):"
                           : (g_hex_mode == 2) ? "Disassembly Goto (Hex Address):"
                           : (g_hex_mode == 3) ? "Memory Viewer Goto (Hex Address):"
                           : (g_hex_mode == 4) ? "MemMap Base Address (Hex):"
                           : (g_hex_mode == 5 || g_hex_mode == 7 || g_hex_mode == 8 || g_hex_mode == 9) ? htitle_buf
                                               : "Set Target MIPS (e.g. 80, 10, 0.5):";
        draw_text(g_ren, br.x + 10, br.y + 10, htitle, 1, fg);
        SDL_Rect inp = { br.x + 10, br.y + 28, bw - 20, 20 };
        char hx[128];
        if (g_hex_mode == 6)      snprintf(hx, sizeof hx, "%s_ MIPS", g_bp_hex);
        else if (g_hex_mode == 7 || g_hex_mode == 8) snprintf(hx, sizeof hx, "%s_", g_bp_hex);
        else if (g_hex_mode == 9) {
            int max_chars = (inp.w - 16) / 6;
            if (max_chars < 16) max_chars = 16;
            if (max_chars > 120) max_chars = 120;
            size_t plen = strlen(g_path_input);
            const char *disp = g_path_input;
            if ((int)plen > max_chars - 1) disp = g_path_input + (plen - (size_t)(max_chars - 1));
            snprintf(hx, sizeof hx, "%s_", disp);
        }
        else                      snprintf(hx, sizeof hx, "0x%s_", g_bp_hex);
        SDL_SetRenderDrawColor(g_ren, 10, 14, 20, 255);
        SDL_RenderFillRect(g_ren, &inp);
        SDL_SetRenderDrawColor(g_ren, 72, 92, 122, 255);
        SDL_RenderDrawRect(g_ren, &inp);
        draw_text(g_ren, inp.x + 6, inp.y + 6, hx, 1, (SDL_Color){250, 204, 21, 255});
        const char *hint = (g_hex_mode == 9) ? "Enter = Load | Ctrl+V = Paste | Esc = Cancel"
                                             : "Enter = Apply | Esc = Cancel";
        draw_text(g_ren, br.x + 10, br.y + 54, hint, 1, dim);
    }

    // Keybind capture modal for Pushbuttons or Serial Actions
    if (g_btn_bind_slot >= 0 || g_ser_bind_slot >= 0) {
        int bw = 320, bh = 58;
        SDL_Rect br = { (win_w - bw) / 2, GUI_MENUBAR_H + (win_h - GUI_MENUBAR_H - bh) / 2, bw, bh };
        SDL_SetRenderDrawColor(g_ren, 18, 24, 34, 252);
        SDL_RenderFillRect(g_ren, &br);
        SDL_SetRenderDrawColor(g_ren, 56, 189, 248, 255);
        SDL_RenderDrawRect(g_ren, &br);
        char bm[80];
        if (g_btn_bind_slot >= 0)
            snprintf(bm, sizeof bm, "Press any key for Button #%d", g_btn_bind_slot + 1);
        else
            snprintf(bm, sizeof bm, "Press key for Serial: %s", g_ser_binds[g_ser_bind_slot].name);
        draw_text(g_ren, br.x + 14, br.y + 14, bm, 1, (SDL_Color){250, 204, 21, 255});
        draw_text(g_ren, br.x + 14, br.y + 34, "(Esc = cancel)", 1, dim);
    }

    // Active dropdown menu
    if (g_open_menu >= 0 && g_open_menu < 6) {
        SDL_Rect dr;
        dropdown_rect(g_open_menu, &dr);
        if (dr.x + dr.w > win_w - 4) dr.x = win_w - dr.w - 4;
        if (dr.x < 4) dr.x = 4;

        SDL_SetRenderDrawColor(g_ren, 20, 25, 34, 248);
        SDL_RenderFillRect(g_ren, &dr);
        SDL_SetRenderDrawColor(g_ren, 64, 78, 100, 255);
        SDL_RenderDrawRect(g_ren, &dr);

        int cnt = 0;
        const MenuEntry *e = get_menu_entries(g_open_menu, &cnt);
        int y = dr.y + GUI_DROP_PAD;
        for (int i = 0; i < cnt; i++) {
            if (e[i].id == MI_SEP) {
                SDL_SetRenderDrawColor(g_ren, 52, 62, 80, 255);
                SDL_RenderDrawLine(g_ren, dr.x + 8, y + GUI_SEP_H / 2, dr.x + dr.w - 8, y + GUI_SEP_H / 2);
                y += GUI_SEP_H;
                continue;
            }
            bool hover = (g_mouse_x >= dr.x && g_mouse_x < dr.x + dr.w &&
                          g_mouse_y >= y && g_mouse_y < y + GUI_ITEM_H);
            if (hover) {
                SDL_Rect hi = { dr.x + 3, y, dr.w - 6, GUI_ITEM_H };
                SDL_SetRenderDrawColor(g_ren, 42, 86, 150, 255);
                SDL_RenderFillRect(g_ren, &hi);
            }
            char lbl[96];
            format_menu_label(e[i].id, lbl, sizeof lbl);
            draw_text(g_ren, dr.x + 10, y + 7, lbl, 1, fg);
            y += GUI_ITEM_H;
        }
    }

    // Help / About modal dialog
    if (g_modal >= 1 && g_modal <= 3) {
        SDL_Rect dimbg = { 0, GUI_MENUBAR_H, win_w, win_h - GUI_MENUBAR_H };
        SDL_SetRenderDrawColor(g_ren, 8, 11, 16, 185);
        SDL_RenderFillRect(g_ren, &dimbg);

        const char *m_title = (g_modal == 1) ? "Controls & Shortcuts"
                            : (g_modal == 2) ? "Firmware & Wiring Guide"
                                             : "About esp8266emu";
        static const char *LINES_CTRL[] = {
            "File & Emulation Shortcuts:",
            "  Ctrl+O       Open Firmware (.bin / .elf)",
            "  Ctrl+W       Close Firmware",
            "  F5 / Sh+F5   Hard Reset / Soft Reset",
            "  F6           Pause / Resume Emulation",
            "  F12          Save Screenshot (.png)",
            "  F9 / F8      Debugger / Mem Pixel Canvas",
            "  F10 / F2     Step Insn / Toggle BP @ PC",
            "  F1 / Ctrl+Q  Controls Help / Exit",
            "",
            "Guest UART0 & Menu Tips:",
            "  W A S D / Arrows / Enter -> UART0 RX",
            "  Drag & drop .bin or .elf onto window",
            "  L-click (+) / R-click (-) on < value >",
            NULL
        };
        static const char *LINES_WIRE[] = {
            "Firmware Loading:",
            "  .elf  Auto-packs ROM boot + IROM (0x10000)",
            "  .bin  Full image @ 0x00000, or overlay",
            "        bootloader @ 0x00000 + app @ 0x01000",
            "",
            "ST7735 TFT Module:",
            "  Hardware HSPI (MOSI=13, SCK=14) or custom",
            "  Bit-bang SPI pins; DC=5, CS=4 (default)",
            "",
            "SSD1306 OLED Module (Rev 1.5, 1..4-bit grey):",
            "  Buses: I2C, Hardware HSPI, or Bit-bang SPI",
            "  Sizes: 128x64, 128x32, 64x48 | 4 colors",
            NULL
        };
        static const char *LINES_ABOUT[] = {
            "esp8266emu - Interactive ESP8266 Emulator",
            "Open-source Xtensa LX106 + Display Suite",
            "",
            "Credits:",
            "  Upstream Core:  digitake/esp8266-emulator",
            "                  (CPU, ROM HLE, SoC & Net)",
            "  Project & Spec: Kouzerumatsukite",
            "                  (Minespclone, OLED grey,",
            "                   GUI & module design)",
            "  Co-developed:   Gemini (Google)",
            "                  (ST7735, SSD1306, Win32,",
            "                   ELF loader & SDL2 GUI)",
            "  Graphics/UI:    SDL2 (libsdl2)",
            NULL
        };
        const char **lines = (g_modal == 1) ? LINES_CTRL : (g_modal == 2) ? LINES_WIRE : LINES_ABOUT;
        int nlines = 0;
        while (lines[nlines]) nlines++;

        int mw = 340;
        int mh = 32 + nlines * 14 + 34;
        if (mw > win_w - 20) mw = win_w - 20;
        if (mh > win_h - GUI_MENUBAR_H - 16) mh = win_h - GUI_MENUBAR_H - 16;
        SDL_Rect mr = { (win_w - mw) / 2, GUI_MENUBAR_H + (win_h - GUI_MENUBAR_H - mh) / 2, mw, mh };

        SDL_SetRenderDrawColor(g_ren, 18, 24, 34, 252);
        SDL_RenderFillRect(g_ren, &mr);
        SDL_Rect hdr = { mr.x, mr.y, mr.w, 26 };
        SDL_SetRenderDrawColor(g_ren, 30, 58, 108, 255);
        SDL_RenderFillRect(g_ren, &hdr);
        SDL_SetRenderDrawColor(g_ren, 74, 120, 190, 255);
        SDL_RenderDrawRect(g_ren, &mr);

        draw_text(g_ren, mr.x + 10, mr.y + 9, m_title, 1, fg);
        int y = mr.y + 34;
        for (int i = 0; i < nlines && y < mr.y + mr.h - 28; i++) {
            SDL_Color lc = (lines[i][0] != ' ' && lines[i][0] != '\0') ? (SDL_Color){147, 197, 253, 255} : fg;
            draw_text(g_ren, mr.x + 12, y, lines[i], 1, lc);
            y += 14;
        }
        const char *hint = "Click anywhere or press Esc / Enter to close";
        draw_text(g_ren, mr.x + (mr.w - text_width(hint, 1)) / 2, mr.y + mr.h - 18, hint, 1, dim);
    }

    // Bottom toast notification
    if (g_toast[0] && wall_now_ns < g_toast_until_ns) {
        int tw = text_width(g_toast, 1) + 20;
        SDL_Rect tr = { (win_w - tw) / 2, win_h - 32, tw, 22 };
        SDL_SetRenderDrawColor(g_ren, 15, 23, 42, 225);
        SDL_RenderFillRect(g_ren, &tr);
        SDL_SetRenderDrawColor(g_ren, 56, 189, 248, 255);
        SDL_RenderDrawRect(g_ren, &tr);
        draw_text(g_ren, tr.x + 10, tr.y + 7, g_toast, 1, fg);
    }
}

static void gui_compose_frame(uint64_t wall_now_ns)
{
    static uint32_t st_tmp[TFT_MAX_W * TFT_MAX_H];
    static uint32_t ssd_tmp[128 * 64];

    if (g_mode == GUI_MODE_AUTO) {
        int want = resolve_layout(g_mode);
        if (want != g_active_layout) gui_rebuild_surface(want, true);
    }

    int st_w = 0, st_h = 0, ssd_w = 0, ssd_h = 0;
    for (int i = 0; i < g_fb_w * g_fb_h; i++) g_fb[i] = 0xFF141820u;

    if (g_active_layout == GUI_MODE_TFT) {
        soc_st7735_render_argb(st_tmp, &st_w, &st_h);
        for (int y = 0; y < st_h && y < g_fb_h; y++)
            memcpy(&g_fb[y * g_fb_w], &st_tmp[y * st_w], (size_t)st_w * sizeof(uint32_t));
    } else if (g_active_layout == GUI_MODE_OLED) {
        soc_ssd1306_render_argb(ssd_tmp, &ssd_w, &ssd_h);
        for (int y = 0; y < ssd_h && y < g_fb_h; y++)
            memcpy(&g_fb[y * g_fb_w], &ssd_tmp[y * ssd_w], (size_t)ssd_w * sizeof(uint32_t));
    } else {
        soc_st7735_render_argb(st_tmp, &st_w, &st_h);
        soc_ssd1306_render_argb(ssd_tmp, &ssd_w, &ssd_h);
        int st_y0 = (g_fb_h - st_h) / 2;
        for (int y = 0; y < st_h && (st_y0 + y) < g_fb_h; y++)
            memcpy(&g_fb[(st_y0 + y) * g_fb_w], &st_tmp[y * st_w], (size_t)st_w * sizeof(uint32_t));
        int ssd_x0 = st_w + GUI_GAP_PX;
        int ssd_y0 = (g_fb_h - ssd_h) / 2;
        for (int y = 0; y < ssd_h && (ssd_y0 + y) < g_fb_h; y++)
            memcpy(&g_fb[(ssd_y0 + y) * g_fb_w + ssd_x0], &ssd_tmp[y * ssd_w], (size_t)ssd_w * sizeof(uint32_t));
    }

    int win_w = 0, win_h = 0;
    SDL_GetRendererOutputSize(g_ren, &win_w, &win_h);
    if (win_w <= 0) win_w = g_fb_w * g_scale;
    if (win_h <= GUI_MENUBAR_H) win_h = g_fb_h * g_scale + GUI_MENUBAR_H;

    SDL_UpdateTexture(g_tex, NULL, g_fb, g_fb_w * (int)sizeof(uint32_t));
    SDL_SetRenderDrawColor(g_ren, 12, 14, 18, 255);
    SDL_RenderClear(g_ren);

    // Aspect-preserving display viewport below menu bar
    if (emu_is_loaded()) {
        int avail_w = win_w;
        int avail_h = win_h - GUI_MENUBAR_H;
        double sx = (double)avail_w / (double)g_fb_w;
        double sy = (double)avail_h / (double)g_fb_h;
        double sc = (sx < sy) ? sx : sy;
        int dst_w = (int)(g_fb_w * sc);
        int dst_h = (int)(g_fb_h * sc);
        SDL_Rect dst = { (avail_w - dst_w) / 2, GUI_MENUBAR_H + (avail_h - dst_h) / 2, dst_w, dst_h };
        SDL_RenderCopy(g_ren, g_tex, NULL, &dst);
    }

    gui_draw_menubar_and_overlays(win_w, win_h, wall_now_ns);
    SDL_RenderPresent(g_ren);
    g_tel_frames++;
}

int gui_poll_and_render(uint64_t wall_now_ns)
{
    if (!g_ready) return GUI_ACT_NONE;

    int action = GUI_ACT_NONE;
    if (g_last_poll_ns == 0 || wall_now_ns - g_last_poll_ns >= 8000000ull) {
        g_last_poll_ns = wall_now_ns;
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                action = GUI_ACT_QUIT;
            } else if (ev.type == SDL_DROPFILE) {
                if (ev.drop.file) {
                    char err[256];
                    if (emu_load_firmware(ev.drop.file, 0, false, err, sizeof err)) {
                        gui_toast("Loaded dropped firmware", wall_now_ns);
                        action = GUI_ACT_REBOOT_FIRMWARE;
                    } else {
                        gui_toast(err, wall_now_ns);
                    }
                    SDL_free(ev.drop.file);
                }
            } else if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                ser_release_all(wall_now_ns);
                g_la_panning = false;
                g_la_trig_sliding = false;
                if (g_mouse_capture) gui_set_mouse_capture(false, 0);
            } else if (ev.type == SDL_MOUSEMOTION) {
                if (g_mouse_capture) {
                    g_mouse_dx += ev.motion.xrel;
                    g_mouse_dy += ev.motion.yrel;
                    continue;
                }
                g_mouse_x = ev.motion.x;
                g_mouse_y = ev.motion.y;
                if (g_la_trig_sliding && g_la_trig_bar_rect.w > 0) {
                    float p = (float)(g_mouse_x - g_la_trig_bar_rect.x) / (float)g_la_trig_bar_rect.w;
                    if (p < 0.0f) p = 0.0f;
                    if (p > 1.0f) p = 1.0f;
                    g_la_trig_pos = p;
                    int tm = 0, tp = g_la_trig_pin; bool tr = false, ar = false; uint64_t tt = 0;
                    soc_la_get_trigger(&tm, &tp, &tr, &ar, &tt);
                    if (tr && tt != 0) la_apply_trig_align(tt, g_la_last_base_end);
                } else if (g_la_panning && g_la_wave_rect.w > 0) {
                    int dx = g_mouse_x - g_la_pan_x0;
                    uint64_t span_ticks = LA_SPANS_US[g_la_zoom_idx] * 160ull;
                    g_la_pan_ticks = g_la_pan_ticks0 - (int64_t)((double)dx * (double)span_ticks / (double)g_la_wave_rect.w);
                }
                if (g_open_menu >= 0 && g_mouse_y >= 0 && g_mouse_y < GUI_MENUBAR_H) {
                    for (int i = 0; i < 6; i++) {
                        if (g_mouse_x >= TOP_X[i] && g_mouse_x < TOP_X[i] + TOP_W[i]) {
                            g_open_menu = i;
                            break;
                        }
                    }
                }
            } else if (ev.type == SDL_MOUSEBUTTONUP && ev.button.button == SDL_BUTTON_LEFT) {
                g_la_panning = false;
                g_la_trig_sliding = false;
            } else if (ev.type == SDL_MOUSEBUTTONDOWN &&
                       (ev.button.button == SDL_BUTTON_LEFT || ev.button.button == SDL_BUTTON_RIGHT)) {
                if (g_mouse_capture) {
                    if (ev.button.button == SDL_BUTTON_LEFT)  gui_send_uart_str("$A:M\n");
                    if (ev.button.button == SDL_BUTTON_RIGHT) gui_send_uart_str("$A:P\n");
                    continue;
                }
                g_mouse_x = ev.button.x;
                g_mouse_y = ev.button.y;
                int dir = (ev.button.button == SDL_BUTTON_RIGHT) ? -1 : 1;

                if (g_modal != 0) {
                    g_modal = 0;
                    continue;
                }
                if (!emu_is_loaded() && g_open_menu < 0 && g_hex_mode == 0 && ev.button.button == SDL_BUTTON_LEFT &&
                    (!g_dbg_panel || !(g_mouse_x >= g_dbg_panel_rect.x && g_mouse_x < g_dbg_panel_rect.x + g_dbg_panel_rect.w &&
                                       g_mouse_y >= g_dbg_panel_rect.y && g_mouse_y < g_dbg_panel_rect.y + g_dbg_panel_rect.h))) {
                    if (g_idle_btn_open.w > 0 &&
                        g_mouse_x >= g_idle_btn_open.x && g_mouse_x < g_idle_btn_open.x + g_idle_btn_open.w &&
                        g_mouse_y >= g_idle_btn_open.y && g_mouse_y < g_idle_btn_open.y + g_idle_btn_open.h) {
                        action = handle_menu_click(MI_FILE_OPEN, 1, wall_now_ns);
                        continue;
                    }
                    if (g_idle_btn_path.w > 0 &&
                        g_mouse_x >= g_idle_btn_path.x && g_mouse_x < g_idle_btn_path.x + g_idle_btn_path.w &&
                        g_mouse_y >= g_idle_btn_path.y && g_mouse_y < g_idle_btn_path.y + g_idle_btn_path.h) {
                        g_hex_mode = 9;
                        g_path_input[0] = 0;
                        continue;
                    }
                }
                if (g_mouse_y >= 0 && g_mouse_y < GUI_MENUBAR_H) {
                    int hit = -1;
                    for (int i = 0; i < 6; i++) {
                        if (g_mouse_x >= TOP_X[i] && g_mouse_x < TOP_X[i] + TOP_W[i]) { hit = i; break; }
                    }
                    g_open_menu = (hit == g_open_menu) ? -1 : hit;
                } else if (g_open_menu >= 0) {
                    SDL_Rect dr;
                    dropdown_rect(g_open_menu, &dr);
                    int win_w = 0, win_h = 0;
                    SDL_GetRendererOutputSize(g_ren, &win_w, &win_h);
                    if (dr.x + dr.w > win_w - 4) dr.x = win_w - dr.w - 4;
                    if (dr.x < 4) dr.x = 4;

                    if (g_mouse_x >= dr.x && g_mouse_x < dr.x + dr.w &&
                        g_mouse_y >= dr.y && g_mouse_y < dr.y + dr.h) {
                        int cnt = 0;
                        const MenuEntry *e = get_menu_entries(g_open_menu, &cnt);
                        int y = dr.y + GUI_DROP_PAD;
                        for (int i = 0; i < cnt; i++) {
                            int ih = (e[i].id == MI_SEP) ? GUI_SEP_H : GUI_ITEM_H;
                            if (g_mouse_y >= y && g_mouse_y < y + ih && e[i].id != MI_SEP) {
                                int a = handle_menu_click(e[i].id, dir, wall_now_ns);
                                if (a != GUI_ACT_NONE) action = a;
                                if (!e[i].keep_open) g_open_menu = -1;
                                break;
                            }
                            y += ih;
                        }
                    } else {
                        g_open_menu = -1;
                    }
                } else if (g_dbg_panel) {
                    bool hit_dbg = false;
                    // Dropdown menus inside Memory / MemMap tabs have top priority
                    if (g_dbg_tab == 2 && g_mem_dd_open) {
                        if (g_mouse_x >= g_mem_dd_rect.x && g_mouse_x < g_mem_dd_rect.x + g_mem_dd_rect.w &&
                            g_mouse_y >= g_mem_dd_rect.y && g_mouse_y < g_mem_dd_rect.y + g_mem_dd_rect.h) {
                            int idx = (g_mouse_y - g_mem_dd_rect.y - 3) / 16;
                            if (idx >= 0 && idx < MEM_PRESET_COUNT) {
                                if (MEM_PRESETS[idx].mode == 1) g_mem_addr = C.a[1] & ~0xFu;
                                else if (MEM_PRESETS[idx].mode == 2) g_mem_addr = C.pc & ~0xFu;
                                else if (MEM_PRESETS[idx].mode == 3) { g_hex_mode = 3; g_bp_hex[0] = 0; }
                                else g_mem_addr = MEM_PRESETS[idx].addr;
                            }
                        }
                        g_mem_dd_open = false;
                        hit_dbg = true;
                    } else if (g_dbg_tab == 4 && g_map_dd_open) {
                        if (g_mouse_x >= g_map_dd_rect.x && g_mouse_x < g_map_dd_rect.x + g_map_dd_rect.w &&
                            g_mouse_y >= g_map_dd_rect.y && g_mouse_y < g_map_dd_rect.y + g_map_dd_rect.h) {
                            int idx = (g_mouse_y - g_map_dd_rect.y - 3) / 16;
                            if (idx >= 0 && idx < MEM_PRESET_COUNT) {
                                if (MEM_PRESETS[idx].mode == 3) {
                                    g_hex_mode = 4; g_bp_hex[0] = 0;
                                } else {
                                    g_map_preset = idx;
                                    if (MEM_PRESETS[idx].mode == 0) g_map_addr = MEM_PRESETS[idx].addr;
                                    map_sync_watcher();
                                }
                            }
                        }
                        g_map_dd_open = false;
                        hit_dbg = true;
                    } else if (g_dbg_tab == 6 && g_la_rate_dd_open) {
                        if (g_mouse_x >= g_la_rate_dd_rect.x && g_mouse_x < g_la_rate_dd_rect.x + g_la_rate_dd_rect.w &&
                            g_mouse_y >= g_la_rate_dd_rect.y && g_mouse_y < g_la_rate_dd_rect.y + g_la_rate_dd_rect.h) {
                            int idx = (g_mouse_y - g_la_rate_dd_rect.y - 3) / 13;
                            if (idx >= 0 && idx < LA_RATE_COUNT) {
                                g_la_rate_idx = idx;
                                soc_la_set_div(LA_RATE_DIVS[idx]);
                                char m[64];
                                snprintf(m, sizeof m, "Capture rate: %s (/%u)", LA_RATE_LBL[idx], LA_RATE_DIVS[idx]);
                                gui_toast(m, wall_now_ns);
                            }
                        }
                        g_la_rate_dd_open = false;
                        hit_dbg = true;
                    } else if (g_dbg_tab == 6 && g_la_exp_dd_open) {
                        if (g_mouse_x >= g_la_exp_dd_rect.x && g_mouse_x < g_la_exp_dd_rect.x + g_la_exp_dd_rect.w &&
                            g_mouse_y >= g_la_exp_dd_rect.y && g_mouse_y < g_la_exp_dd_rect.y + g_la_exp_dd_rect.h) {
                            int idx = (g_mouse_y - g_la_exp_dd_rect.y - 3) / 15;
                            const char *cn[LA_CHANNELS];
                            for (int c = 0; c < LA_CHANNELS; c++) cn[c] = g_la_names[c];
                            char epath[512];
                            if (idx == 0) {
                                if (gui_pick_file(true, "Export Logic Capture (.vcd)", "VCD Waveform (*.vcd)", "*.vcd", epath, sizeof epath)) {
                                    if (soc_la_save_vcd(epath, g_la_pins, cn)) gui_toast("Exported VCD capture", wall_now_ns);
                                    else gui_toast("VCD export failed (no samples?)", wall_now_ns);
                                }
                            } else if (idx == 1) {
                                if (gui_pick_file(true, "Export CSV with Timestamp (.csv)", "CSV File (*.csv)", "*.csv", epath, sizeof epath)) {
                                    if (soc_la_save_csv(epath, g_la_pins, cn, true)) gui_toast("Exported CSV (with timestamp)", wall_now_ns);
                                    else gui_toast("CSV export failed (no samples?)", wall_now_ns);
                                }
                            } else if (idx == 2) {
                                if (gui_pick_file(true, "Export CSV no Timestamp (.csv)", "CSV File (*.csv)", "*.csv", epath, sizeof epath)) {
                                    if (soc_la_save_csv(epath, g_la_pins, cn, false)) gui_toast("Exported CSV (no timestamp)", wall_now_ns);
                                    else gui_toast("CSV export failed (no samples?)", wall_now_ns);
                                }
                            } else if (idx == 3) {
                                if (gui_pick_file(true, "Export RAW 8-bit Capture (.bin)", "RAW Binary (*.bin)", "*.bin", epath, sizeof epath)) {
                                    if (soc_la_save_raw(epath, g_la_pins)) gui_toast("Exported RAW 8-bit capture", wall_now_ns);
                                    else gui_toast("RAW export failed (no samples?)", wall_now_ns);
                                }
                            }
                        }
                        g_la_exp_dd_open = false;
                        hit_dbg = true;
                    } else if (g_dbg_tab == 6 && g_la_ch_dd_open) {
                        if (g_mouse_x >= g_la_ch_dd_rect.x && g_mouse_x < g_la_ch_dd_rect.x + g_la_ch_dd_rect.w &&
                            g_mouse_y >= g_la_ch_dd_rect.y && g_mouse_y < g_la_ch_dd_rect.y + g_la_ch_dd_rect.h) {
                            int idx = (g_mouse_y - g_la_ch_dd_rect.y - 3) / 15;
                            if (idx >= 0 && idx < LA_CHANNELS) {
                                g_la_hidden[idx] = !g_la_hidden[idx];
                            } else if (idx == LA_CHANNELS) {
                                for (int c = 0; c < LA_CHANNELS; c++) g_la_hidden[c] = false;
                                g_la_ch_dd_open = false;
                            g_la_cap_dd_open = false;
                            }
                        } else {
                            g_la_ch_dd_open = false;
                        }
                        hit_dbg = true;
                    } else if (g_dbg_tab == 6 && g_la_cap_dd_open) {
                        if (g_mouse_x >= g_la_cap_dd_rect.x && g_mouse_x < g_la_cap_dd_rect.x + g_la_cap_dd_rect.w &&
                            g_mouse_y >= g_la_cap_dd_rect.y && g_mouse_y < g_la_cap_dd_rect.y + g_la_cap_dd_rect.h) {
                            int idx = (g_mouse_y - g_la_cap_dd_rect.y - 3) / 15;
                            if (idx >= 0 && idx < LA_CAP_COUNT) {
                                g_la_cap_idx = idx;
                                soc_la_set_cap(LA_CAPS[idx].edges, LA_CAPS[idx].dur_us);
                                char m[64];
                                snprintf(m, sizeof m, "Buffer cap: %s", LA_CAPS[idx].menu);
                                gui_toast(m, wall_now_ns);
                            }
                        }
                        g_la_cap_dd_open = false;
                        hit_dbg = true;
                    }
                    // Toolbar buttons
                    for (int i = 0; !hit_dbg && i < 6; i++) {
                        SDL_Rect br = g_dbg_btns[i];
                        if (g_mouse_x >= br.x && g_mouse_x < br.x + br.w &&
                            g_mouse_y >= br.y && g_mouse_y < br.y + br.h) {
                            MenuItemId map[6] = { MI_DBG_STEP1, MI_DBG_STEP10, MI_DBG_PAUSE, MI_DBG_BP_PC, MI_DBG_BP_HEX, MI_DBG_BP_CLR };
                            int a = handle_menu_click(map[i], 1, wall_now_ns);
                            if (a != GUI_ACT_NONE) action = a;
                            hit_dbg = true;
                        }
                    }
                    // Tabs
                    for (int i = 0; !hit_dbg && i < 9; i++) {
                        SDL_Rect tr = g_dbg_tab_rects[i];
                        if (g_mouse_x >= tr.x && g_mouse_x < tr.x + tr.w &&
                            g_mouse_y >= tr.y && g_mouse_y < tr.y + tr.h) {
                            g_dbg_tab = i;
                            g_mem_dd_open = false;
                            g_map_dd_open = false;
                            g_la_rate_dd_open = false;
                            g_la_exp_dd_open = false;
                            g_la_ch_dd_open = false;
                            map_sync_watcher();
                            hit_dbg = true;
                        }
                    }
                    // Region dropdown buttons
                    if (!hit_dbg && g_dbg_tab == 2 &&
                        g_mouse_x >= g_mem_dd_btn.x && g_mouse_x < g_mem_dd_btn.x + g_mem_dd_btn.w &&
                        g_mouse_y >= g_mem_dd_btn.y && g_mouse_y < g_mem_dd_btn.y + g_mem_dd_btn.h) {
                        g_mem_dd_open = !g_mem_dd_open;
                        hit_dbg = true;
                    }
                    if (!hit_dbg && g_dbg_tab == 4 &&
                        g_mouse_x >= g_map_dd_btn.x && g_mouse_x < g_map_dd_btn.x + g_map_dd_btn.w &&
                        g_mouse_y >= g_map_dd_btn.y && g_mouse_y < g_map_dd_btn.y + g_map_dd_btn.h) {
                        g_map_dd_open = !g_map_dd_open;
                        hit_dbg = true;
                    }
                    // Sub-toolbar buttons
                    for (int i = 0; !hit_dbg && i < g_dbg_sub_cnt; i++) {
                        SDL_Rect sr = g_dbg_sub_btns[i];
                        if (g_mouse_x >= sr.x && g_mouse_x < sr.x + sr.w &&
                            g_mouse_y >= sr.y && g_mouse_y < sr.y + sr.h) {
                            int id = g_dbg_sub_ids[i];
                            uint32_t csz = 8192u; map_dims(NULL, NULL, &csz);
                            if (id == 101) { g_dis_follow = false; g_dis_base -= 16u; }
                            else if (id == 102) { g_dis_follow = false; g_dis_base += 16u; }
                            else if (id == 103) { g_dis_follow = !g_dis_follow; if (g_dis_follow) g_dis_base = C.pc; }
                            else if (id == 104) { g_hex_mode = 2; g_bp_hex[0] = 0; }
                            else if (id == 201) { g_stack_off -= 0x20; }
                            else if (id == 202) { g_stack_off += 0x20; }
                            else if (id == 203) { g_stack_off = 0; }
                            else if (id == 301) { g_mem_addr -= 0x100u; }
                            else if (id == 302) { g_mem_addr += 0x100u; }
                            else if (id == 303) { g_hex_mode = 3; g_bp_hex[0] = 0; }
                            else if (id == 304) { g_edit_addr = g_mem_addr; emu_peek_byte(g_edit_addr, &g_edit_old); g_hex_mode = 5; snprintf(g_bp_hex, sizeof g_bp_hex, "%02X", g_edit_old); }
                            else if (id == 501) {
                                if (g_prof_mode == 1) { ic_prof_set_active(!ic_prof_is_active()); gui_toast(ic_prof_is_active() ? "iCache profiler started" : "iCache profiler stopped", wall_now_ns); }
                                else { emu_prof_set_active(!emu_prof_is_active()); gui_toast(emu_prof_is_active() ? "CPU profiler started" : "CPU profiler stopped", wall_now_ns); }
                            }
                            else if (id == 502) {
                                if (g_prof_mode == 1) { ic_prof_reset(); gui_toast("iCache profiler cleared", wall_now_ns); }
                                else { emu_prof_reset(); gui_toast("CPU profiler cleared", wall_now_ns); }
                            }
                            else if (id == 503) { handle_menu_click(MI_DBG_LOAD_MAP, 1, wall_now_ns); }
                            else if (id == 504) { g_prof_mode ^= 1; gui_toast(g_prof_mode ? "Profiler: iCache (hit/miss)" : "Profiler: CPU hotspots", wall_now_ns); }
                            else if (id == 505) { g_prof_unit ^= 1; }
                            else if (id == 401) { g_map_preset = 8; g_map_addr -= csz / 2u; map_sync_watcher(); }
                            else if (id == 402) { g_map_preset = 8; g_map_addr += csz / 2u; map_sync_watcher(); }
                            else if (id == 403) { g_map_size_idx = (g_map_size_idx + 1) % 3; map_sync_watcher(); }
                            else if (id == 404) { map_clear_heat(); gui_toast("Heatmap cleared", wall_now_ns); }
                            else if (id == 601) { soc_la_set_enabled(!soc_la_is_enabled()); gui_toast(soc_la_is_enabled() ? "Logic Analyzer RUN" : "Logic Analyzer HOLD", wall_now_ns); }
                            else if (id == 602) { soc_la_arm(); g_la_pan_ticks = 0; g_la_last_trig_tick = 0; gui_toast("Logic Analyzer armed & cleared", wall_now_ns); }
                            else if (id == 603) {
                                int tm = 0, tp = g_la_trig_pin; soc_la_get_trigger(&tm, &tp, NULL, NULL, NULL);
                                tm = (tm + dir + 4) % 4;
                                soc_la_set_trigger(tm, g_la_trig_pin);
                            }
                            else if (id == 604) {
                                int tm = 0, tp = g_la_trig_pin; soc_la_get_trigger(&tm, &tp, NULL, NULL, NULL);
                                g_la_trig_pin = wrap_pin(g_la_trig_pin, dir, false);
                                soc_la_set_trigger(tm, g_la_trig_pin);
                            }
                            else if (id == 605) { g_la_exp_dd_open = !g_la_exp_dd_open; g_la_rate_dd_open = false; g_la_ch_dd_open = false; g_la_cap_dd_open = false; }
                            else if (id == 606) { g_la_rate_dd_open = !g_la_rate_dd_open; g_la_exp_dd_open = false; g_la_ch_dd_open = false; g_la_cap_dd_open = false; }
                            else if (id == 607) { if (g_la_zoom_idx < LA_ZOOM_COUNT - 1) g_la_zoom_idx++; }
                            else if (id == 608) { if (g_la_zoom_idx > 0) g_la_zoom_idx--; }
                            else if (id == 609) {
                                int tm = 0, tp = g_la_trig_pin; bool tr = false, ar = false; uint64_t tt = 0;
                                soc_la_get_trigger(&tm, &tp, &tr, &ar, &tt);
                                uint64_t now_tk = 0;
                                int ns = soc_la_snapshot(g_la_snap, 4096, &now_tk);
                                uint64_t b_end = (soc_la_is_enabled() || ns == 0) ? now_tk : g_la_snap[ns - 1].tick;
                                if (ns > 0 && b_end < g_la_snap[ns - 1].tick) b_end = g_la_snap[ns - 1].tick;
                                if (tr && tt != 0) {
                                    la_apply_trig_align(tt, b_end);
                                    char m[64];
                                    snprintf(m, sizeof m, "Aligned trigger to %d%%", (int)(g_la_trig_pos * 100.0f + 0.5f));
                                    gui_toast(m, wall_now_ns);
                                } else {
                                    g_la_pan_ticks = 0;
                                    gui_toast("Aligned window to live edge", wall_now_ns);
                                }
                            }
                            else if (id == 610) { g_la_ch_dd_open = !g_la_ch_dd_open; g_la_rate_dd_open = false; g_la_exp_dd_open = false; g_la_cap_dd_open = false; }
                            else if (id == 611) { soc_la_clear(); g_la_pan_ticks = 0; g_la_last_trig_tick = 0; gui_toast("Logic Analyzer buffer cleared", wall_now_ns); }
                            else if (id == 612) { g_la_cap_dd_open = !g_la_cap_dd_open; g_la_rate_dd_open = false; g_la_exp_dd_open = false; g_la_ch_dd_open = false; }
                            else if (id == 701) { for (int p = 0; p <= 16; p++) soc_set_input(p, -1); gui_toast("Released all driven GPIOs", wall_now_ns); }
                            else if (id == 702) { int a = handle_menu_click(MI_EMU_SOFT_RESET, 1, wall_now_ns); if (a != GUI_ACT_NONE) action = a; }
                            else if (id == 703) { int a = handle_menu_click(MI_EMU_HARD_RESET, 1, wall_now_ns); if (a != GUI_ACT_NONE) action = a; }
                            else if (id == 801) { g_hex_mode = 8; g_bp_hex[0] = 0; }
                            else if (id == 802) { g_con_follow = !g_con_follow; }
                            else if (id == 803) { emu_console_clear(); g_con_scroll = 0; gui_toast("Serial console cleared", wall_now_ns); }
                            hit_dbg = true;
                        }
                    }
                    // Click pixel on MemMap -> jump Memory Hex viewer to that address
                    if (!hit_dbg && g_dbg_tab == 4 &&
                        g_mouse_x >= g_map_canvas_rect.x && g_mouse_x < g_map_canvas_rect.x + g_map_canvas_rect.w &&
                        g_mouse_y >= g_map_canvas_rect.y && g_mouse_y < g_map_canvas_rect.y + g_map_canvas_rect.h) {
                        int cw = 128, ch = 64; map_dims(&cw, &ch, NULL);
                        int sc = g_map_canvas_rect.w / cw;
                        if (sc < 1) sc = 1;
                        int bx_i = (g_mouse_x - g_map_canvas_rect.x) / sc;
                        int by_i = (g_mouse_y - g_map_canvas_rect.y) / sc;
                        uint32_t target = g_map_addr + (uint32_t)(by_i * cw + bx_i);
                        g_mem_addr = target & ~7u;
                        g_dbg_tab = 2;
                        map_sync_watcher();
                        char m[64]; snprintf(m, sizeof m, "Hex @ 0x%08X", target);
                        gui_toast(m, wall_now_ns);
                        hit_dbg = true;
                    }
                    // Click byte cell in Memory tab -> live byte editor
                    if (!hit_dbg && g_dbg_tab == 2 && g_mem_grid_rows > 0 &&
                        g_mouse_y >= g_mem_grid_y - 1 && g_mouse_y < g_mem_grid_y + g_mem_grid_rows * 11) {
                        int r = (g_mouse_y - g_mem_grid_y + 1) / 11;
                        for (int c = 0; c < 8; c++) {
                            int bx_c = g_mem_grid_x + (c * 3 + (c >= 4 ? 1 : 0)) * 6;
                            if (g_mouse_x >= bx_c - 1 && g_mouse_x < bx_c + 13) {
                                g_edit_addr = g_mem_addr + (uint32_t)(r * 8 + c);
                                emu_peek_byte(g_edit_addr, &g_edit_old);
                                g_hex_mode = 5;
                                g_bp_hex[0] = 0;
                                hit_dbg = true;
                                break;
                            }
                        }
                    }
                    // Click channel controls, slide trigger rail, or pan waveform in Logic Analyzer tab
                    if (!hit_dbg && g_dbg_tab == 6) {
                        for (int c = 0; c < LA_CHANNELS; c++) {
                            if (g_la_hidden[c]) continue;
                            SDL_Rect cr = g_la_col_rects[c];
                            if (cr.w > 0 && g_mouse_x >= cr.x && g_mouse_x < cr.x + cr.w && g_mouse_y >= cr.y && g_mouse_y < cr.y + cr.h) {
                                g_la_col_idx[c] = (g_la_col_idx[c] + dir + LA_PALETTE_COUNT) % LA_PALETTE_COUNT;
                                hit_dbg = true;
                                break;
                            }
                            SDL_Rect hr = g_la_hide_rects[c];
                            if (hr.w > 0 && g_mouse_x >= hr.x && g_mouse_x < hr.x + hr.w && g_mouse_y >= hr.y && g_mouse_y < hr.y + hr.h) {
                                g_la_hidden[c] = true;
                                char m[64];
                                snprintf(m, sizeof m, "Hidden %s (click Ch v to show)", g_la_names[c]);
                                gui_toast(m, wall_now_ns);
                                hit_dbg = true;
                                break;
                            }
                            SDL_Rect nr = g_la_name_rects[c];
                            if (nr.w > 0 && g_mouse_x >= nr.x && g_mouse_x < nr.x + nr.w && g_mouse_y >= nr.y && g_mouse_y < nr.y + nr.h) {
                                g_la_edit_ch = c;
                                g_hex_mode = 7;
                                snprintf(g_bp_hex, sizeof g_bp_hex, "%.12s", g_la_names[c]);
                                hit_dbg = true;
                                break;
                            }
                            SDL_Rect pr = g_la_pin_rects[c];
                            if (pr.w > 0 && g_mouse_x >= pr.x && g_mouse_x < pr.x + pr.w && g_mouse_y >= pr.y && g_mouse_y < pr.y + pr.h) {
                                g_la_pins[c] = wrap_pin(g_la_pins[c], dir, false);
                                hit_dbg = true;
                                break;
                            }
                        }
                        if (!hit_dbg && ev.button.button == SDL_BUTTON_LEFT &&
                            g_mouse_x >= g_la_trig_bar_rect.x && g_mouse_x < g_la_trig_bar_rect.x + g_la_trig_bar_rect.w &&
                            g_mouse_y >= g_la_trig_bar_rect.y && g_mouse_y < g_la_trig_bar_rect.y + g_la_trig_bar_rect.h) {
                            g_la_trig_sliding = true;
                            float p = (float)(g_mouse_x - g_la_trig_bar_rect.x) / (float)g_la_trig_bar_rect.w;
                            if (p < 0.0f) p = 0.0f;
                            if (p > 1.0f) p = 1.0f;
                            g_la_trig_pos = p;
                            int tm = 0, tp = g_la_trig_pin; bool tr = false, ar = false; uint64_t tt = 0;
                            soc_la_get_trigger(&tm, &tp, &tr, &ar, &tt);
                            if (tr && tt != 0) la_apply_trig_align(tt, g_la_last_base_end);
                            hit_dbg = true;
                        }
                        if (!hit_dbg && ev.button.button == SDL_BUTTON_LEFT &&
                            g_mouse_x >= g_la_wave_rect.x && g_mouse_x < g_la_wave_rect.x + g_la_wave_rect.w &&
                            g_mouse_y >= g_la_wave_rect.y && g_mouse_y < g_la_wave_rect.y + g_la_wave_rect.h) {
                            g_la_panning = true;
                            g_la_pan_x0 = g_mouse_x;
                            g_la_pan_ticks0 = g_la_pan_ticks;
                            hit_dbg = true;
                        }
                    }
                    // Click GPIO pad in Board tab -> cycle external drive: Release -> LOW -> HIGH -> Release
                    if (!hit_dbg && g_dbg_tab == 7) {
                        for (int p = 0; p <= 16; p++) {
                            if (p >= 6 && p <= 11) continue;
                            SDL_Rect pr = g_brd_pin_rects[p];
                            if (g_mouse_x >= pr.x && g_mouse_x < pr.x + pr.w && g_mouse_y >= pr.y && g_mouse_y < pr.y + pr.h) {
                                int cur = soc_get_input(p);
                                int nxt = (cur < 0) ? 0 : (cur == 0) ? 1 : -1;
                                soc_set_input(p, nxt);
                                char m[64];
                                snprintf(m, sizeof m, "GPIO%d -> %s", p, nxt < 0 ? "Released" : nxt ? "Driven HIGH" : "Driven LOW");
                                gui_toast(m, wall_now_ns);
                                hit_dbg = true;
                                break;
                            }
                        }
                    
                        if (!hit_dbg && soc_pcf8574_is_enabled()) {
                            for (int p = 0; p < 8; p++) {
                                SDL_Rect pr = g_pcf_pin_rects[p];
                                if (pr.w > 0 && g_mouse_x >= pr.x && g_mouse_x < pr.x + pr.w && g_mouse_y >= pr.y && g_mouse_y < pr.y + pr.h) {
                                    int cur = soc_pcf8574_get_input(p);
                                    int nxt = (cur == 0) ? -1 : 0;
                                    soc_pcf8574_set_input(p, nxt);
                                    char m[64];
                                    snprintf(m, sizeof m, "PCF8574 P%d -> %s", p, nxt == 0 ? "Pulled LOW" : "Released");
                                    gui_toast(m, wall_now_ns);
                                    hit_dbg = true;
                                    break;
                                }
                            }
                        }
                    }
                    // Click hotspot row in Profiler tab -> jump Disasm to symbol
                    if (!hit_dbg && g_dbg_tab == 5 &&
                        g_mouse_x >= g_dbg_panel_rect.x && g_mouse_x < g_dbg_panel_rect.x + g_dbg_panel_rect.w) {
                        for (int i = 0; i < g_prof_row_cnt; i++) {
                            if (g_mouse_y >= g_prof_row_y[i] - 1 && g_mouse_y < g_prof_row_y[i] + 11) {
                                g_dis_follow = false;
                                g_dis_base = g_prof_row_addr[i];
                                g_dbg_tab = 0;
                                char m[64]; snprintf(m, sizeof m, "Disasm @ 0x%08X", g_dis_base);
                                gui_toast(m, wall_now_ns);
                                hit_dbg = true;
                                break;
                            }
                        }
                    }
                    // Click disassembly line -> toggle BP
                    if (!hit_dbg && g_dbg_tab == 0 &&
                        g_mouse_x >= g_dbg_panel_rect.x && g_mouse_x < g_dbg_panel_rect.x + g_dbg_panel_rect.w) {
                        for (int i = 0; i < g_dbg_line_cnt; i++) {
                            if (g_mouse_y >= g_dbg_line_y[i] - 1 && g_mouse_y < g_dbg_line_y[i] + 10) {
                                bool added = emu_dbg_bp_toggle(g_dbg_line_addr[i]);
                                char m[64];
                                snprintf(m, sizeof m, "%s BP @ 0x%08X", added ? "Added" : "Removed", g_dbg_line_addr[i]);
                                gui_toast(m, wall_now_ns);
                                break;
                            }
                        }
                    }
                }
            } else if (ev.type == SDL_MOUSEWHEEL && g_mouse_capture) {
                if (ev.wheel.y != 0) {
                    g_hotbar_slot = ((g_hotbar_slot - 1 + (ev.wheel.y > 0 ? -1 : 1) + 5) % 5) + 1;
                    char pkt[16];
                    snprintf(pkt, sizeof pkt, "$B:%d\n", g_hotbar_slot);
                    gui_send_uart_str(pkt);
                }
            } else if (ev.type == SDL_MOUSEWHEEL && g_dbg_panel) {
                int dy = ev.wheel.y;
                if (g_dbg_tab == 0) { g_dis_follow = false; g_dis_base -= (uint32_t)(dy * 12); }
                else if (g_dbg_tab == 1) { g_stack_off -= dy * 0x10; }
                else if (g_dbg_tab == 2) { g_mem_addr -= (uint32_t)(dy * 0x40); }
                else if (g_dbg_tab == 4) {
                    uint32_t csz = 8192u; map_dims(NULL, NULL, &csz);
                    g_map_preset = 8;
                    g_map_addr -= (uint32_t)(dy * (int)(csz / 4u));
                    map_sync_watcher();
                } else if (g_dbg_tab == 6) {
                    if (dy > 0 && g_la_zoom_idx > 0) g_la_zoom_idx--;
                    else if (dy < 0 && g_la_zoom_idx < LA_ZOOM_COUNT - 1) g_la_zoom_idx++;
                } else if (g_dbg_tab == 8) {
                    g_con_follow = false;
                    g_con_scroll -= dy * 3;
                }
            } else if (ev.type == SDL_TEXTINPUT && g_hex_mode != 0) {
                for (const char *p = ev.text.text; *p; p++) {
                    size_t l = strlen(g_bp_hex);
                    if (g_hex_mode == 6) {
                        if ((isdigit((unsigned char)*p) || (*p == '.' && !strchr(g_bp_hex, '.'))) && l < 10) {
                            g_bp_hex[l] = *p;
                            g_bp_hex[l + 1] = 0;
                        }
                    } else if (g_hex_mode == 7) {
                        unsigned char ch = (unsigned char)*p;
                        if ((isalnum(ch) || ch == '_' || ch == '-' || ch == '.' || ch == '/') && l < 12) {
                            g_bp_hex[l] = (char)ch;
                            g_bp_hex[l + 1] = 0;
                        }
                    } else if (g_hex_mode == 8) {
                        unsigned char ch = (unsigned char)*p;
                        if (ch >= 0x20 && ch < 0x7F && l < 60) {
                            g_bp_hex[l] = (char)ch;
                            g_bp_hex[l + 1] = 0;
                        }
                    } else if (g_hex_mode == 9) {
                        unsigned char ch = (unsigned char)*p;
                        size_t pl = strlen(g_path_input);
                        if (ch >= 0x20 && ch < 0x7F && pl + 1 < sizeof(g_path_input)) {
                            g_path_input[pl] = (char)ch;
                            g_path_input[pl + 1] = 0;
                        }
                    } else if (isxdigit((unsigned char)*p) && l < (size_t)(g_hex_mode == 5 ? 2 : 8)) {
                        g_bp_hex[l] = (char)toupper((unsigned char)*p);
                        g_bp_hex[l + 1] = 0;
                    }
                }
            } else if (ev.type == SDL_TEXTINPUT && g_ser_kb_mode == SER_KB_ASCII && g_btn_bind_slot < 0 && g_ser_bind_slot < 0 && g_open_menu < 0 && g_modal == 0 && emu_is_loaded()) {
                for (const char *p = ev.text.text; *p; p++) {
                    unsigned char c = (unsigned char)*p;
                    if (c >= 0x20 && c < 0x7F && c != '[' && c != ']' && !btn_key_is_bound((SDL_Keycode)tolower(c))) gui_send_uart_byte(c);
                }
            } else if (ev.type == SDL_KEYUP) {
                SDL_Keycode sym = ev.key.keysym.sym;
                for (int i = 0; i < MAX_BUTTONS; i++) {
                    if (g_btns[i].enabled && g_btns[i].key == sym && g_btns[i].pressed) {
                        g_btns[i].pressed = false;
                        btn_sync_gpio(i);
                    }
                }
                if (g_ser_kb_mode == SER_KB_MINESPCLONE && emu_is_loaded()) {
                    bool chg = false;
                    for (int i = 0; i < SER_ACTION_COUNT; i++) {
                        if (g_ser_binds[i].mask_bit >= 0 && g_ser_binds[i].key == sym && g_ser_binds[i].down) {
                            g_ser_binds[i].down = false;
                            chg = true;
                        }
                    }
                    if (chg) ser_send_mask(ser_compute_mask(), wall_now_ns);
                }
            } else if (ev.type == SDL_KEYDOWN) {
                SDL_Keycode sym = ev.key.keysym.sym;
                SDL_Keymod  mod = (SDL_Keymod)ev.key.keysym.mod;
                if (g_btn_bind_slot >= 0) {
                    if (sym != SDLK_ESCAPE) {
                        g_btns[g_btn_bind_slot].key = sym;
                        char bm[64];
                        snprintf(bm, sizeof bm, "Button #%d bound to %s", g_btn_bind_slot + 1, SDL_GetKeyName(sym));
                        gui_toast(bm, wall_now_ns);
                    }
                    g_btn_bind_slot = -1;
                    continue;
                }
                if (g_ser_bind_slot >= 0) {
                    if (sym != SDLK_ESCAPE) {
                        g_ser_binds[g_ser_bind_slot].key = sym;
                        char bm[80];
                        snprintf(bm, sizeof bm, "Serial '%s' bound to %s", g_ser_binds[g_ser_bind_slot].name, SDL_GetKeyName(sym));
                        gui_toast(bm, wall_now_ns);
                    }
                    g_ser_bind_slot = -1;
                    continue;
                }
                if (sym == SDLK_F4 && g_hex_mode == 0) {
                    gui_set_mouse_capture(!g_mouse_capture, wall_now_ns);
                    continue;
                }
                if (sym == SDLK_ESCAPE && g_mouse_capture) {
                    gui_set_mouse_capture(false, wall_now_ns);
                    continue;
                }
                if (g_hex_mode == 0 && g_open_menu < 0 && g_modal == 0) {
                    bool handled_btn = false;
                    for (int i = 0; i < MAX_BUTTONS; i++) {
                        if (g_btns[i].enabled && g_btns[i].key == sym) {
                            if (!g_btns[i].pressed) {
                                g_btns[i].pressed = true;
                                btn_sync_gpio(i);
                            }
                            handled_btn = true;
                        }
                    }
                    if (handled_btn) continue;
                }
                if ((mod & KMOD_CTRL) && sym == SDLK_q) {
                    action = GUI_ACT_QUIT;
                } else if ((mod & KMOD_CTRL) && sym == SDLK_o) {
                    g_open_menu = -1;
                    action = handle_menu_click(MI_FILE_OPEN, 1, wall_now_ns);
                } else if ((mod & KMOD_CTRL) && sym == SDLK_w) {
                    g_open_menu = -1;
                    action = handle_menu_click(MI_FILE_CLOSE, 1, wall_now_ns);
                } else if (sym == SDLK_F5) {
                    action = (mod & KMOD_SHIFT) ? GUI_ACT_RESET : GUI_ACT_HARD_RESET;
                } else if (sym == SDLK_F6) {
                    handle_menu_click(MI_EMU_PAUSE, 1, wall_now_ns);
                } else if (sym == SDLK_LEFTBRACKET && g_hex_mode == 0 && g_open_menu < 0 && g_modal == 0) {
                    dbg_speed_step(-1, wall_now_ns);
                } else if (sym == SDLK_RIGHTBRACKET && g_hex_mode == 0 && g_open_menu < 0 && g_modal == 0) {
                    dbg_speed_step(1, wall_now_ns);
                } else if (sym == SDLK_F1) {
                    g_open_menu = -1;
                    g_modal = (g_modal == 1) ? 0 : 1;
                } else if (g_hex_mode != 0) {
                    if (sym == SDLK_ESCAPE) {
                        g_hex_mode = 0;
                    } else if (g_hex_mode == 9 && (mod & KMOD_CTRL) && sym == SDLK_v) {
                        char *clip = SDL_GetClipboardText();
                        if (clip) {
                            for (const char *p = clip; *p; p++) {
                                unsigned char ch = (unsigned char)*p;
                                size_t pl = strlen(g_path_input);
                                if (ch >= 0x20 && ch < 0x7F && pl + 1 < sizeof(g_path_input)) {
                                    g_path_input[pl] = (char)ch;
                                    g_path_input[pl + 1] = 0;
                                }
                            }
                            SDL_free(clip);
                        }
                    } else if (sym == SDLK_BACKSPACE) {
                        if (g_hex_mode == 9) {
                            size_t pl = strlen(g_path_input);
                            if (pl > 0) g_path_input[pl - 1] = 0;
                        } else {
                            size_t l = strlen(g_bp_hex);
                            if (l > 0) g_bp_hex[l - 1] = 0;
                        }
                    } else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) {
                        if (g_hex_mode == 9) {
                            char *ps = g_path_input;
                            while (*ps == ' ' || *ps == '\t') ps++;
                            size_t pl = strlen(ps);
                            while (pl > 0 && (ps[pl - 1] == ' ' || ps[pl - 1] == '\t')) ps[--pl] = 0;
                            if (pl >= 2 && ((ps[0] == '"' && ps[pl - 1] == '"') || (ps[0] == '\'' && ps[pl - 1] == '\''))) {
                                ps[pl - 1] = 0;
                                ps++;
                            }
                            if (ps[0]) {
                                char err[256] = "";
                                if (emu_load_firmware(ps, 0, false, err, sizeof err)) {
                                    gui_toast("Loaded firmware", wall_now_ns);
                                    action = GUI_ACT_REBOOT_FIRMWARE;
                                } else {
                                    gui_toast(err[0] ? err : "Failed to load firmware", wall_now_ns);
                                }
                            }
                            g_hex_mode = 0;
                            continue;
                        }
                        if (g_bp_hex[0]) {
                            uint32_t addr = (uint32_t)strtoul(g_bp_hex, NULL, 16);
                            char m[64];
                            if (g_hex_mode == 1) {
                                emu_dbg_bp_add(addr);
                                snprintf(m, sizeof m, "Added BP @ 0x%08X", addr);
                            } else if (g_hex_mode == 2) {
                                g_dis_follow = false; g_dis_base = addr;
                                snprintf(m, sizeof m, "Disasm @ 0x%08X", addr);
                            } else if (g_hex_mode == 3) {
                                g_mem_addr = addr & ~7u;
                                snprintf(m, sizeof m, "Memory @ 0x%08X", g_mem_addr);
                            } else if (g_hex_mode == 4) {
                                g_map_preset = 8; g_map_addr = addr;
                                map_sync_watcher();
                                snprintf(m, sizeof m, "MemMap @ 0x%08X", g_map_addr);
                            } else if (g_hex_mode == 5) {
                                if (emu_poke_byte(g_edit_addr, (uint8_t)(addr & 0xFFu)))
                                    snprintf(m, sizeof m, "Wrote 0x%02X @ 0x%08X", (unsigned)(addr & 0xFFu), g_edit_addr);
                                else
                                    snprintf(m, sizeof m, "Read-only / unmapped @ 0x%08X", g_edit_addr);
                            } else if (g_hex_mode == 7) {
                                if (g_la_edit_ch >= 0 && g_la_edit_ch < LA_CHANNELS) {
                                    snprintf(g_la_names[g_la_edit_ch], sizeof g_la_names[g_la_edit_ch], "%.12s", g_bp_hex);
                                    snprintf(m, sizeof m, "CH%d relabeled to '%s'", g_la_edit_ch, g_la_names[g_la_edit_ch]);
                                }
                            } else if (g_hex_mode == 8) {
                                char line_tx[72];
                                int ntx = snprintf(line_tx, sizeof line_tx, "%s\r\n", g_bp_hex);
                                if (ntx > 0) soc_uart_rx(0, (const uint8_t *)line_tx, ntx);
                                snprintf(m, sizeof m, "Sent to UART0: %.36s", g_bp_hex);
                            } else {
                                double mips = strtod(g_bp_hex, NULL);
                                if (mips <= 0.0) {
                                    emu_set_insns_per_frame(0);
                                    emu_set_speed(0.0);
                                    snprintf(m, sizeof m, "Speed: Unlimited (Max)");
                                } else if (mips < 0.05) {
                                    uint32_t ipf = (uint32_t)(mips * 1e6 / (double)(g_fps_target > 0 ? g_fps_target : 30) + 0.5);
                                    if (ipf < 1u) ipf = 1u;
                                    emu_set_insns_per_frame(ipf);
                                    emu_set_speed(0.0);
                                    snprintf(m, sizeof m, "Target %.4f MIPS (%u insn/f)", mips, (unsigned)ipf);
                                } else {
                                    double s = mips / (double)emu_get_cpu_mhz();
                                    emu_set_insns_per_frame(0);
                                    emu_set_speed(s);
                                    snprintf(m, sizeof m, "Target %.3g MIPS (%.3gx)", mips, s);
                                }
                            }
                            gui_toast(m, wall_now_ns);
                        }
                        g_hex_mode = 0;
                    }
                } else if (sym == SDLK_F3) {
                    if (g_dbg_panel && g_dbg_tab == 6) g_dbg_panel = false;
                    else { g_dbg_panel = true; g_dbg_tab = 6; if (!soc_la_is_enabled()) soc_la_set_enabled(true); }
                    map_sync_watcher();
                } else if (sym == SDLK_F2) {
                    handle_menu_click(MI_DBG_BP_PC, 1, wall_now_ns);
                } else if (sym == SDLK_F7) {
                    if (g_dbg_panel && g_dbg_tab == 5) g_dbg_panel = false;
                    else { g_dbg_panel = true; g_dbg_tab = 5; }
                    map_sync_watcher();
                } else if (sym == SDLK_F8) {
                    if (g_dbg_panel && g_dbg_tab == 4) g_dbg_panel = false;
                    else { g_dbg_panel = true; g_dbg_tab = 4; }
                    map_sync_watcher();
                } else if (sym == SDLK_F9) {
                    g_dbg_panel = !g_dbg_panel;
                    map_sync_watcher();
                } else if (sym == SDLK_F10) {
                    emu_dbg_step((mod & KMOD_SHIFT) ? 10u : 1u);
                } else if (sym == SDLK_F12) {
                    gui_toast("PNG screenshot saved", wall_now_ns);
                    action = GUI_ACT_SNAPSHOT_PNG;
                } else if (g_modal != 0 && (sym == SDLK_ESCAPE || sym == SDLK_RETURN || sym == SDLK_KP_ENTER)) {
                    g_modal = 0;
                } else if (sym == SDLK_ESCAPE && g_open_menu >= 0) {
                    g_open_menu = -1;
                } else if (g_open_menu < 0 && g_modal == 0 && emu_is_loaded()) {
                    if (g_ser_kb_mode == SER_KB_MINESPCLONE) {
                        bool handled = false;
                        for (int i = 0; i < SER_ACTION_COUNT; i++) {
                            if (g_ser_binds[i].key == sym) {
                                if (g_ser_binds[i].mask_bit >= 0) {
                                    if (!g_ser_binds[i].down) {
                                        g_ser_binds[i].down = true;
                                        ser_send_mask(ser_compute_mask(), wall_now_ns);
                                    }
                                } else if (!ev.key.repeat && g_ser_binds[i].oneshot) {
                                    gui_send_uart_str(g_ser_binds[i].oneshot);
                                }
                                handled = true;
                            }
                        }
                        if (!handled && !ev.key.repeat) {
                            if (sym >= SDLK_1 && sym <= SDLK_5) {
                                g_hotbar_slot = (int)(sym - SDLK_0);
                                char pkt[16];
                                snprintf(pkt, sizeof pkt, "$B:%d\n", g_hotbar_slot);
                                gui_send_uart_str(pkt);
                            } else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) {
                                gui_send_uart_byte('\r');
                            }
                        }
                    } else if (g_ser_kb_mode == SER_KB_ASCII) {
                        if (sym == SDLK_UP)         gui_send_uart_str("\x1b[A");
                        else if (sym == SDLK_DOWN)  gui_send_uart_str("\x1b[B");
                        else if (sym == SDLK_RIGHT) gui_send_uart_str("\x1b[C");
                        else if (sym == SDLK_LEFT)  gui_send_uart_str("\x1b[D");
                        else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) gui_send_uart_byte('\r');
                        else if (sym == SDLK_BACKSPACE) gui_send_uart_byte(0x08);
                        else if (sym == SDLK_ESCAPE)    gui_send_uart_byte(0x1B);
                    }
                }
            }
        }
    }

    if (emu_is_loaded()) {
        if (g_ser_kb_mode == SER_KB_MINESPCLONE && g_ser_mask != 0 &&
            wall_now_ns - g_ser_last_k_ns >= 400000000ULL) {
            ser_send_mask(g_ser_mask, wall_now_ns);
        }
    }

    if (action == GUI_ACT_NONE &&
        (g_last_draw_ns == 0 || wall_now_ns - g_last_draw_ns >= g_frame_ns)) {
        if (g_mouse_capture && (g_mouse_dx != 0 || g_mouse_dy != 0) && emu_is_loaded()) {
            int dx_mrad = g_mouse_dx * g_mouse_sens;
            int dy_mrad = (g_mouse_invert_y ? 1 : -1) * g_mouse_dy * g_mouse_sens;
            g_mouse_dx = 0;
            g_mouse_dy = 0;
            char pkt[32];
            snprintf(pkt, sizeof pkt, "$L:%d,%d\n", dx_mrad, dy_mrad);
            gui_send_uart_str(pkt);
        }
        g_last_draw_ns = wall_now_ns;
        gui_compose_frame(wall_now_ns);
        gui_update_title(wall_now_ns);
    }
    return action;
}

void gui_shutdown(void)
{
    if (!g_ready && !g_win && !g_ren && !g_tex && !g_fb) return;
    if (g_mouse_capture) { SDL_SetRelativeMouseMode(SDL_FALSE); g_mouse_capture = false; }
    ser_release_all(0);
    SDL_StopTextInput();
    if (g_audio_dev != 0) { SDL_CloseAudioDevice(g_audio_dev); g_audio_dev = 0; }
    if (g_tex) { SDL_DestroyTexture(g_tex); g_tex = NULL; }
    if (g_ren) { SDL_DestroyRenderer(g_ren); g_ren = NULL; }
    if (g_win) { SDL_DestroyWindow(g_win); g_win = NULL; }
    free(g_fb); g_fb = NULL;
    g_fb_w = g_fb_h = 0;
    g_ready = false;
    SDL_Quit();
}

#endif // HAVE_SDL2
