#include "storage_trace.h"
// esp8266emu: host side. Loads a flash image, boots it through the open ROM, streams what the chip does as
// JSON lines on stdout and takes commands on stdin (see README "Event protocol").
#include "emu.h"
#include "net.h"
#include "net_profile.h"
#include "host_net.h"
#include "host_dns.h"
#include "components/gpio_export.h"
#include "components/spi_flash_chip.h"
#include "components/vkz.h"
#include "components/usb_ls.h"
#include "components/gpio_expander.h"
#include "components/clock.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#include <process.h>
#include <conio.h>
#else
#include <unistd.h>
#include <poll.h>
#endif
#include <time.h>
#include <errno.h>
#include <signal.h>
#include <math.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
static int wasm_slices_left = 0;
static int wasm_halted = 0;
#endif

static bool watch_pins   = true;
static bool watch_serial = true;
static bool watch_buzz   = true;
static bool watch_net    = true;
static bool watch_dbg    = false;
static uint32_t dbg_web_dis_base = 0x40200000u;
static uint32_t dbg_web_mem_addr = 0x3FFE8000u;
static int32_t  dbg_web_stk_off  = 0;
static bool     dbg_web_dis_follow = true;
static bool     dbg_dirty = false;
static uint64_t total_us(void);
static void sym_add_raw(uint32_t addr, const char *name);
static void sym_finalize(void);
static void emit_dbg(void);

extern int pins_dirty;
extern uint32_t pc_ring[64];
extern unsigned pc_ring_i;
void soc_pin_state(int pin, int *level, char *mode);
uint32_t soc_uart_baud(int u);
int soc_uart_on_pad(int u);

static const char *flash_path, *flash_out, *uart_log_path, *report_path, *profile_path, *line_profile_path;
static const char *vcd_out_path, *gpio_csv_path, *gpio_raw_path, *gpio_vkz_path;
static size_t gpio_vkz_chunk = 65536;
static uint64_t gpio_export_rate_hz = 0;
static const char *st7735_out_path;
static int st7735_dc = 5, st7735_cs = 4, st7735_w = 128, st7735_h = 128;
static int st7735_bus = ST_BUS_HSPI, st7735_mosi = 13, st7735_sck = 14, st7735_rot = 0;
static const char *ssd1306_out_path;
static int ssd1306_sda = 2, ssd1306_scl = 12, ssd1306_addr = 0x3C, ssd1306_w = 128, ssd1306_h = 64;
static int ssd1306_bus = SSD_BUS_I2C, ssd1306_mosi = 13, ssd1306_sck = 14, ssd1306_dc = 5, ssd1306_cs = 15;
static int ssd1306_color = SSD_COLOR_YELLOW_BLUE, ssd1306_rot = 0, ssd1306_ctrl = SSD_CTRL_SSD1306;
static bool ssd1306_enable = false;
static bool hc595_enable = false;
static int hc595_bus = HC595_BUS_SPI, hc595_data = 13, hc595_clk = 14, hc595_latch = 15, hc595_oe = -1, hc595_count = 1;
static bool pcf8574_enable = false;
static int pcf8574_sda = 4, pcf8574_scl = 5, pcf8574_addr = 0x20;
static bool gui_enable = false;
static int gui_scale = 4, gui_fps = 30, gui_mode = GUI_MODE_AUTO;
static bool firmware_loaded = false;
static bool power_cut_triggered = false;
static bool power_cut_stop = false;  // headless: preserve the cut image and exit instead of rebooting
static bool emu_paused = false;
static char firmware_name[256] = "";
static uint32_t g_forced_flash_size = 0, g_forced_flash_id = 0;
#define PROF_N 65536
static uint32_t prof_pc[PROF_N], prof_cnt[PROF_N];

static void prof_sample(uint32_t pc)
{
    uint32_t h = (pc * 2654435761u) & (PROF_N - 1);
    for (int i = 0; i < 64; i++, h = (h + 1) & (PROF_N - 1)) {
        if (prof_pc[h] == pc) { prof_cnt[h]++; return; }
        if (!prof_pc[h]) { prof_pc[h] = pc; prof_cnt[h] = 1; return; }
    }
}

static void prof_dump(void)
{
    if (!profile_path) return;
    FILE *f = fopen(profile_path, "w");
    if (!f) return;
    for (int i = 0; i < PROF_N; i++) if (prof_pc[i]) fprintf(f, "%08x %u\n", prof_pc[i], prof_cnt[i]);
    fclose(f);
}

static FILE *uart_log;
static double speed = 1.0;          // 1.0 = real time, 0 = as fast as possible
static double max_vsec = 0;         // stop after this much virtual time (0 = never)
static uint64_t until_loops = 0;    // stop after loop() ran this many times (needs --sym-loop)
static int quiet;
static char halt_msg[512];
static uint64_t wall_ref_ns, tick_ref;
static uint64_t last_out_ns, last_stat_ns, stat_insn_ref, stat_ns_ref;
static uint8_t ubuf[2][8192];
static int ulen[2], uwire[2];
uint64_t uart_total[2];
static uint64_t uart_wire[2];
static char lastpins[2][18];
static char lastpins_sd[96];
static char edges[256 * 40];
static int edges_len, edges_n, edges_dropped;

// Every pin level/mode change, timestamped when it happens (not sampled per slice). Flushed with the UART.
void pin_edge(int pin, int level, char mode)
{
    if (pin < 0 || pin > 16) return;
    if (!(g_gpio_pin_mask & (1u << pin))) return;
    if (gpio_export_active()) gpio_export_edge(E.tick, pin, level, mode);
    if (!watch_pins) return;
    if (edges_n >= 256 || edges_len > (int)sizeof edges - 48) { edges_dropped++; return; }
    edges_len += snprintf(edges + edges_len, sizeof edges - (size_t)edges_len, "%s[%llu,%d,%d,\"%c\"]",
                          edges_n ? "," : "", (unsigned long long)total_us(), pin, level, mode);
    edges_n++;
}

static void flush_edges(void)
{
    if (!edges_n && !edges_dropped) return;
    ev_printf("{\"t\":\"edges\",\"e\":[%s],\"dropped\":%d}", edges, edges_dropped);
    edges_len = edges_n = edges_dropped = 0;
    edges[0] = 0;
}

static uint64_t wall_ns(void)
{
#ifdef _WIN32
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (uint64_t)((double)now.QuadPart * 1e9 / (double)freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

static void host_sleep_ns(uint64_t ns)
{
#ifdef _WIN32
    DWORD ms = (DWORD)(ns / 1000000ull);
    if (ms == 0 && ns > 0) ms = 1;
    Sleep(ms);
#else
    struct timespec ts = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };
    nanosleep(&ts, NULL);
#endif
}

static void out_line(const char *s)
{
    if (quiet) return;
    if (fputs(s, stdout) < 0 || fputc('\n', stdout) < 0) exit(0);
}

void ev_printf(const char *fmt, ...)
{
    char b[2048];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    out_line(b);
}

static void json_escape(char *dst, size_t cap, const char *src)
{
    size_t o = 0;
    for (; *src && o + 7 < cap; src++) {
        unsigned char c = (unsigned char)*src;
        if (c == '"' || c == '\\') { dst[o++] = '\\'; dst[o++] = (char)c; }
        else if (c < 0x20) o += (size_t)snprintf(dst + o, cap - o, "\\u%04x", c);
        else dst[o++] = (char)c;
    }
    dst[o] = 0;
}

void ev_log(const char *fmt, ...)
{
    char b[1024], e[2100];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    json_escape(e, sizeof e, b);
    ev_printf("{\"t\":\"log\",\"m\":\"%s\",\"vt_us\":%llu}", e, (unsigned long long)now_us());
    if (quiet) fprintf(stderr, "log: %s\n", b);
}

static const char *stage_name(int s)
{
    static const char *n[] = { "off", "rom", "eboot", "app", "sdk", "setup", "loop", "halted" };
    return s >= 0 && s <= STAGE_HALTED ? n[s] : "?";
}

void ev_stage(int stage)
{
    E.stage = stage;
    if (stage == STAGE_APP) net_profile_app();
    ev_printf("{\"t\":\"stage\",\"s\":\"%s\",\"boot\":%llu,\"reason\":%d,\"vt_us\":%llu,\"t_us\":%llu,\"insn\":%llu}",
              stage_name(stage), (unsigned long long)E.boot_count, E.reset_reason,
              (unsigned long long)now_us(), (unsigned long long)total_us(), (unsigned long long)(E.cycles - E.boot_cycles));
    if (quiet) fprintf(stderr, "stage %s at %llu us\n", stage_name(stage), (unsigned long long)now_us());
}

void emu_halt(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); vsnprintf(halt_msg, sizeof halt_msg, fmt, ap); va_end(ap);
    longjmp(E.reset_jmp, RJ_HALT);
}

static void flush_one(int u)
{
    static char hex[sizeof ubuf[0] * 2 + 64];
    if (!ulen[u]) return;
    int o = sprintf(hex, "{\"t\":\"uart\",\"u\":%d,\"w\":%d,\"d\":\"", u, uwire[u]);
    for (int i = 0; i < ulen[u]; i++) o += sprintf(hex + o, "%02x", ubuf[u][i]);
    strcpy(hex + o, "\"}");
    out_line(hex);
    ulen[u] = 0;
}

#define EMU_CON_LINES 128
#define EMU_CON_COLS  96
static char g_con_lines[EMU_CON_LINES][EMU_CON_COLS];
static int  g_con_head = 0; // index of active (bottom) line
static int  g_con_cnt  = 1; // total valid lines (1..EMU_CON_LINES)
static int  g_con_col  = 0;

static void emu_console_push_byte(uint8_t b)
{
    if (b == '\r') return;
    if (b == '\n' || g_con_col >= EMU_CON_COLS - 1) {
        g_con_lines[g_con_head][g_con_col] = 0;
        g_con_head = (g_con_head + 1) % EMU_CON_LINES;
        if (g_con_cnt < EMU_CON_LINES) g_con_cnt++;
        g_con_col = 0;
        g_con_lines[g_con_head][0] = 0;
        if (b == '\n') return;
    }
    if (b >= 0x20 && b < 0x7F) {
        g_con_lines[g_con_head][g_con_col++] = (char)b;
        g_con_lines[g_con_head][g_con_col] = 0;
    }
}

int emu_console_count(void) { return g_con_cnt; }

const char *emu_console_line(int idx)
{
    if (idx < 0 || idx >= g_con_cnt) return "";
    int first = (g_con_head - (g_con_cnt - 1) + EMU_CON_LINES) % EMU_CON_LINES;
    return g_con_lines[(first + idx) % EMU_CON_LINES];
}

void emu_console_clear(void)
{
    g_con_head = 0;
    g_con_cnt = 1;
    g_con_col = 0;
    g_con_lines[0][0] = 0;
}

void uart_tx_byte(int u, uint8_t b)
{
    u &= 1;
    int w = soc_uart_on_pad(u);
    if (ulen[u] && w != uwire[u]) flush_one(u);
    uwire[u] = w;
    if (uart_log) fputc(b, uart_log);
    storage_uart(u,b);
    uart_total[u]++;
    if (w) uart_wire[u]++;
    if (u == 0) emu_console_push_byte(b);
    ubuf[u][ulen[u]++] = b;
    if (ulen[u] == (int)sizeof ubuf[u]) flush_one(u);
}

static void flush_uart(void)
{
    flush_edges();
    flush_one(0);
    flush_one(1);
    if (uart_log) fflush(uart_log);
}

static void emit_pins(int force)
{
    char lv[18], md[18], sd[96];
    int sn = 0;
    for (int p = 0; p <= 16; p++) { int l; char m; soc_pin_state(p, &l, &m); lv[p] = (char)('0' + l); md[p] = m; }
    lv[17] = md[17] = 0;
    sd[0] = 0;
    for (int p = 0; p < 16; p++) { int d = soc_sd_duty(p); if (d >= 0) sn += snprintf(sd + sn, sizeof sd - (size_t)sn, "%s\"%d\":%d", sn ? "," : "", p, d); }
    if (!force && !strcmp(lv, lastpins[0]) && !strcmp(md, lastpins[1]) && !strcmp(sd, lastpins_sd)) return;
    memcpy(lastpins[0], lv, 18); memcpy(lastpins[1], md, 18); memcpy(lastpins_sd, sd, sizeof sd);
    ev_printf("{\"t\":\"pins\",\"lv\":\"%s\",\"md\":\"%s\",\"sd\":{%s},\"vt_us\":%llu,\"t_us\":%llu}", lv, md, sd,
              (unsigned long long)now_us(), (unsigned long long)total_us());
}

static void emit_extgpio(int force)
{
    bool has_hc = soc_hc595_is_enabled();
    bool has_pcf = soc_pcf8574_is_enabled();
    if (!has_hc && !has_pcf) return;
    if (!force && !soc_gpio_expander_take_dirty()) return;
    if (quiet || gui_enable) return;
    fputs("{\"t\":\"extgpio\"", stdout);
    if (has_hc) {
        int bits = 8;
        bool oe = true;
        uint32_t v = soc_hc595_outputs(&bits, &oe);
        char lv[33];
        if (bits < 8) bits = 8;
        if (bits > 32) bits = 32;
        for (int i = 0; i < bits; i++) lv[i] = ((v >> i) & 1u) ? '1' : '0';
        lv[bits] = 0;
        printf(",\"hc595\":{\"bits\":%d,\"val\":%u,\"lv\":\"%s\",\"oe\":%s}",
               bits, (unsigned)v, lv, oe ? "true" : "false");
    }
    if (has_pcf) {
        uint8_t latch = 0, ext_in = 0, addr = 0;
        uint8_t v = soc_pcf8574_state(&latch, &ext_in, &addr);
        char lv[9];
        for (int i = 0; i < 8; i++) lv[i] = ((v >> i) & 1u) ? '1' : '0';
        lv[8] = 0;
        printf(",\"pcf8574\":{\"addr\":%u,\"val\":%u,\"latch\":%u,\"ext\":%u,\"lv\":\"%s\"}",
               (unsigned)addr, (unsigned)v, (unsigned)latch, (unsigned)ext_in, lv);
    }
    printf(",\"vt_us\":%llu,\"t_us\":%llu}\n",
           (unsigned long long)now_us(), (unsigned long long)total_us());
    fflush(stdout);
}

static void emit_profilers(void)
{
    if (quiet || gui_enable) return;
    bool cpu_on = emu_prof_is_active();
    bool ic_on  = ic_prof_is_active();
    if (!cpu_on && !ic_on) return;

    fputs("{\"t\":\"prof\"", stdout);
    printf(",\"cpu_on\":%s,\"ic_on\":%s,\"sym_cnt\":%d,\"vt_us\":%llu,\"cycles\":%llu",
           cpu_on ? "true" : "false", ic_on ? "true" : "false", emu_sym_count(),
           (unsigned long long)now_us(), (unsigned long long)E.cycles);

    if (cpu_on) {
        static prof_entry_t top[256];
        uint64_t total = 0;
        int n = emu_prof_top(top, 256, &total);
        printf(",\"cpu\":{\"total\":%llu,\"rows\":[", (unsigned long long)total);
        for (int i = 0; i < n; i++) {
            char esc_nm[128];
            json_escape(esc_nm, sizeof esc_nm, top[i].name);
            if (i) fputc(',', stdout);
            printf("{\"addr\":%u,\"hits\":%llu,\"name\":\"%s\"}",
                   top[i].addr, (unsigned long long)top[i].hits, esc_nm);
        }
        fputs("]}", stdout);
    }

    if (ic_on) {
        static ic_prof_entry_t top[256];
        ic_prof_summary_t sum;
        int n = ic_prof_top(top, 256, &sum);
        printf(",\"ic\":{\"hits\":%llu,\"misses\":%llu,\"dmiss\":%llu,\"depth\":%d,\"gh\":[",
               (unsigned long long)sum.total_hits,
               (unsigned long long)sum.total_misses,
               (unsigned long long)sum.total_data_misses,
               sum.stack_depth);
        for (int b = 0; b < IC_PROF_HIST; b++) {
            if (b) fputc(',', stdout);
            printf("%u", sum.global_hist_hits[b]);
        }
        fputs("],\"gm\":[", stdout);
        for (int b = 0; b < IC_PROF_HIST; b++) {
            if (b) fputc(',', stdout);
            printf("%u", sum.global_hist_misses[b]);
        }
        fputs("],\"rows\":[", stdout);
        for (int i = 0; i < n; i++) {
            char esc_nm[128];
            json_escape(esc_nm, sizeof esc_nm, top[i].name);
            if (i) fputc(',', stdout);
            printf("{\"addr\":%u,\"name\":\"%s\",\"sh\":%llu,\"sm\":%llu,\"ih\":%llu,\"im\":%llu",
                   top[i].addr, esc_nm,
                   (unsigned long long)top[i].self_hits,
                   (unsigned long long)top[i].self_misses,
                   (unsigned long long)top[i].incl_hits,
                   (unsigned long long)top[i].incl_misses);
            if (i < 12) {
                fputs(",\"hh\":[", stdout);
                for (int b = 0; b < IC_PROF_HIST; b++) {
                    if (b) fputc(',', stdout);
                    printf("%u", top[i].hist_hits[b]);
                }
                fputs("],\"hm\":[", stdout);
                for (int b = 0; b < IC_PROF_HIST; b++) {
                    if (b) fputc(',', stdout);
                    printf("%u", top[i].hist_misses[b]);
                }
                fputc(']', stdout);
            }
            fputc('}', stdout);
        }
        fputs("]}", stdout);
    }

    {
        static ic_prof_tree_node_t tnodes[IC_PROF_TREE_MAX];
        int nt = ic_prof_tree_snapshot(tnodes, 1024);
        fputs(",\"tree\":[", stdout);
        for (int i = 0; i < nt; i++) {
            char esc_nm[128];
            json_escape(esc_nm, sizeof esc_nm, tnodes[i].name);
            if (i) fputc(',', stdout);
            printf("[%u,%u,%u,\"%s\",%llu,%llu,%llu,%llu]",
                   (unsigned)tnodes[i].id,
                   (unsigned)tnodes[i].parent,
                   tnodes[i].addr,
                   esc_nm,
                   (unsigned long long)tnodes[i].calls,
                   (unsigned long long)tnodes[i].cpu_self,
                   (unsigned long long)tnodes[i].ic_self_hits,
                   (unsigned long long)tnodes[i].ic_self_misses);
        }
        fputc(']', stdout);
    }
    fputs("}\n", stdout);
}

static void emit_dbg(void)
{
    if (quiet || gui_enable) return;
    if (dbg_web_dis_follow) dbg_web_dis_base = C.pc;

    uint32_t sym_a = 0;
    const char *pcsym = emu_sym_lookup(C.pc, &sym_a);
    char pc_sym_raw[96] = "", pc_sym_esc[160] = "";
    if (pcsym && pcsym[0]) {
        if (C.pc > sym_a) snprintf(pc_sym_raw, sizeof pc_sym_raw, "%s+0x%x", pcsym, C.pc - sym_a);
        else snprintf(pc_sym_raw, sizeof pc_sym_raw, "%s", pcsym);
        json_escape(pc_sym_esc, sizeof pc_sym_esc, pc_sym_raw);
    }

    printf("{\"t\":\"dbg\",\"paused\":%s,\"hit\":%u,\"pc\":%u,\"pc_sym\":\"%s\",\"sym_cnt\":%d,"
           "\"ps\":%u,\"sar\":%u,\"ccount\":%u,\"ccompare\":%u,"
           "\"intenable\":%u,\"intpend\":%u,\"irql\":%u,\"irqr\":%u,"
           "\"vecbase\":%u,\"litbase\":%u,\"epc\":[%u,%u,%u],\"eps\":[%u,%u],\"depc\":%u,"
           "\"exccause\":%u,\"excvaddr\":%u,\"debugcause\":%u,\"excsave\":[%u,%u,%u],"
           "\"scompare1\":%u,\"threadptr\":%u,\"waiting\":%d,\"mhz\":%u,\"a\":[",
           emu_paused ? "true" : "false", emu_dbg_last_hit(), C.pc, pc_sym_esc, emu_sym_count(),
           C.ps, C.sar, cpu_ccount(), C.ccompare,
           C.intenable & 0xFFFFu, C.intpend & 0xFFFFu, E.irq_lines & 0xFFFFu, E.irq_req & 0xFFFFu,
           C.vecbase, C.litbase, C.epc[1], C.epc[2], C.epc[3], C.eps[2], C.eps[3], C.depc,
           C.exccause, C.excvaddr, C.debugcause & 0xFFFFu, C.excsave[1], C.excsave[2], C.excsave[3],
           C.scompare1, C.threadptr, C.waiting ? 1 : 0, emu_get_cpu_mhz());
    for (int i = 0; i < 16; i++) printf("%s%u", i ? "," : "", C.a[i]);

    uint32_t bps[EMU_MAX_BPS];
    int nbp = emu_dbg_bp_list(bps, EMU_MAX_BPS);
    fputs("],\"bps\":[", stdout);
    for (int i = 0; i < nbp; i++) printf("%s%u", i ? "," : "", bps[i]);
    fputs("],\"bp_syms\":[", stdout);
    for (int i = 0; i < nbp; i++) {
        uint32_t bsa = 0;
        const char *bs = emu_sym_lookup(bps[i], &bsa);
        char raw[96] = "", esc_b[160] = "";
        if (bs && bs[0]) {
            if (bps[i] > bsa) snprintf(raw, sizeof raw, "%s+0x%x", bs, bps[i] - bsa);
            else snprintf(raw, sizeof raw, "%s", bs);
            json_escape(esc_b, sizeof esc_b, raw);
        }
        printf("%s\"%s\"", i ? "," : "", esc_b);
    }

    printf("],\"dis_base\":%u,\"dis_follow\":%s,\"dis\":[",
           dbg_web_dis_base, dbg_web_dis_follow ? "true" : "false");
    uint32_t dpc = dbg_web_dis_base;
    for (int i = 0; i < 20; i++) {
        char dis[64], dis_esc[128], sym_esc[128] = "";
        int ilen = emu_disasm_at(dpc, dis, sizeof dis);
        json_escape(dis_esc, sizeof dis_esc, dis);
        uint32_t sa = 0;
        const char *ds = emu_sym_lookup(dpc, &sa);
        if (ds && ds[0] && sa == dpc) json_escape(sym_esc, sizeof sym_esc, ds);
        if (i) fputc(',', stdout);
        uint64_t lx = 0, lr = 0, lw = 0;
        if (g_line_prof.active || g_line_prof.used) line_prof_get(dpc, &lx, &lr, &lw);
        printf("[%u,%d,\"%s\",%d,\"%s\",%llu,%llu,%llu]", dpc, ilen, dis_esc, emu_dbg_bp_has(dpc) ? 1 : 0, sym_esc,
               (unsigned long long)lx, (unsigned long long)lr, (unsigned long long)lw);
        dpc += (uint32_t)ilen;
    }

    uint32_t sp = C.a[1];
    uint32_t sbase = (uint32_t)((int64_t)sp + dbg_web_stk_off) & ~3u;
    printf("],\"stk_off\":%d,\"stk\":[", (int)dbg_web_stk_off);
    for (int i = 0; i < 16; i++) {
        uint32_t a = sbase + (uint32_t)(i * 4), v = 0;
        bool ok = emu_peek_u32(a, &v);
        int32_t rel = (int32_t)(a - sp);
        const char *tag = "";
        char tag_esc[128] = "";
        if (!ok) tag = "unmap";
        else if (v - IRAM_BASE < IRAM_SIZE) { const char *s = emu_sym_lookup(v, NULL); tag = s ? s : "<IRAM>"; }
        else if (v - FLASHMAP_BASE < FLASHMAP_SIZE) { const char *s = emu_sym_lookup(v, NULL); tag = s ? s : "<IROM>"; }
        else if (v - ROM_BASE < ROM_SIZE) { const char *s = emu_sym_lookup(v, NULL); tag = s ? s : "<ROM>"; }
        else if (v - DRAM_BASE < DRAM_SIZE) tag = "<DRAM>";
        json_escape(tag_esc, sizeof tag_esc, tag);
        if (i) fputc(',', stdout);
        printf("[%u,%d,%d,%u,\"%s\"]", a, (int)rel, ok ? 1 : 0, v, tag_esc);
    }

    printf("],\"mem_addr\":%u,\"mem\":\"", dbg_web_mem_addr);
    static const char HX[] = "0123456789ABCDEF";
    char mhex[513];
    for (int i = 0; i < 256; i++) {
        uint8_t b = 0;
        if (emu_peek_byte(dbg_web_mem_addr + (uint32_t)i, &b)) {
            mhex[i * 2]     = HX[b >> 4];
            mhex[i * 2 + 1] = HX[b & 0xF];
        } else {
            mhex[i * 2]     = '-';
            mhex[i * 2 + 1] = '-';
        }
    }
    mhex[512] = 0;
    fputs(mhex, stdout);
    fputs("\"}\n", stdout);
    fflush(stdout);
}

static void emit_stat(uint64_t nowns)
{
    double dt = (double)(nowns - stat_ns_ref) / 1e9;
    double mips = dt > 0 ? (double)(E.cycles - stat_insn_ref) / dt / 1e6 : 0;
    static uint64_t stat_tick_ref;
    double ratio = dt > 0 && stat_tick_ref ? (double)(E.tick - stat_tick_ref) / 160e6 / dt : 0;  // emulated s per wall s
    stat_ns_ref = nowns; stat_insn_ref = E.cycles; stat_tick_ref = E.tick;
    ev_printf("{\"t\":\"stat\",\"vt_us\":%llu,\"t_us\":%llu,\"insn\":%llu,\"mips\":%.1f,\"stage\":\"%s\",\"boot\":%llu,"
              "\"loop_task\":%u,\"setup_calls\":%llu,\"loop_calls\":%llu,\"baud0\":%u,\"baud1\":%u,\"cpu_mhz\":%u,"
              "\"uart0_bytes\":%llu,\"speed\":%g,\"ratio\":%.3f}",
              (unsigned long long)now_us(), (unsigned long long)total_us(), (unsigned long long)(E.cycles - E.boot_cycles), mips, stage_name(E.stage),
              (unsigned long long)E.boot_count, E.loop_dispatches, (unsigned long long)E.setup_calls,
              (unsigned long long)E.loop_calls, soc_uart_baud(0), soc_uart_baud(1), E.cpu_mhz,
              (unsigned long long)uart_total[0], speed, ratio);
}

// --net-profile runs only: station state for the GUI. stats.ip is in lwIP memory order (first octet lowest).
static void emit_net(void)
{
    if (!net_profile_requested()) return;
    net_stats_t s = net_get_stats();
    net_profile_match_t m = net_profile_match();
    ev_printf("{\"t\":\"net\",\"bound\":%s,\"image\":%u,\"connected\":%s,\"ip\":\"%u.%u.%u.%u\","
              "\"tx\":%llu,\"rx\":%llu,\"tx_rejected\":%llu,\"rx_dropped\":%llu}",
              m.active ? "true" : "false", m.image_index, s.connected ? "true" : "false",
              s.ip & 255, (s.ip >> 8) & 255, (s.ip >> 16) & 255, s.ip >> 24,
              (unsigned long long)s.tx_packets, (unsigned long long)s.rx_packets,
              (unsigned long long)s.tx_rejected, (unsigned long long)s.rx_dropped);
}

static void save_flash(void)
{
    if (!flash_out || !E.flash_dirty) return;
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s.tmp", flash_out);
    FILE *f = fopen(tmp, "wb");
    if (!f) { ev_log("flash-out: cannot open temporary image"); return; }
    bool ok = fwrite(E.flash, 1, E.flash_size, f) == E.flash_size;
    if (fclose(f) != 0) ok = false;
#ifdef _WIN32
    if (ok) ok = MoveFileExA(tmp, flash_out, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    if (ok) ok = rename(tmp, flash_out) == 0;
#endif
    if (ok) E.flash_dirty = false;
    else { remove(tmp); ev_log("flash-out: cannot persist image"); }
}

static void json_write_b64(const uint8_t *src, size_t n)
{
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char out[1024];
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = ((uint32_t)src[i] << 16)
                   | (i + 1 < n ? ((uint32_t)src[i + 1] << 8) : 0u)
                   | (i + 2 < n ? (uint32_t)src[i + 2] : 0u);
        out[o++] = B64[(v >> 18) & 63u];
        out[o++] = B64[(v >> 12) & 63u];
        out[o++] = (i + 1 < n) ? B64[(v >> 6) & 63u] : '=';
        out[o++] = (i + 2 < n) ? B64[v & 63u] : '=';
        if (o >= sizeof(out) - 4) { fwrite(out, 1, o, stdout); o = 0; }
    }
    if (o) fwrite(out, 1, o, stdout);
}

static uint32_t fnv1a_u32(const uint32_t *p, int n)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static void emit_displays(bool force)
{
    if (quiet) return;
    bool st_en = soc_st7735_is_enabled();
    bool ssd_en = soc_ssd1306_is_enabled();
    static uint32_t last_st_h = 0, last_ssd_h = 0;
    static bool last_st_en = false, last_ssd_en = false;
    static uint32_t argb[TFT_MAX_W * TFT_MAX_H];
    static uint8_t  rgb565[TFT_MAX_W * TFT_MAX_H * 2];

    int st_w = 0, st_h = 0, ssd_w = 0, ssd_h = 0;
    uint32_t st_hash = 0, ssd_hash = 0;
    bool st_chg = (st_en != last_st_en);
    bool ssd_chg = (ssd_en != last_ssd_en);

    if (st_en) {
        soc_st7735_render_argb(argb, &st_w, &st_h);
        if (st_w > 0 && st_h > 0 && st_w * st_h <= TFT_MAX_W * TFT_MAX_H) {
            st_hash = fnv1a_u32(argb, st_w * st_h) ^ ((uint32_t)st_w << 16) ^ (uint32_t)st_h;
            if (st_hash != last_st_h) st_chg = true;
        }
    }
    static uint32_t s_argb[128 * 64];
    if (ssd_en) {
        soc_ssd1306_render_argb(s_argb, &ssd_w, &ssd_h);
        if (ssd_w > 0 && ssd_h > 0 && ssd_w * ssd_h <= 128 * 64) {
            ssd_hash = fnv1a_u32(s_argb, ssd_w * ssd_h) ^ ((uint32_t)ssd_w << 16) ^ (uint32_t)ssd_h;
            if (ssd_hash != last_ssd_h) ssd_chg = true;
        }
    }
    if (!force && !st_chg && !ssd_chg) return;
    last_st_en = st_en; last_ssd_en = ssd_en;
    last_st_h = st_hash; last_ssd_h = ssd_hash;

    fputs("{\"t\":\"disp\"", stdout);
    if (st_en && st_w > 0 && st_h > 0 && st_w * st_h <= TFT_MAX_W * TFT_MAX_H) {
        int np = st_w * st_h;
        for (int i = 0; i < np; i++) {
            uint32_t px = argb[i];
            uint16_t c565 = (uint16_t)((((px >> 16) & 0xF8u) << 8) | (((px >> 8) & 0xFCu) << 3) | ((px & 0xF8u) >> 3));
            rgb565[i * 2]     = (uint8_t)(c565 & 0xFFu);
            rgb565[i * 2 + 1] = (uint8_t)(c565 >> 8);
        }
        printf(",\"st\":{\"en\":true,\"w\":%d,\"h\":%d,\"rgb\":\"", st_w, st_h);
        json_write_b64(rgb565, (size_t)np * 2);
        fputs("\"}", stdout);
    } else {
        fputs(",\"st\":{\"en\":false}", stdout);
    }
    if (ssd_en && ssd_w > 0 && ssd_h > 0 && ssd_w * ssd_h <= 128 * 64) {
        int np = ssd_w * ssd_h;
        for (int i = 0; i < np; i++) {
            uint32_t px = s_argb[i];
            uint16_t c565 = (uint16_t)((((px >> 16) & 0xF8u) << 8) | (((px >> 8) & 0xFCu) << 3) | ((px & 0xF8u) >> 3));
            rgb565[i * 2]     = (uint8_t)(c565 & 0xFFu);
            rgb565[i * 2 + 1] = (uint8_t)(c565 >> 8);
        }
        printf(",\"ssd\":{\"en\":true,\"w\":%d,\"h\":%d,\"rgb\":\"", ssd_w, ssd_h);
        json_write_b64(rgb565, (size_t)np * 2);
        fputs("\"}", stdout);
    } else {
        fputs(",\"ssd\":{\"en\":false}", stdout);
    }
    fputs("}\n", stdout);
    fflush(stdout);
}

static void emit_buzzers(bool force)
{
    if (quiet) return;
    static int last_hz[MAX_BUZZERS] = { -1, -1, -1, -1 };
    int cur[MAX_BUZZERS];
    bool chg = force;
    for (int i = 0; i < MAX_BUZZERS; i++) {
        cur[i] = soc_buzzer_current_hz(i);
        if (cur[i] != last_hz[i]) { chg = true; last_hz[i] = cur[i]; }
    }
    if (!chg) return;
    ev_printf("{\"t\":\"buzz\",\"hz\":[%d,%d,%d,%d]}", cur[0], cur[1], cur[2], cur[3]);
}

static void emit_la_snapshot(void)
{
    if (quiet) return;
    static la_sample_t buf[4096];
    uint64_t now_tk = 0;
    int n = soc_la_snapshot(buf, 4096, &now_tk);
    int tm = 0, tp = 14, cap_e = 0;
    uint64_t tt = 0, cap_d = 0;
    bool tr = false, ar = false;
    soc_la_get_trigger(&tm, &tp, &tr, &ar, &tt);
    soc_la_get_cap(&cap_e, &cap_d);
    printf("{\"t\":\"la\",\"en\":%s,\"div\":%u,\"cap_e\":%d,\"cap_d\":%llu,"
           "\"tm\":%d,\"tp\":%d,\"tr\":%s,\"ar\":%s,\"tt\":%llu,\"now\":%llu,\"live\":%u,\"s\":[",
           soc_la_is_enabled() ? "true" : "false", soc_la_get_div(),
           cap_e, (unsigned long long)cap_d,
           tm, tp, tr ? "true" : "false", ar ? "true" : "false",
           (unsigned long long)tt, (unsigned long long)now_tk, soc_la_live_mask());
    for (int i = 0; i < n; i++) {
        if (i) putchar(',');
        printf("[%llu,%u]", (unsigned long long)buf[i].tick, buf[i].gpio_mask);
    }
    fputs("]}\n", stdout);
    fflush(stdout);
}

static void write_report(const char *why);
static void handle_command(char *line);

// Use the same strict decimal syntax for CLI, script and interactive commands.
static bool cut_number(const char *s, uint32_t *value)
{
    if (!*s) return false;
    uint32_t n = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || n > (UINT32_MAX - (uint32_t)(*s - '0')) / 10u) return false;
        n = n * 10u + (uint32_t)(*s - '0');
    }
    *value = n;
    return true;
}

static bool arm_power_cut(const char *operations, const char *bytes)
{
    uint32_t count, limit = UINT32_MAX;
    if (!cut_number(operations, &count) || !count ||
        (strcmp(bytes, "after") && !cut_number(bytes, &limit))) return false;
    E.flash_cut_remaining = count;
    E.flash_cut_bytes = limit;
    E.flash_cut_fired = false;
    return true;
}

static void emit_power_cut_status(void)
{
    ev_printf("{\"t\":\"powercut\",\"state\":\"%s\",\"remaining\":%u,\"bytes\":%u}",
              E.flash_cut_remaining ? "armed" : "off", E.flash_cut_remaining, E.flash_cut_bytes);
}

static void report_power_cut(void)
{
    power_cut_triggered = true;
    E.flash_cut_fired = false;  // consume before reboot (one-shot even if boot writes flash)
    ev_printf("{\"t\":\"powercut\",\"state\":\"cut\",\"operation\":\"%s\",\"address\":%u,\"size\":%u,\"done\":%u}",
              E.flash_cut_erase ? "erase" : "program", E.flash_cut_addr, E.flash_cut_size, E.flash_cut_done);
    ev_log("power cut: %s at 0x%06x, %u/%u bytes applied", E.flash_cut_erase ? "erase" : "program",
           E.flash_cut_addr, E.flash_cut_done, E.flash_cut_size);
    save_flash();  // force the normal flash-out snapshot BEFORE executing any recovery code
    fflush(stdout);
}

static void handle_command(char *line)
{
    char cmd[32] = { 0 };
    if (sscanf(line, "%31s", cmd) != 1) return;
    if (!strcmp(cmd, "in")) {
        int pin, lv;
        if (sscanf(line, "%*s %d %d", &pin, &lv) == 2) soc_set_input(pin, lv);
    } else if (!strcmp(cmd, "rx")) {
        int u; char hex[2048];
        if (sscanf(line, "%*s %d %2047s", &u, hex) == 2) {
            uint8_t d[1024]; int n = 0;
            for (char *p = hex; p[0] && p[1] && n < 1024; p += 2) { unsigned v; sscanf(p, "%2x", &v); d[n++] = (uint8_t)v; }
            soc_uart_rx(u, d, n);
        }
    } else if (!strcmp(cmd, "rxe")) {
        // rxe <uart> <flags: p=parity f=frame b=break, or -> <hex bytes>: frames with line errors
        int u; char fl[16], hex[2048];
        if (sscanf(line, "%*s %d %15s %2047s", &u, fl, hex) == 3) {
            int f = 0; for (char *c = fl; *c; c++) f |= *c == 'p' ? UART_F_PARITY : *c == 'f' ? UART_F_FRAME : *c == 'b' ? UART_F_BREAK : 0;
            uint8_t d[1024]; int n = 0;
            for (char *p = hex; p[0] && p[1] && n < 1024; p += 2) { unsigned v; sscanf(p, "%2x", &v); d[n++] = (uint8_t)v; }
            soc_uart_rx_flags(u, d, n, f);
        }
    } else if (!strcmp(cmd, "uartbrk")) {
        int u; if (sscanf(line, "%*s %d", &u) == 1) soc_uart_break(u);
    } else if (!strcmp(cmd, "uartline")) {
        // uartline <uart> <baud|0> <inverted 0/1>: how the external sender drives RX
        int u, inv = 0; unsigned baud;
        if (sscanf(line, "%*s %d %u %d", &u, &baud, &inv) >= 2) soc_uart_host_line(u, baud, inv);
    } else if (!strcmp(cmd, "uartcts") || !strcmp(cmd, "uartdsr")) {
        int u, lv;
        if (sscanf(line, "%*s %d %d", &u, &lv) == 2) { if (cmd[4] == 'c') soc_uart_set_cts(u, lv); else soc_uart_set_dsr(u, lv); }
    } else if (!strcmp(cmd, "speed")) {
        double s; if (sscanf(line, "%*s %lf", &s) == 1) { speed = s; wall_ref_ns = wall_ns(); tick_ref = E.tick; }
    } else if (!strcmp(cmd, "pins")) {
        emit_pins(1);
    } else if (!strcmp(cmd, "reset")) {
        longjmp(E.reset_jmp, RJ_EXT);
    } else if (!strcmp(cmd, "power")) {
        longjmp(E.reset_jmp, RJ_POWER);
    } else if (!strcmp(cmd, "powercut")) {
        char operations[32] = {0}, bytes[32] = {0}, extra[2];
        int fields = sscanf(line, "%*s %31s %31s %1s", operations, bytes, extra);
        if (fields == 1 && !strcmp(operations, "off")) {
            E.flash_cut_remaining = 0;
            emit_power_cut_status();
        } else if (fields == 1 && !strcmp(operations, "status")) {
            emit_power_cut_status();
        } else if (fields == 2 && arm_power_cut(operations, bytes)) {
            emit_power_cut_status();
        } else ev_log("usage: powercut N BYTES|after; powercut off; powercut status");
    } else if (!strcmp(cmd, "quit")) {
        longjmp(E.reset_jmp, RJ_QUIT);
    } else if (!strcmp(cmd, "trace")) {
        E.trace = !E.trace;
    } else if (!strcmp(cmd, "flashw")) {
        // flashw <addr> <file>: what Updater leaves in flash (sectors erased, then programmed), for OTA rehearsals
        unsigned long addr; char path[1024];
        if (sscanf(line, "%*s %lx %1023s", &addr, path) == 2) {
            FILE *f = fopen(path, "rb");
            if (!f) { ev_log("flashw: cannot open %s", path); return; }
            static uint8_t buf[1 << 24];
            size_t n = fread(buf, 1, sizeof buf, f);
            fclose(f);
            spi_flash_erase((uint32_t)addr & ~0xFFFu, (uint32_t)((n + (addr & 0xFFF) + 0xFFF) & ~0xFFFu));
            spi_flash_cut_check();
            spi_flash_write((uint32_t)addr, buf, (uint32_t)n);
            spi_flash_cut_check();
            ev_log("flashw: %lu bytes at 0x%06lx", (unsigned long)n, addr);
        }
    } else if (!strcmp(cmd, "rtcw")) {
        // rtcw <offset into RTC memory 0x60001000> <hex bytes>
        unsigned off; char hex[1024];
        if (sscanf(line, "%*s %x %1023s", &off, hex) == 2)
            for (char *p = hex; p[0] && p[1] && off < RTCMEM_SIZE; p += 2, off++) { unsigned v; sscanf(p, "%2x", &v); mem_rtc[off] = (uint8_t)v; }
    } else if (!strcmp(cmd, "watch")) {
        char sub[16] = {0}; int on = 1;
        if (sscanf(line, "%*s %15s %d", sub, &on) == 2) {
            bool b = (on != 0);
            if (!strcmp(sub, "pins"))        { watch_pins = b; if (b) pins_dirty = 1; else { edges_len = edges_n = edges_dropped = 0; edges[0] = 0; } }
            else if (!strcmp(sub, "serial")) { watch_serial = b; }
            else if (!strcmp(sub, "buzz"))   { watch_buzz = b; if (b) emit_buzzers(true); }
            else if (!strcmp(sub, "net"))    { watch_net = b; if (b) emit_net(); }
            else if (!strcmp(sub, "dbg"))    { watch_dbg = b; if (b) emit_dbg(); }
            else if (!strcmp(sub, "all"))    { watch_pins = watch_serial = watch_buzz = watch_net = b; if (b) { pins_dirty = 1; emit_buzzers(true); emit_net(); } else { edges_len = edges_n = edges_dropped = 0; edges[0] = 0; } }
        }
    } else if (!strcmp(cmd, "prof")) {
        char sub[16] = {0}, arg[16] = {0};
        if (sscanf(line, "%*s %15s %15s", sub, arg) >= 1) {
            if (!strcmp(sub, "cpu")) {
                emu_prof_set_active(atoi(arg) != 0);
            } else if (!strcmp(sub, "icache")) {
                ic_prof_set_active(atoi(arg) != 0);
            } else if (!strcmp(sub, "lines")) {
                char path[240] = {0};
                if (!strcmp(arg, "reset")) line_prof_reset();
                else if (!strcmp(arg, "syms")) {
                    if (sscanf(line, "%*s %*s %*s %239s", path) == 1) printf("{\"t\":\"prof_lines\",\"path\":\"%s\",\"symbols\":%d}\n", path, line_prof_dump_symbols(path)), fflush(stdout);
                } else if (!strcmp(arg, "dump")) {
                    if (sscanf(line, "%*s %*s %*s %239s", path) == 1) printf("{\"t\":\"prof_lines\",\"path\":\"%s\",\"rows\":%d}\n", path, line_prof_dump(path)), fflush(stdout);
                } else line_prof_set_active(atoi(arg) != 0);
            } else if (!strcmp(sub, "reset")) {
                if (!strcmp(arg, "icache")) ic_prof_reset_icache();
                else if (!strcmp(arg, "all")) { emu_prof_reset(); ic_prof_reset(); line_prof_reset(); }
                else emu_prof_reset();
            }
            emit_profilers();
        }
    } else if (!strcmp(cmd, "dbg")) {
        char sub[16] = {0}, a1[32] = {0}, a2[32] = {0};
        int n = sscanf(line, "%*s %15s %31s %31s", sub, a1, a2);
        if (n >= 1) {
            if (!strcmp(sub, "pause")) {
                bool p = (n >= 2) ? (atoi(a1) != 0) : !emu_is_paused();
                emu_set_paused(p);
                dbg_dirty = false;
                emit_dbg();
            } else if (!strcmp(sub, "step")) {
                uint32_t cnt = (n >= 2) ? (uint32_t)strtoul(a1, NULL, 0) : 1u;
                if (cnt == 0) cnt = 1;
                if (cnt > 100000u) cnt = 100000u;
                emu_dbg_step(cnt);
            } else if (!strcmp(sub, "bp") && n >= 2) {
                if (!strcmp(a1, "clear")) {
                    emu_dbg_bp_clear();
                } else if (n >= 3) {
                    uint32_t addr = (uint32_t)strtoul(a2, NULL, 16);
                    if (!strcmp(a1, "add")) emu_dbg_bp_add(addr);
                    else if (!strcmp(a1, "del")) emu_dbg_bp_remove(addr);
                    else if (!strcmp(a1, "toggle")) emu_dbg_bp_toggle(addr);
                }
                emit_dbg();
            } else if (!strcmp(sub, "dis") && n >= 2) {
                dbg_web_dis_base = (uint32_t)strtoul(a1, NULL, 16);
                dbg_web_dis_follow = false;
                emit_dbg();
            } else if (!strcmp(sub, "follow")) {
                dbg_web_dis_follow = (n >= 2) ? (atoi(a1) != 0) : !dbg_web_dis_follow;
                if (dbg_web_dis_follow) dbg_web_dis_base = C.pc;
                emit_dbg();
            } else if (!strcmp(sub, "mem") && n >= 2) {
                dbg_web_mem_addr = (uint32_t)strtoul(a1, NULL, 16);
                emit_dbg();
            } else if (!strcmp(sub, "poke") && n >= 3) {
                uint32_t addr = (uint32_t)strtoul(a1, NULL, 16);
                uint32_t val  = (uint32_t)strtoul(a2, NULL, 16);
                emu_poke_byte(addr, (uint8_t)(val & 0xFFu));
                emit_dbg();
            } else if (!strcmp(sub, "stack") && n >= 2) {
                dbg_web_stk_off = (int32_t)strtol(a1, NULL, 0);
                emit_dbg();
            } else if (!strcmp(sub, "snap")) {
                emit_dbg();
            }
        }
    } else if (!strcmp(cmd, "symclear")) {
        emu_sym_clear();
        emit_profilers();
        if (watch_dbg || emu_paused) emit_dbg();
    } else if (!strcmp(cmd, "symmap")) {
        const char *p = line + 6;
        while (*p == ' ' || *p == '\t') p++;
        char path[1024];
        size_t len = strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == '\n' || p[len - 1] == ' ')) len--;
        if (len > 0 && len < sizeof path) {
            memcpy(path, p, len);
            path[len] = 0;
            char err[128] = "";
            int cnt = emu_sym_load_map(path, err, sizeof err);
            if (cnt >= 0) ev_log("loaded %d symbols from .map", cnt);
            else ev_log("symmap error: %s", err);
            emit_profilers();
            if (watch_dbg || emu_paused) emit_dbg();
        }
    } else if (!strcmp(cmd, "symbatch")) {
        const char *p = line + 8;
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == ';') p++;
            if (!*p || *p == '\r' || *p == '\n') break;
            char *endp = NULL;
            unsigned long addr = strtoul(p, &endp, 16);
            if (!endp || endp == p) break;
            p = endp;
            while (*p == ' ' || *p == '\t') p++;
            char nm[48];
            int ni = 0;
            while (*p && *p != ';' && *p != '\r' && *p != '\n' && ni < 47) nm[ni++] = *p++;
            nm[ni] = 0;
            if (ni > 0) sym_add_raw((uint32_t)addr, nm);
        }
    } else if (!strcmp(cmd, "symdone")) {
        sym_finalize();
        emit_profilers();
        if (watch_dbg || emu_paused) emit_dbg();
    } else if (!strcmp(cmd, "softreset")) {
        longjmp(E.reset_jmp, RJ_SOFT);     // what ESP.restart() does: jump to the ROM reset vector, RTC memory kept
    } else if (!strcmp(cmd, "st7735")) {
        int en, bus, dc, cs, mosi, sck, w, h, rot;
        int ctrl = 0, x_off = 0, y_off = 0, bgr = 0, inv = 0;
        int fixed = 0, flip = 0, bl = -1, bl_low = 0, gw = 0, gh = 0, grand = 0;
        int gseed = TFT_GRAM_SEED_DEFAULT;
        int n = sscanf(line, "%*s %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %i",
                       &en, &bus, &dc, &cs, &mosi, &sck, &w, &h, &rot,
                       &ctrl, &x_off, &y_off, &bgr, &inv,
                       &fixed, &flip, &bl, &bl_low, &gw, &gh, &grand, &gseed);
        if (n >= 9) {
            st7735_cfg_t cfg; soc_st7735_get_config(&cfg);
            cfg.enabled = (en != 0); cfg.bus_mode = bus; cfg.dc_pin = dc; cfg.cs_pin = cs;
            cfg.mosi_pin = mosi; cfg.sck_pin = sck; cfg.w = w; cfg.h = h; cfg.rotation = rot & 3;
            if (n >= 14) {
                cfg.controller = ctrl;
                cfg.x_off = x_off;
                cfg.y_off = y_off;
                cfg.panel_bgr = (bgr != 0);
                cfg.panel_inv = (inv != 0);
            }
            if (n >= 20) {
                cfg.window_fixed = (fixed != 0);
                cfg.flip = flip & 3;
                cfg.bl_pin = bl;
                cfg.bl_active_low = (bl_low != 0);
                cfg.gram_w = gw;
                cfg.gram_h = gh;
            }
            if (n >= 21) cfg.gram_random = (grand != 0);
            if (n >= 22) cfg.gram_seed = (uint32_t)gseed;
            soc_st7735_config_ex(&cfg);
            emit_displays(true);
        }
    } else if (!strcmp(cmd, "usbkey")) {      // usbkey MODS [USAGE...] (hex); no usage = all keys released
        unsigned m = 0, k[6] = {0}; int n = sscanf(line, "%*s %x %x %x %x %x %x %x", &m, &k[0], &k[1], &k[2], &k[3], &k[4], &k[5]);
        uint8_t kk[6]; for (int i = 0; i < 6; i++) kk[i] = (uint8_t)k[i];
        if (n >= 1) soc_usb_ls_key((uint8_t)m, kk, n > 1 ? n - 1 : 0);
    } else if (!strcmp(cmd, "usbmouse")) {    // usbmouse BUTTONS DX DY
        int b = 0, dx = 0, dy = 0;
        if (sscanf(line, "%*s %d %d %d", &b, &dx, &dy) >= 1) soc_usb_ls_mouse((uint8_t)b, (int8_t)dx, (int8_t)dy);
    } else if (!strcmp(cmd, "usbstat")) {
        ev_log("%s", soc_usb_ls_status());
    } else if (!strcmp(cmd, "ssd1306")) {
        int en, bus, sda, scl, addr, mosi, sck, dc, cs, w, h, col, rot, ctrl = 0;
        int n = sscanf(line, "%*s %d %d %d %d %x %d %d %d %d %d %d %d %d %d",
                       &en, &bus, &sda, &scl, &addr, &mosi, &sck, &dc, &cs, &w, &h, &col, &rot, &ctrl);
        if (n >= 13) {
            ssd1306_cfg_t cfg; soc_ssd1306_get_config(&cfg);
            cfg.enabled = (en != 0); cfg.bus_mode = bus; cfg.sda_pin = sda; cfg.scl_pin = scl;
            cfg.addr = (uint8_t)addr; cfg.mosi_pin = mosi; cfg.sck_pin = sck; cfg.dc_pin = dc;
            cfg.cs_pin = cs; cfg.w = w; cfg.h = h; cfg.color_mode = col; cfg.rotation = rot & 3;
            if (n >= 14) cfg.controller = ctrl;
            soc_ssd1306_config_ex(&cfg);
            emit_displays(true);
        }
    } else if (!strcmp(cmd, "buzzer")) {
        int idx, en, type, pin, ah, freq;
        if (sscanf(line, "%*s %d %d %d %d %d %d", &idx, &en, &type, &pin, &ah, &freq) == 6 && idx >= 0 && idx < MAX_BUZZERS) {
            buzzer_cfg_t cfg = { .enabled = (en != 0), .type = type, .pin = pin, .active_high = (ah != 0), .active_freq = freq };
            soc_buzzer_set_config(idx, &cfg);
            emit_buzzers(true);
        }
    } else if (!strcmp(cmd, "la_en")) {
        int en = 0;
        if (sscanf(line, "%*s %d", &en) == 1) { soc_la_set_enabled(en != 0); emit_la_snapshot(); }
    } else if (!strcmp(cmd, "la_div")) {
        unsigned d = 1;
        if (sscanf(line, "%*s %u", &d) == 1) { soc_la_set_div(d); emit_la_snapshot(); }
    } else if (!strcmp(cmd, "la_trig")) {
        int tm = 0, tp = 14;
        if (sscanf(line, "%*s %d %d", &tm, &tp) == 2) { soc_la_set_trigger(tm, tp); emit_la_snapshot(); }
    } else if (!strcmp(cmd, "la_arm")) {
        soc_la_arm(); emit_la_snapshot();
    } else if (!strcmp(cmd, "la_clr")) {
        soc_la_clear(); emit_la_snapshot();
    } else if (!strcmp(cmd, "la_cap")) {
        int me = 0; unsigned long long dur = 0;
        if (sscanf(line, "%*s %d %llu", &me, &dur) == 2) { soc_la_set_cap(me, (uint64_t)dur); emit_la_snapshot(); }
    } else if (!strcmp(cmd, "la_snap")) {
        emit_la_snapshot();
    } else if (!strcmp(cmd, "gpio_pins")) {
        char spec[128] = {0};
        uint32_t m = 0;
        if (sscanf(line, "%*s %127s", spec) == 1 && gpio_parse_pin_mask(spec, &m)) {
            g_gpio_pin_mask = m;
        }
    } else if (!strcmp(cmd, "disp_snap")) {
        emit_displays(true);
    } else if (!strcmp(cmd, "hc595")) {
        int en = 0, dp = hc595_data, cp = hc595_clk, lp = hc595_latch, oe = hc595_oe, cnt = hc595_count;
        char bm[16] = "";
        int n = sscanf(line, "%*s %d %15s %d %d %d %d %d", &en, bm, &dp, &cp, &lp, &oe, &cnt);
        if (n >= 1) {
            hc595_enable = (en != 0);
            if (n >= 2) hc595_bus = (!strcmp(bm, "hspi")) ? HC595_BUS_HSPI : HC595_BUS_SPI;
            if (n >= 3) hc595_data = dp;
            if (n >= 4) hc595_clk = cp;
            if (n >= 5) hc595_latch = lp;
            if (n >= 6) hc595_oe = oe;
            if (n >= 7) hc595_count = cnt;
            hc595_cfg_t cfg = {
                .enabled = hc595_enable, .bus_mode = hc595_bus,
                .data_pin = hc595_data, .clk_pin = hc595_clk,
                .latch_pin = hc595_latch, .oe_pin = hc595_oe, .count = hc595_count
            };
            soc_hc595_config(&cfg);
            emit_extgpio(1);
        }
    } else if (!strcmp(cmd, "pcf8574")) {
        int en = 0, sda = pcf8574_sda, scl = pcf8574_scl;
        char addr_s[32] = "";
        int n = sscanf(line, "%*s %d %d %d %31s", &en, &sda, &scl, addr_s);
        if (n >= 1) {
            pcf8574_enable = (en != 0);
            if (n >= 2) pcf8574_sda = sda;
            if (n >= 3) pcf8574_scl = scl;
            if (n >= 4) pcf8574_addr = (int)strtol(addr_s, NULL, 0);
            pcf8574_cfg_t cfg = {
                .enabled = pcf8574_enable, .sda_pin = pcf8574_sda,
                .scl_pin = pcf8574_scl, .addr = (uint8_t)(pcf8574_addr & 0x7F)
            };
            soc_pcf8574_config(&cfg);
            emit_extgpio(1);
        }
    } else if (!strcmp(cmd, "pcf_in")) {
        int pin = -1; char lv[16] = "";
        if (sscanf(line, "%*s %d %15s", &pin, lv) == 2 && pin >= 0 && pin <= 7) {
            int level = (lv[0] == 'z' || lv[0] == 'Z' || lv[0] == '-') ? -1 : (atoi(lv) ? 1 : 0);
            soc_pcf8574_set_input(pin, level);
            emit_extgpio(0);
        }
    } else if (!strcmp(cmd, "icache_spi")) {
        int on = 0;
        if (sscanf(line, "%*s %d", &on) == 1) {
            IC.spi_emu = on ? 1 : 0;
            if (IC.spi_emu) IC.model = 1;
        }
    } else if (!strcmp(cmd, "extgpio_snap")) {
        emit_extgpio(1);
    } else if (!strcmp(cmd, "buzz_snap")) {
        emit_buzzers(true);
    }
}

static int stdin_live = 1;

static void poll_input(int timeout_ms)
{
    static char buf[8192], line[8192];
    static int blen;
#ifndef _WIN32
    struct pollfd pf = { .fd = 0, .events = POLLIN };
#endif
    for (;;) {
        // Take each line out of buf before running it: reset/power/softreset/quit longjmp out of here, and the
        // lines read along with them run on the next call.
        char *nl;
        while ((nl = memchr(buf, '\n', (size_t)blen))) {
            int len = (int)(nl - buf);
            if (len > 0 && buf[len - 1] == '\r') len--;
            memcpy(line, buf, (size_t)len);
            line[len] = 0;
            blen -= (int)(nl - buf) + 1;
            memmove(buf, nl + 1, (size_t)blen);
            handle_command(line);
        }
        if (blen >= (int)sizeof buf - 1) blen = 0;
#ifdef _WIN32
        HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
        if (!h || h == INVALID_HANDLE_VALUE) { if (timeout_ms > 0) Sleep((DWORD)timeout_ms); return; }
        DWORD ftype = GetFileType(h);
        if (ftype == FILE_TYPE_PIPE) {
            DWORD avail = 0;
            if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) {
                if (GetLastError() == ERROR_BROKEN_PIPE) { if (gui_enable) { stdin_live = 0; return; } longjmp(E.reset_jmp, RJ_QUIT); }
                if (timeout_ms > 0) Sleep((DWORD)timeout_ms);
                return;
            }
            if (avail == 0) { if (timeout_ms > 0) Sleep((DWORD)timeout_ms); return; }
            timeout_ms = 0;
            DWORD to_read = (DWORD)(sizeof buf - 1 - (size_t)blen);
            if (avail < to_read) to_read = avail;
            DWORD got = 0;
            if (!ReadFile(h, buf + blen, to_read, &got, NULL) || got == 0) { if (gui_enable) { stdin_live = 0; return; } longjmp(E.reset_jmp, RJ_QUIT); }
            blen += (int)got;
        } else if (ftype == FILE_TYPE_CHAR) {
            if (gui_enable || !_kbhit()) { if (timeout_ms > 0) Sleep((DWORD)timeout_ms); return; }
            timeout_ms = 0;
            int ch = _getch();
            if (ch == 3) longjmp(E.reset_jmp, RJ_QUIT);
            if (ch == '\r') ch = '\n';
            buf[blen++] = (char)ch;
        } else if (ftype == FILE_TYPE_DISK) {
            DWORD got = 0;
            if (!ReadFile(h, buf + blen, (DWORD)(sizeof buf - 1 - (size_t)blen), &got, NULL) || got == 0) {
                if (gui_enable) { stdin_live = 0; return; }
                longjmp(E.reset_jmp, RJ_QUIT);
            }
            timeout_ms = 0;
            blen += (int)got;
        } else {
            if (timeout_ms > 0) Sleep((DWORD)timeout_ms);
            return;
        }
#else
        if (poll(&pf, 1, timeout_ms) <= 0) return;
        timeout_ms = 0;
        if (pf.revents & (POLLHUP | POLLERR) && !(pf.revents & POLLIN)) {
            if (gui_enable) { stdin_live = 0; return; }
            longjmp(E.reset_jmp, RJ_QUIT);
        }
        ssize_t n = read(0, buf + blen, sizeof buf - 1 - (size_t)blen);
        if (n <= 0) {
            if (gui_enable) { stdin_live = 0; return; }
            longjmp(E.reset_jmp, RJ_QUIT);
        }
        blen += (int)n;
#endif
    }
}


// --script FILE: lines "<virtual ms> <command>" run when emulated time reaches them (deterministic tests)
typedef struct { uint64_t at_us; char cmd[2048]; } script_ev_t;
static script_ev_t *script;
static int script_n, script_i;

static void load_script(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "cannot open script %s\n", path); exit(2); }
    static char line[2100];
    while (fgets(line, sizeof line, f)) {
        double ms; int off = 0;
        if (line[0] == '#' || sscanf(line, "%lf %n", &ms, &off) < 1) continue;
        script = realloc(script, sizeof *script * (size_t)(script_n + 1));
        script[script_n].at_us = (uint64_t)(ms * 1000);
        snprintf(script[script_n].cmd, sizeof script[script_n].cmd, "%s", line + off);
        script[script_n].cmd[strcspn(script[script_n].cmd, "\r\n")] = 0;
        script_n++;
    }
    fclose(f);
}

static uint64_t total_us(void) { return (E.tick - E.tick_first) / 160; }

// --calltrace FROM_US:TO_US -> stderr "T <us> <caller> <target>"; --mmiotrace LO:HI -> stderr "R|W <us> <pc> <addr> <val>"
void ctrace_log(uint32_t from, uint32_t to)
{
    uint64_t t = total_us();
    if (t >= E.ctrace_from && t <= E.ctrace_to) fprintf(stderr, "T %llu %08x %08x\n", (unsigned long long)t, from, to);
}

// --indirect-trace FILE: at exit writes the flash offset (hex, one per line) of every CALLX0/JX target seen in the cache window,
// i.e. the absolute jump/call destinations that a static scan of the image cannot see.
static const char *itrace_path, *xtrace_path;
void itrace_log(uint32_t target)
{
    if (target - 0x40200000u < 0x100000u) { uint32_t o = target - 0x40200000u; E.itrace[o >> 4] |= (uint8_t)(1u << ((o >> 1) & 7)); }
}

void mtrace_log(int write, uint32_t addr, uint32_t val)
{
    uint64_t t = total_us();
    if (E.ctrace && (t < E.ctrace_from || t > E.ctrace_to)) return;
    fprintf(stderr, "%c %llu %08x %08x %08x\n", write ? 'W' : 'R', (unsigned long long)t, C.pc, addr, val);
}

static void run_script(void)
{
    while (script_i < script_n && total_us() >= script[script_i].at_us) {
        char *c = script[script_i++].cmd;
        ev_log("script: %s", c);
        handle_command(c);
    }
}

static uint32_t emu_ipf;
void host_service(void)
{
    uint64_t nowns = wall_ns();
    if (net_is_enabled()) {
        net_poll_host();
        net_stats_t stats = net_get_stats();
        if (stats.rx_pending || stats.tx_pending) rom_wake_scheduler();
    }
    if (profile_path) prof_sample(C.waiting ? 1 : C.pc);
    if (script_i < script_n) run_script();
    if (max_vsec > 0 && total_us() >= (uint64_t)(max_vsec * 1e6)) longjmp(E.reset_jmp, RJ_QUIT);
    if (until_loops && E.loop_total >= until_loops) longjmp(E.reset_jmp, RJ_QUIT);
#ifdef __EMSCRIPTEN__
    static uint64_t last_pins_ns = 0;
    if (pins_dirty && watch_pins && nowns - last_pins_ns >= 20000000ull) {
        last_pins_ns = nowns;
        pins_dirty = 0;
        emit_pins(0);
    }
#else
    if (pins_dirty && watch_pins) { pins_dirty = 0; emit_pins(0); }
#endif
    if (watch_pins && edges_n >= 200) flush_edges();
    if (watch_pins && (soc_hc595_is_enabled() || soc_pcf8574_is_enabled())) emit_extgpio(0);
#ifdef HAVE_SDL2
    if (gui_enable) {
        do {
            nowns = wall_ns();
            int act = gui_poll_and_render(nowns);
            if (act == GUI_ACT_QUIT) longjmp(E.reset_jmp, RJ_QUIT);
            if (act == GUI_ACT_RESET) longjmp(E.reset_jmp, RJ_SOFT);
            if (act == GUI_ACT_HARD_RESET || act == GUI_ACT_REBOOT_FIRMWARE) longjmp(E.reset_jmp, RJ_POWER);
            if (act == GUI_ACT_CLOSE_FIRMWARE) longjmp(E.reset_jmp, RJ_IDLE);
            if (act == GUI_ACT_SNAPSHOT) {
                const char *st_p = st7735_out_path ? st7735_out_path : "esp8266emu_st7735.ppm";
                const char *ol_p = ssd1306_out_path ? ssd1306_out_path : "esp8266emu_ssd1306.ppm";
                if (soc_st7735_is_enabled()) soc_st7735_save_ppm(st_p);
                if (soc_ssd1306_is_enabled()) soc_ssd1306_save_ppm(ol_p);
                fprintf(stderr, "gui: PPM snapshot saved (%s%s%s)\n", st_p,
                        soc_ssd1306_is_enabled() ? ", " : "", soc_ssd1306_is_enabled() ? ol_p : "");
            }
            if (act == GUI_ACT_SNAPSHOT_PNG) {
                if (soc_st7735_is_enabled()) soc_st7735_save_png("esp8266emu_st7735.png");
                if (soc_ssd1306_is_enabled()) soc_ssd1306_save_png("esp8266emu_ssd1306.png");
                fprintf(stderr, "gui: PNG screenshot saved\n");
            }
            if (emu_paused) {
                if (stdin_live) poll_input(0);
                host_sleep_ns(16000000ull);
                wall_ref_ns = wall_ns();
                tick_ref = E.tick;
            }
        } while (emu_paused);
    }
#endif
    if (!gui_enable && emu_paused) {
        if (dbg_dirty) { dbg_dirty = false; emit_dbg(); }
        if (watch_serial) flush_uart();
        if (!quiet) fflush(stdout);
#ifdef __EMSCRIPTEN__
        E.wasm_yield = 1;
        return;
#else
        while (emu_paused) {
            if (stdin_live) poll_input(16);
            else host_sleep_ns(16000000ull);
            if (dbg_dirty) { dbg_dirty = false; emit_dbg(); }
            wall_ref_ns = wall_ns();
            tick_ref = E.tick;
        }
        nowns = wall_ns();
#endif
    }
    if (nowns - last_out_ns > 10000000ull) {
        last_out_ns = nowns;
        if (watch_serial) flush_uart();
        if (!quiet && !gui_enable) fflush(stdout);
        if (stdin_live) poll_input(0);
    }
    if (!quiet && !gui_enable) {
        static uint64_t last_buzz_ns = 0, last_disp_ns = 0, last_la_ns = 0, last_dbg_ns = 0;
        if (watch_buzz && nowns - last_buzz_ns > 25000000ull) {
            last_buzz_ns = nowns;
            emit_buzzers(false);
        }
        if (nowns - last_disp_ns > 50000000ull) {
            last_disp_ns = nowns;
            if (soc_st7735_is_enabled() || soc_ssd1306_is_enabled()) emit_displays(false);
        }
        if (nowns - last_la_ns > 100000000ull) {
            last_la_ns = nowns;
            if (soc_la_is_enabled()) emit_la_snapshot();
        }
        if (watch_dbg && nowns - last_dbg_ns > 150000000ull) {
            last_dbg_ns = nowns;
            emit_dbg();
        }
    }
    if (nowns - last_stat_ns > 500000000ull) {
        last_stat_ns = nowns;
        if (!gui_enable) emit_stat(nowns);
        emit_profilers();
        if (watch_net) emit_net();
        save_flash();
    }
#ifdef __EMSCRIPTEN__
    if (wasm_slices_left > 0 && --wasm_slices_left <= 0) {
        flush_uart();
        fflush(stdout);
        E.wasm_yield = 1;
    }
#else
    if (speed > 0 && emu_ipf == 0) {
        uint64_t virt_ns = (E.tick - tick_ref) * 25 / 4;              // tick = 6.25 ns
        uint64_t wall_el = (uint64_t)((double)(nowns - wall_ref_ns) * speed);
        if (virt_ns > wall_el + 2000000ull) {
            uint64_t ahead = (uint64_t)((double)(virt_ns - wall_el) / speed);
            if (ahead > 50000000ull) ahead = 50000000ull;
            host_sleep_ns(ahead);
        } else if (wall_el > virt_ns + 500000000ull) {
            wall_ref_ns = nowns; tick_ref = E.tick;                      // too far behind: do not try to catch up
        }
    }
#endif
}

static void halted_loop(void)
{
    ev_stage(STAGE_HALTED);
    char e[1100]; json_escape(e, sizeof e, halt_msg);
    ev_printf("{\"t\":\"halt\",\"m\":\"%s\",\"pc\":\"%08x\",\"vt_us\":%llu}", e, C.pc, (unsigned long long)now_us());
    if (quiet) fprintf(stderr, "HALT: %s (pc %08x)\n", halt_msg, C.pc);
    char ring[64 * 10 + 1]; int o = 0;
    for (int i = 0; i < 16; i++) o += sprintf(ring + o, "%08x ", pc_ring[(pc_ring_i - 16 + (unsigned)i) & 63]);
    ev_log("last PCs: %s", ring);
    if (quiet) fprintf(stderr, "last PCs: %s\n", ring);
    flush_uart();
    fflush(stdout);
    if ((!stdin_live && !gui_enable) || max_vsec > 0) longjmp(E.reset_jmp, RJ_QUIT);
    for (;;) {
#ifdef HAVE_SDL2
        if (gui_enable) {
            int act = gui_poll_and_render(wall_ns());
            if (act == GUI_ACT_QUIT) longjmp(E.reset_jmp, RJ_QUIT);
            if (act == GUI_ACT_RESET) longjmp(E.reset_jmp, RJ_SOFT);
            if (act == GUI_ACT_HARD_RESET || act == GUI_ACT_REBOOT_FIRMWARE) longjmp(E.reset_jmp, RJ_POWER);
            if (act == GUI_ACT_CLOSE_FIRMWARE) longjmp(E.reset_jmp, RJ_IDLE);
        }
#endif
        if (stdin_live) poll_input(gui_enable ? 16 : 200);
        else host_sleep_ns(16000000ull);
        flush_uart(); fflush(stdout);
    }
}

static int flash_size_from_header(uint8_t b3)
{
    switch (b3 >> 4) {
    case 0: return 0x80000; case 1: return 0x40000; case 2: return 0x100000; case 3: return 0x200000;
    case 4: return 0x400000; case 5: return 0x200000; case 6: return 0x400000; case 8: return 0x800000;
    case 9: return 0x1000000; default: return 0x400000;
    }
}

static const struct chip_profile *selected_chip;

static uint32_t flash_option(const char *text, const char *option)
{
    char *end;
    errno = 0;
    unsigned long long value = strtoull(text, &end, 0);
    if (errno || end == text || *end || text[0] == '-' || value > UINT32_MAX) {
        fprintf(stderr, "%s requires an unsigned 32-bit number\n", option);
        exit(2);
    }
    return (uint32_t)value;
}

static void load_flash(uint32_t forced_size, uint32_t forced_id)
{
    FILE *f = fopen(flash_path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s: %s\n", flash_path, strerror(errno)); exit(2); }
    if (fseek(f, 0, SEEK_END)) { fprintf(stderr, "cannot seek flash image\n"); exit(2); }
    long n = ftell(f);
    if (n < 4) { fprintf(stderr, "image too small\n"); exit(2); }
    fseek(f, 0, SEEK_SET);
    uint8_t hdr[4] = { 0 };
    if (fread(hdr, 1, 4, f) != 4) { fprintf(stderr, "image too small\n"); exit(2); }
    fseek(f, 0, SEEK_SET);
    E.chip_profile = selected_chip ? selected_chip : chip_profile_find("esp8266");
    uint32_t size = forced_size ? forced_size : (selected_chip ? selected_chip->default_flash_size :
                                               (uint32_t)flash_size_from_header(hdr[3]));
    char error[180];
    if (!chip_profile_validate(E.chip_profile, size, (uint64_t)n, error, sizeof error)) {
        fprintf(stderr, "flash: %s\n", error);
        exit(2);
    }
    flash_pages_invalidate();
    E.flash = malloc(size + 8);
    if (!E.flash) { fprintf(stderr, "cannot allocate flash\n"); exit(2); }
    memset(E.flash, 0xFF, size + 8);
    if (fread(E.flash, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "read error\n"); exit(2); }
    fclose(f);
    E.flash_size = size;
    int cap = 0; while ((1u << cap) < size) cap++;
    E.flash_id = forced_id ? forced_id : 0xEF | (0x40 << 8) | ((uint32_t)cap << 16);
}

static uint16_t rd_le16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu); p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu); p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void set_firmware_basename(const char *path)
{
    if (!path || !*path) { firmware_name[0] = 0; return; }
    const char *base = path;
    for (const char *q = path; *q; q++) if (*q == '/' || *q == '\\') base = q + 1;
    snprintf(firmware_name, sizeof(firmware_name), "%s", base);
}

static void ensure_flash_buffer(uint32_t size)
{
    flash_pages_invalidate();                // the loaders below rewrite E.flash directly
    if (!E.chip_profile) E.chip_profile = selected_chip ? selected_chip : chip_profile_find("esp8266");
    if (size < 0x80000u) size = 0x400000u;
    if (!E.flash || E.flash_size != size) {
        free(E.flash);
        E.flash = (uint8_t *)malloc(size + 8);
        if (!E.flash) { fprintf(stderr, "cannot allocate flash\n"); exit(2); }
        memset(E.flash, 0xFF, size + 8);
        E.flash_size = size;
        int cap = 0; while ((1u << cap) < size) cap++;
        E.flash_id = g_forced_flash_id ? g_forced_flash_id : (0xEFu | (0x40u << 8) | ((uint32_t)cap << 16));
    }
}

static void load_elf_symbols(const uint8_t *buf, size_t len);
static bool load_elf_into_flash(const uint8_t *buf, size_t len, uint32_t rom_off, bool keep_existing, char *err, size_t err_cap)
{
    if (len < 52 || buf[0] != 0x7Fu || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F') {
        if (err) snprintf(err, err_cap, "not an ELF file");
        return false;
    }
    if (buf[4] != 1 || buf[5] != 1) {
        if (err) snprintf(err, err_cap, "only 32-bit little-endian ELF supported");
        return false;
    }
    uint16_t machine = rd_le16(buf + 18);
    if (machine != 94) {
        if (err) snprintf(err, err_cap, "ELF is not Xtensa (e_machine=%u)", (unsigned)machine);
        return false;
    }
    uint32_t entry = rd_le32(buf + 24);
    uint32_t phoff = rd_le32(buf + 28);
    uint16_t phentsize = rd_le16(buf + 42);
    uint16_t phnum = rd_le16(buf + 44);
    if (phoff == 0 || phnum == 0 || phentsize < 32 || (uint64_t)phoff + (uint64_t)phnum * phentsize > len) {
        if (err) snprintf(err, err_cap, "invalid ELF program headers");
        return false;
    }

    uint32_t fsz = g_forced_flash_size ? g_forced_flash_size
                 : (selected_chip ? selected_chip->default_flash_size : 0x400000u);
    ensure_flash_buffer(fsz);
    if (!keep_existing) memset(E.flash, 0xFF, E.flash_size + 8);

    typedef struct { uint32_t addr, off, filesz; } ElfSeg;
    ElfSeg ram_segs[32];
    int n_ram = 0, n_irom = 0;

    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t *ph = buf + phoff + (size_t)i * phentsize;
        uint32_t p_type   = rd_le32(ph + 0);
        uint32_t p_offset = rd_le32(ph + 4);
        uint32_t p_vaddr  = rd_le32(ph + 8);
        uint32_t p_filesz = rd_le32(ph + 16);
        if (p_type != 1 || p_filesz == 0) continue; // PT_LOAD
        if ((uint64_t)p_offset + p_filesz > len) continue;
        if (p_vaddr >= 0x40200000u && p_vaddr < 0x40300000u) {
            uint32_t foff = p_vaddr - 0x40200000u;
            if ((uint64_t)foff + p_filesz <= E.flash_size) {
                memcpy(E.flash + foff, buf + p_offset, p_filesz);
                n_irom++;
            }
        } else if (n_ram < 32) {
            ram_segs[n_ram].addr = p_vaddr;
            ram_segs[n_ram].off = p_offset;
            ram_segs[n_ram].filesz = p_filesz;
            n_ram++;
        }
    }
    if (n_ram == 0) {
        if (err) snprintf(err, err_cap, "ELF has no loadable IRAM/DRAM segments");
        return false;
    }
    // Pack ROM v1 image at rom_off (default 0x00000)
    uint32_t pos = rom_off;
    if (pos + 16 > E.flash_size) { if (err) snprintf(err, err_cap, "ROM offset out of range"); return false; }
    E.flash[pos++] = 0xE9u;
    E.flash[pos++] = (uint8_t)n_ram;
    E.flash[pos++] = 0x02u; // DIO
    E.flash[pos++] = 0x40u; // 4MB, 40MHz
    wr_le32(E.flash + pos, entry); pos += 4;
    uint8_t cksum = 0xEFu;
    for (int i = 0; i < n_ram; i++) {
        uint32_t padded = (ram_segs[i].filesz + 3u) & ~3u;
        if ((uint64_t)pos + 8u + padded + 16u > E.flash_size) {
            if (err) snprintf(err, err_cap, "ELF image exceeds flash size");
            return false;
        }
        wr_le32(E.flash + pos, ram_segs[i].addr); pos += 4;
        wr_le32(E.flash + pos, padded); pos += 4;
        memcpy(E.flash + pos, buf + ram_segs[i].off, ram_segs[i].filesz);
        for (uint32_t k = ram_segs[i].filesz; k < padded; k++) E.flash[pos + k] = 0;
        for (uint32_t k = 0; k < padded; k++) cksum ^= E.flash[pos + k];
        pos += padded;
    }
    while (((pos - rom_off) & 15u) != 15u) E.flash[pos++] = 0;
    E.flash[pos++] = cksum;
    E.flash_dirty = false;
    (void)n_irom;
    load_elf_symbols(buf, len);
    return true;
}


// ---- Symbol Table (.map / .elf) & CPU Hotspot Profiler ----
typedef struct {
    uint32_t addr;
    char     name[48];
} emu_sym_t;

static emu_sym_t *g_syms = NULL;
static int        g_sym_cnt = 0;
static int        g_sym_cap = 0;

static void sym_add_raw(uint32_t addr, const char *name)
{
    if (!name || !*name || g_sym_cnt >= 32768) return;
    if (addr < 0x3FFE0000u) return; // ignore non-ESP8266 addresses
    if (g_sym_cnt >= g_sym_cap) {
        int ncap = g_sym_cap ? g_sym_cap * 2 : 512;
        emu_sym_t *n = (emu_sym_t *)realloc(g_syms, (size_t)ncap * sizeof(emu_sym_t));
        if (!n) return;
        g_syms = n; g_sym_cap = ncap;
    }
    g_syms[g_sym_cnt].addr = addr;
    snprintf(g_syms[g_sym_cnt].name, sizeof(g_syms[g_sym_cnt].name), "%s", name);
    g_sym_cnt++;
}

static int sym_cmp(const void *a, const void *b)
{
    const emu_sym_t *sa = (const emu_sym_t *)a;
    const emu_sym_t *sb = (const emu_sym_t *)b;
    if (sa->addr < sb->addr) return -1;
    if (sa->addr > sb->addr) return 1;
    return strcmp(sa->name, sb->name);
}

static void sym_finalize(void)
{
    if (g_sym_cnt <= 1) return;
    qsort(g_syms, (size_t)g_sym_cnt, sizeof(emu_sym_t), sym_cmp);
    // Deduplicate identical addresses (keep first non-dot name)
    int w = 0;
    for (int i = 0; i < g_sym_cnt; i++) {
        if (w > 0 && g_syms[i].addr == g_syms[w - 1].addr) {
            if (g_syms[w - 1].name[0] == '.' && g_syms[i].name[0] != '.')
                g_syms[w - 1] = g_syms[i];
            continue;
        }
        g_syms[w++] = g_syms[i];
    }
    g_sym_cnt = w;
}

void emu_sym_clear(void)
{
    g_sym_cnt = 0;
}

int emu_sym_count(void)
{
    return g_sym_cnt;
}

static int sym_mem_region(uint32_t a)
{
    if (a < 0x40000000u) return 0;
    if (a < 0x40100000u) return 1;
    if (a < 0x40200000u) return 2;
    return 3;
}

const char *emu_sym_lookup(uint32_t addr, uint32_t *sym_addr_out)
{
    if (addr - ROM_BASE < ROM_SIZE) {
        const char *rn = rom_name(addr);
        if (rn) { if (sym_addr_out) *sym_addr_out = addr; return rn; }
    }
    if (g_sym_cnt == 0) return NULL;
    int lo = 0, hi = g_sym_cnt - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (g_syms[mid].addr <= addr) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    if (best >= 0 && (addr - g_syms[best].addr) < 0x10000u &&
        sym_mem_region(addr) == sym_mem_region(g_syms[best].addr)) {
        if (sym_addr_out) *sym_addr_out = g_syms[best].addr;
        return g_syms[best].name;
    }
    return NULL;
}

static void load_elf_symbols(const uint8_t *buf, size_t len)
{
    if (len < 52) return;
    uint32_t shoff = rd_le32(buf + 32);
    uint16_t shentsize = rd_le16(buf + 46);
    uint16_t shnum = rd_le16(buf + 48);
    if (shoff == 0 || shnum == 0 || shentsize < 40 || (uint64_t)shoff + (uint64_t)shnum * shentsize > len) return;

    emu_sym_clear();
    for (uint16_t i = 0; i < shnum; i++) {
        const uint8_t *sh = buf + shoff + (size_t)i * shentsize;
        uint32_t sh_type = rd_le32(sh + 4);
        if (sh_type != 2) continue; // SHT_SYMTAB
        uint32_t sym_off  = rd_le32(sh + 16);
        uint32_t sym_size = rd_le32(sh + 20);
        uint32_t str_idx  = rd_le32(sh + 24);
        uint32_t entsize  = rd_le32(sh + 36);
        if (entsize < 16 || str_idx >= shnum || (uint64_t)sym_off + sym_size > len) continue;
        const uint8_t *str_sh = buf + shoff + (size_t)str_idx * shentsize;
        uint32_t str_off  = rd_le32(str_sh + 16);
        uint32_t str_size = rd_le32(str_sh + 20);
        if ((uint64_t)str_off + str_size > len) continue;
        const char *strtab = (const char *)(buf + str_off);
        uint32_t count = sym_size / entsize;
        for (uint32_t k = 0; k < count; k++) {
            const uint8_t *sym = buf + sym_off + (size_t)k * entsize;
            uint32_t st_name = rd_le32(sym + 0);
            uint32_t st_val  = rd_le32(sym + 4);
            uint8_t  st_info = sym[12];
            uint8_t  st_type = st_info & 0xFu;
            if (st_name == 0 || st_name >= str_size || st_val < 0x3FFE0000u) continue;
            if (st_type != 0 && st_type != 1 && st_type != 2) continue; // NOTYPE, OBJECT, FUNC
            const char *nm = strtab + st_name;
            if (nm[0] == '$' || nm[0] == '\0') continue;
            sym_add_raw(st_val, nm);
        }
    }
    sym_finalize();
}

int emu_sym_load_map(const char *path, char *err, size_t err_cap)
{
    if (!path || !*path) { if (err) snprintf(err, err_cap, "empty path"); return -1; }
    FILE *f = fopen(path, "r");
    if (!f) { if (err) snprintf(err, err_cap, "cannot open: %s", strerror(errno)); return -1; }

    // An ELF (magic 7f 'E' 'L' 'F') is read through its symbol table; anything else is parsed as a linker .map
    unsigned char magic[4] = {0};
    size_t mg = fread(magic, 1, 4, f);
    if (mg == 4 && !memcmp(magic, "\x7f""ELF", 4)) {
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        uint8_t *buf = (sz > 0 && sz < (64l << 20)) ? malloc((size_t)sz) : NULL;
        if (!buf) { fclose(f); if (err) snprintf(err, err_cap, "ELF too large or empty"); return -1; }
        rewind(f);
        size_t got = fread(buf, 1, (size_t)sz, f);
        fclose(f);
        if (got == (size_t)sz) load_elf_symbols(buf, got);
        free(buf);
        if (g_sym_cnt == 0 && err) snprintf(err, err_cap, "no symbols found in ELF");
        return g_sym_cnt;
    }
    rewind(f);

    emu_sym_clear();
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "0x", 2) == 0 || strncmp(p, "0X", 2) == 0) {
            char *endp = NULL;
            unsigned long long v = strtoull(p, &endp, 16);
            if (endp && (*endp == ' ' || *endp == '\t') && v >= 0x3FFE0000ull && v <= 0x60010000ull) {
                char *q = endp;
                while (*q == ' ' || *q == '\t') q++;
                if (*q && *q != '.' && *q != '[' && *q != '(' && *q != '0' && *q != '*' &&
                    strncmp(q, "PROVIDE", 7) != 0 && strncmp(q, "LOAD", 4) != 0 &&
                    strncmp(q, "ASSERT", 6) != 0 && strncmp(q, "_etext", 6) != 0) {
                    char nm[64];
                    int ni = 0;
                    while (q[ni] && q[ni] != ' ' && q[ni] != '\t' && q[ni] != '\r' && q[ni] != '\n' && ni < 63) {
                        nm[ni] = q[ni]; ni++;
                    }
                    nm[ni] = 0;
                    // Skip assignment lines like "sym = ."
                    char *after = q + ni;
                    while (*after == ' ' || *after == '\t') after++;
                    if (ni > 0 && *after != '=' && strchr(nm, '=') == NULL) {
                        sym_add_raw((uint32_t)v, nm);
                    }
                }
            }
        }
    }
    fclose(f);
    sym_finalize();
    if (g_sym_cnt == 0 && err) snprintf(err, err_cap, "no symbols found in .map");
    return g_sym_cnt;
}

void emu_prof_set_active(bool on)
{
    g_prof.active = on;
    ic_prof_set_cpu_active(on);
}
bool emu_prof_is_active(void)     { return g_prof.active; }
void emu_prof_reset(void)
{
    bool was = g_prof.active;
    memset(&g_prof, 0, sizeof g_prof);
    g_prof.active = was;
    ic_prof_reset_cpu();
}

static int prof_cmp_desc(const void *a, const void *b)
{
    const prof_entry_t *pa = (const prof_entry_t *)a;
    const prof_entry_t *pb = (const prof_entry_t *)b;
    if (pa->hits > pb->hits) return -1;
    if (pa->hits < pb->hits) return 1;
    return 0;
}

int emu_prof_top(prof_entry_t *out, int max_out, uint64_t *total_out)
{
    if (total_out) *total_out = g_prof.total_hits;
    if (!out || max_out <= 0 || g_prof.total_hits == 0) return 0;

    // Aggregate into up to 512 buckets by symbol (or 32-byte block if no symbol)
    static prof_entry_t agg[512];
    int n_agg = 0;

    for (uint32_t i = 0; i < PROF_SLOTS; i++) {
        uint64_t h = g_prof.hits[i];
        if (!h) continue;
        uint32_t pc = g_prof.pc[i];
        uint32_t key = pc & ~0x1Fu;
        const char *sn = emu_sym_lookup(pc, &key);

        int found = -1;
        for (int k = 0; k < n_agg; k++) {
            if (agg[k].addr == key) { found = k; break; }
        }
        if (found >= 0) {
            agg[found].hits += h;
        } else if (n_agg < 512) {
            agg[n_agg].addr = key;
            agg[n_agg].hits = h;
            if (sn) snprintf(agg[n_agg].name, sizeof(agg[n_agg].name), "%s", sn);
            else    snprintf(agg[n_agg].name, sizeof(agg[n_agg].name), "0x%08X", key);
            n_agg++;
        }
    }
    if (n_agg > 1) qsort(agg, (size_t)n_agg, sizeof(prof_entry_t), prof_cmp_desc);
    int ret = (n_agg < max_out) ? n_agg : max_out;
    for (int i = 0; i < ret; i++) out[i] = agg[i];
    return ret;
}

bool emu_is_loaded(void) { return firmware_loaded; }
const char *emu_get_firmware_name(void) { return firmware_name; }
double emu_get_speed(void) { return speed; }
void emu_set_speed(double s) {
    speed = s;
    wall_ref_ns = wall_ns();
    tick_ref = E.tick;
}
static bool dbg_skip_bp_once;
bool emu_is_paused(void) { return emu_paused; }
void emu_set_paused(bool p) {
    if (!p && emu_paused) dbg_skip_bp_once = true;
    emu_paused = p;
    wall_ref_ns = wall_ns();
    tick_ref = E.tick;
}
uint32_t emu_get_cpu_mhz(void) { return E.cpu_mhz ? E.cpu_mhz : 80u; }
void emu_set_cpu_mhz(uint32_t mhz) { cpu_set_freq(mhz == 160u ? 160u : 80u); }
void emu_get_stats(uint64_t *cycles_out, uint64_t *virt_us_out, int *stage_out)
{
    if (cycles_out) *cycles_out = E.cycles;
    if (virt_us_out) *virt_us_out = now_us();
    if (stage_out) *stage_out = E.stage;
}

bool emu_load_firmware(const char *path, uint32_t offset, bool keep_existing, char *err, size_t err_cap)
{
    if (!path || !*path) { if (err) snprintf(err, err_cap, "empty path"); return false; }
    FILE *f = fopen(path, "rb");
    if (!f) { if (err) snprintf(err, err_cap, "cannot open: %s", strerror(errno)); return false; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); if (err) snprintf(err, err_cap, "seek failed"); return false; }
    long n = ftell(f);
    if (n < 4 || n > 16 * 1024 * 1024) { fclose(f); if (err) snprintf(err, err_cap, "invalid file size"); return false; }
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)n);
    if (!buf) { fclose(f); if (err) snprintf(err, err_cap, "out of memory"); return false; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); fclose(f); if (err) snprintf(err, err_cap, "read error"); return false; }
    fclose(f);

    bool ok = false;
    if (n >= 52 && buf[0] == 0x7Fu && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F') {
        ok = load_elf_into_flash(buf, (size_t)n, offset, keep_existing, err, err_cap);
    } else {
        uint32_t size = g_forced_flash_size ? g_forced_flash_size
                      : (selected_chip ? selected_chip->default_flash_size
                                       : ((offset == 0 && !keep_existing) ? (uint32_t)flash_size_from_header(buf[3]) : 0x400000u));
        if (offset + (uint32_t)n > size) size = 0x400000u;
        if (offset + (uint32_t)n > size) {
            free(buf);
            if (err) snprintf(err, err_cap, "image exceeds flash size");
            return false;
        }
        ensure_flash_buffer(size);
        if (!keep_existing) memset(E.flash, 0xFF, E.flash_size + 8);
        memcpy(E.flash + offset, buf, (size_t)n);
        flash_pages_invalidate();
        E.flash_dirty = false;
        ok = true;
    }
    free(buf);
    if (ok) {
        if (firmware_loaded) { E.flash_cut_remaining = 0; E.flash_cut_fired = false; }
        firmware_loaded = true;
        emu_paused = false;
        halt_msg[0] = 0;
        set_firmware_basename(path);
        soc_st7735_clear();
        soc_ssd1306_clear();
    }
    return ok;
}

void emu_close_firmware(void)
{
    E.flash_cut_remaining = 0;
    E.flash_cut_fired = false;
    firmware_loaded = false;
    emu_paused = false;
    firmware_name[0] = 0;
    halt_msg[0] = 0;
    E.stage = STAGE_OFF;
    soc_st7735_clear();
    soc_ssd1306_clear();
}

bool emu_save_flash_to(const char *path, char *err, size_t err_cap)
{
    if (!E.flash || !E.flash_size) { if (err) snprintf(err, err_cap, "no flash loaded"); return false; }
    FILE *f = fopen(path, "wb");
    if (!f) { if (err) snprintf(err, err_cap, "cannot write: %s", strerror(errno)); return false; }
    size_t w = fwrite(E.flash, 1, E.flash_size, f);
    fclose(f);
    if (w != E.flash_size) { if (err) snprintf(err, err_cap, "short write"); return false; }
    return true;
}

// ---- Interactive Debugger (Breakpoints, Single-Step, Xtensa LX106 Disassembler) ----
static uint32_t dbg_bps[EMU_MAX_BPS];
static int      dbg_bp_count = 0;
static uint32_t dbg_step_rem = 0;
static bool     dbg_pause_on_next = false;
static bool     dbg_skip_bp_once = false;
static uint32_t dbg_last_hit = 0;
static uint32_t emu_ipf = 0;           // >0: run exactly N instructions per GUI frame
static uint32_t emu_ipf_rem = 0;
static uint64_t emu_ipf_next_ns = 0;

static bool dbg_entry_check(uint32_t pc);

static void dbg_refresh_hook(void)
{
    E.dbg_hook = (dbg_bp_count > 0 || dbg_step_rem > 0 || dbg_pause_on_next || emu_ipf > 0) ? dbg_entry_check : NULL;
}

uint32_t emu_get_insns_per_frame(void) { return emu_ipf; }
void emu_set_insns_per_frame(uint32_t n)
{
    emu_ipf = n;
    emu_ipf_rem = n;
    emu_ipf_next_ns = wall_ns();
    dbg_refresh_hook();
    wall_ref_ns = wall_ns();
    tick_ref = E.tick;
}

static bool dbg_entry_check(uint32_t pc)
{
    if (dbg_pause_on_next) {
        dbg_pause_on_next = false;
        dbg_last_hit = pc;
        dbg_web_dis_follow = true;
        emu_set_paused(true);
        dbg_dirty = true;
        dbg_refresh_hook();
        host_service();
#ifdef __EMSCRIPTEN__
        if (emu_paused) return true;
#endif
        if (dbg_step_rem > 0) {
            dbg_step_rem--;
            if (dbg_step_rem == 0) dbg_pause_on_next = true;
            dbg_refresh_hook();
        }
        return false;
    }
    if (!dbg_skip_bp_once) {
        for (int i = 0; i < dbg_bp_count; i++) {
            if (dbg_bps[i] == pc) {
                dbg_step_rem = 0;
                dbg_last_hit = pc;
                dbg_web_dis_follow = true;
                emu_set_paused(true);
                dbg_dirty = true;
                host_service();
#ifdef __EMSCRIPTEN__
                if (emu_paused) return true;
#endif
                if (dbg_step_rem > 0) {
                    dbg_step_rem--;
                    if (dbg_step_rem == 0) dbg_pause_on_next = true;
                    dbg_refresh_hook();
                }
                return false;
            }
        }
    }
    dbg_skip_bp_once = false;
    if (dbg_step_rem > 0) {
        dbg_step_rem--;
        if (dbg_step_rem == 0) dbg_pause_on_next = true;
        dbg_refresh_hook();
    }
    if (emu_ipf > 0 && dbg_step_rem == 0 && !dbg_pause_on_next) {
        if (emu_ipf_rem == 0) {
            uint64_t now = wall_ns();
            uint64_t frame_ns = (gui_fps > 0) ? (1000000000ull / (uint64_t)gui_fps) : 33333333ull;
            if (emu_ipf_next_ns > now) {
                uint64_t wait = emu_ipf_next_ns - now;
                if (wait > 100000000ull) wait = 100000000ull;
                host_sleep_ns(wait);
                now = wall_ns();
            }
            emu_ipf_next_ns = now + frame_ns;
            emu_ipf_rem = emu_ipf;
            host_service();
        }
        if (emu_ipf_rem > 0) emu_ipf_rem--;
    }
    return false;
}

void emu_dbg_step(uint32_t count)
{
    if (!firmware_loaded || count == 0) return;
    dbg_step_rem = count;
    dbg_pause_on_next = false;
    dbg_skip_bp_once = true;
    dbg_refresh_hook();
    emu_set_paused(false);
}

bool emu_dbg_bp_has(uint32_t addr)
{
    for (int i = 0; i < dbg_bp_count; i++) if (dbg_bps[i] == addr) return true;
    return false;
}

bool emu_dbg_bp_add(uint32_t addr)
{
    if (emu_dbg_bp_has(addr)) return true;
    if (dbg_bp_count >= EMU_MAX_BPS) return false;
    dbg_bps[dbg_bp_count++] = addr;
    dbg_refresh_hook();
    return true;
}

bool emu_dbg_bp_remove(uint32_t addr)
{
    for (int i = 0; i < dbg_bp_count; i++) {
        if (dbg_bps[i] == addr) {
            dbg_bps[i] = dbg_bps[--dbg_bp_count];
            dbg_refresh_hook();
            return true;
        }
    }
    return false;
}

bool emu_dbg_bp_toggle(uint32_t addr)
{
    if (emu_dbg_bp_has(addr)) { emu_dbg_bp_remove(addr); return false; }
    return emu_dbg_bp_add(addr);
}

void emu_dbg_bp_clear(void)
{
    dbg_bp_count = 0;
    dbg_refresh_hook();
}

int emu_dbg_bp_list(uint32_t *out, int cap)
{
    int n = (dbg_bp_count < cap) ? dbg_bp_count : cap;
    for (int i = 0; i < n; i++) out[i] = dbg_bps[i];
    return n;
}

uint32_t emu_dbg_last_hit(void) { return dbg_last_hit; }

void emu_dbg_dump_regs(void)
{
    fprintf(stderr, "=== CPU REGS PC=%08X PS=%08X SAR=%u EXCC=%u INTEN=%04X INTP=%04X ===\n",
            C.pc, C.ps, C.sar, C.exccause, C.intenable, C.intpend);
    for (int i = 0; i < 16; i += 4) {
        fprintf(stderr, "  a%-2d=%08X  a%-2d=%08X  a%-2d=%08X  a%-2d=%08X\n",
                i, C.a[i], i+1, C.a[i+1], i+2, C.a[i+2], i+3, C.a[i+3]);
    }
}

static int32_t sxt(uint32_t v, int bits)
{
    uint32_t m = 1u << (bits - 1);
    return (int32_t)((v ^ m) - m);
}

int emu_disasm_at(uint32_t pc, char *out, size_t cap)
{
    const uint8_t *p = fetch_ptr(pc);
    if (!p) { snprintf(out, cap, "<unmapped>"); return 2; }
    uint8_t b0 = p[0], b1 = p[1], b2 = p[2];
    uint32_t raw = (uint32_t)b0 | ((uint32_t)b1 << 8) | ((uint32_t)b2 << 16);
    int op0 = raw & 0xFu;
    int t   = (raw >> 4) & 0xFu;
    int s   = (raw >> 8) & 0xFu;
    int r   = (raw >> 12) & 0xFu;
    int op1 = (raw >> 16) & 0xFu;
    int op2 = (raw >> 20) & 0xFu;

    if (op0 >= 8) {
        // 16-bit narrow instruction
        switch (op0) {
        case 0x8: snprintf(out, cap, "l32i.n a%d, a%d, %d", t, s, r * 4); break;
        case 0x9: snprintf(out, cap, "s32i.n a%d, a%d, %d", t, s, r * 4); break;
        case 0xA: snprintf(out, cap, "add.n  a%d, a%d, a%d", r, s, t); break;
        case 0xB: snprintf(out, cap, "addi.n a%d, a%d, %d", r, s, t == 0 ? -1 : t); break;
        case 0xC:
            if (t < 8) {
                int imm7 = ((t & 7) << 4) | r;
                if (imm7 >= 96) imm7 -= 128;
                snprintf(out, cap, "movi.n a%d, %d", s, imm7);
            } else {
                int off = ((t & 3) << 4) | r;
                snprintf(out, cap, "%s a%d, %08X", (t < 12) ? "beqz.n" : "bnez.n", s, pc + 4 + (uint32_t)off);
            }
            break;
        case 0xD:
            if (r == 0) snprintf(out, cap, "mov.n  a%d, a%d", t, s);
            else if (r == 15) {
                if (t == 0) snprintf(out, cap, "ret.n");
                else if (t == 3) snprintf(out, cap, "nop.n");
                else if (t == 6) snprintf(out, cap, "ill.n");
                else snprintf(out, cap, "op.n   %02X %02X", b0, b1);
            } else snprintf(out, cap, "op.n   %02X %02X", b0, b1);
            break;
        default: snprintf(out, cap, "db     %02X %02X", b0, b1); break;
        }
        return 2;
    }

    // 24-bit instruction
    switch (op0) {
    case 0:
        if (op1 == 0 && op2 == 0) {
            if (r == 0 && s == 0 && t == 0) snprintf(out, cap, "ill");
            else if (r == 0 && t == 12) snprintf(out, cap, "memw");
            else if (r == 0 && t == 13) snprintf(out, cap, "extw");
            else if (r == 2 && t == 0)  snprintf(out, cap, "ret");
            else if (r == 2 && t == 10) snprintf(out, cap, "jx     a%d", s);
            else if (r == 2 && t == 12) snprintf(out, cap, "callx0 a%d", s);
            else if (r == 2 && t == 15) snprintf(out, cap, "nop");
            else if (r == 3 && t == 0)  snprintf(out, cap, "rfe");
            else if (r == 7 && t == 0)  snprintf(out, cap, "waiti  %d", s);
            else snprintf(out, cap, "qrst   %06X", raw);
        } else if (op1 == 1 && op2 == 0) snprintf(out, cap, "and    a%d, a%d, a%d", r, s, t);
        else if (op1 == 2 && op2 == 0)   snprintf(out, cap, "or     a%d, a%d, a%d", r, s, t);
        else if (op1 == 3 && op2 == 0)   snprintf(out, cap, "xor    a%d, a%d, a%d", r, s, t);
        else if (op1 == 8 && op2 == 0)   snprintf(out, cap, "add    a%d, a%d, a%d", r, s, t);
        else if (op1 == 9 && op2 == 0)   snprintf(out, cap, "addx2  a%d, a%d, a%d", r, s, t);
        else if (op1 == 10 && op2 == 0)  snprintf(out, cap, "addx4  a%d, a%d, a%d", r, s, t);
        else if (op1 == 11 && op2 == 0)  snprintf(out, cap, "addx8  a%d, a%d, a%d", r, s, t);
        else if (op1 == 12 && op2 == 0)  snprintf(out, cap, "sub    a%d, a%d, a%d", r, s, t);
        else if (op1 == 1 && op2 == 1)   snprintf(out, cap, "slli   a%d, a%d, %d", r, s, 32 - (((op2 & 1) << 4) | t));
        else if (op1 == 4 && op2 == 1)   snprintf(out, cap, "srli   a%d, a%d, %d", r, t, s);
        else if (op1 == 2 && op2 == 2)   snprintf(out, cap, "srai   a%d, a%d, %d", r, t, s);
        else if (op1 == 3 && op2 == 0 && r == 0) snprintf(out, cap, "rsr    a%d, sr%d", t, (raw >> 8) & 0xFF);
        else if (op1 == 3 && op2 == 1)   snprintf(out, cap, "wsr    a%d, sr%d", t, (raw >> 8) & 0xFF);
        else snprintf(out, cap, "op0    %06X", raw);
        break;
    case 1: {
        uint32_t target = ((pc + 3) & ~3u) + ((uint32_t)(int32_t)(int16_t)(raw >> 8) << 2);
        snprintf(out, cap, "l32r   a%d, %08X", t, target);
        break;
    }
    case 2: {
        int imm8 = (int)((raw >> 16) & 0xFFu);
        if (r == 0)      snprintf(out, cap, "l8ui   a%d, a%d, %d", t, s, imm8);
        else if (r == 1) snprintf(out, cap, "l16ui  a%d, a%d, %d", t, s, imm8 * 2);
        else if (r == 2) snprintf(out, cap, "l32i   a%d, a%d, %d", t, s, imm8 * 4);
        else if (r == 4) snprintf(out, cap, "s8i    a%d, a%d, %d", t, s, imm8);
        else if (r == 5) snprintf(out, cap, "s16i   a%d, a%d, %d", t, s, imm8 * 2);
        else if (r == 6) snprintf(out, cap, "s32i   a%d, a%d, %d", t, s, imm8 * 4);
        else if (r == 9) snprintf(out, cap, "l16si  a%d, a%d, %d", t, s, imm8 * 2);
        else if (r == 10) snprintf(out, cap, "movi   a%d, %d", t, sxt((uint32_t)((s << 8) | imm8), 12));
        else if (r == 12) snprintf(out, cap, "addi   a%d, a%d, %d", t, s, (int8_t)imm8);
        else if (r == 13) snprintf(out, cap, "addmi  a%d, a%d, %d", t, s, (int)((int8_t)imm8) * 256);
        else snprintf(out, cap, "lsai   %06X", raw);
        break;
    }
    case 5: {
        int32_t off = sxt(raw >> 6, 18);
        if (((raw >> 4) & 3) == 0) snprintf(out, cap, "call0  %08X", ((pc + 4) & ~3u) + (uint32_t)(off << 2));
        else snprintf(out, cap, "call   %06X", raw);
        break;
    }
    case 6: {
        int n = (raw >> 4) & 3;
        if (n == 0) {
            int32_t off = sxt(raw >> 6, 18);
            snprintf(out, cap, "j      %08X", pc + 4 + (uint32_t)off);
        } else if (n == 1) {
            int m = (raw >> 6) & 3;
            int32_t off = sxt(raw >> 12, 12);
            const char *mn = m == 0 ? "beqz" : m == 1 ? "bnez" : m == 2 ? "bltz" : "bgez";
            snprintf(out, cap, "%-6s a%d, %08X", mn, s, pc + 4 + (uint32_t)off);
        } else {
            snprintf(out, cap, "si     %06X", raw);
        }
        break;
    }
    case 7: {
        int32_t off = (int8_t)((raw >> 16) & 0xFFu);
        const char *mn = r == 1 ? "beq" : r == 9 ? "bne" : r == 2 ? "blt" : r == 10 ? "bge" :
                         r == 3 ? "bltu" : r == 11 ? "bgeu" : "br";
        snprintf(out, cap, "%-6s a%d, a%d, %08X", mn, s, t, pc + 4 + (uint32_t)off);
        break;
    }
    default:
        snprintf(out, cap, "db     %02X %02X %02X", b0, b1, b2);
        break;
    }
    return 3;
}

// Deep sleep (RTC_CNTL bit 20, see rtc_enter_sleep() in soc.c). The chip is powered down apart from the RTC domain:
// RAM, peripherals and pins are gone (soc_reset(true) keeps RTC memory and RTC registers). Virtual time runs on
// (real time at --speed 1, instantly at --speed 0) until the RTC timer wakes the chip by pulsing GPIO16 into RST, or
// until a reset command / GUI reset arrives. Without a timer wake (deepSleep(0), or GPIO16 not wired) only a reset helps.
static void deep_sleep(void)
{
    uint64_t wake = E.sleep_wake_tick;
    uint64_t slept_from = E.tick;
    soc_reset(true);
    flush_uart();
    ev_printf("{\"t\":\"sleep\",\"wake_us\":%lld,\"rtc\":%u}", wake == UINT64_MAX ? -1ll : (long long)((wake - E.tick) / 160), soc_rtc_count());
    ev_log("deep sleep: %s", wake == UINT64_MAX ? "until reset" : "until the RTC timer fires");
    if (quiet) fprintf(stderr, "deep sleep: %s\n", wake == UINT64_MAX ? "until reset" : "RTC timer wake");
    if (wake == UINT64_MAX && !stdin_live && !gui_enable) longjmp(E.reset_jmp, RJ_QUIT);   // nothing could ever wake it
    uint64_t last_ns = wall_ns();
    emit_pins(1);
    for (;;) {
        uint64_t nowns = wall_ns();
        if (speed > 0) E.tick += (uint64_t)((double)(nowns - last_ns) * speed * 4.0 / 25.0);
        else if (wake != UINT64_MAX) E.tick = wake;
        last_ns = nowns;
        if (wake != UINT64_MAX && E.tick >= wake) { E.tick = wake; break; }
        if (max_vsec > 0 && total_us() >= (uint64_t)(max_vsec * 1e6)) longjmp(E.reset_jmp, RJ_QUIT);
        if (script_i < script_n) run_script();
#ifdef HAVE_SDL2
        if (gui_enable) {
            int act = gui_poll_and_render(nowns);
            if (act == GUI_ACT_QUIT) longjmp(E.reset_jmp, RJ_QUIT);
            if (act == GUI_ACT_RESET) longjmp(E.reset_jmp, RJ_EXT);
            if (act == GUI_ACT_HARD_RESET || act == GUI_ACT_REBOOT_FIRMWARE) longjmp(E.reset_jmp, RJ_POWER);
            if (act == GUI_ACT_CLOSE_FIRMWARE) longjmp(E.reset_jmp, RJ_IDLE);
        }
#endif
        if (stdin_live) poll_input(gui_enable ? 16 : 20);
        else host_sleep_ns(16000000ull);
        flush_uart();
        if (!quiet) fflush(stdout);
    }
    ev_log("deep sleep over after %llu us", (unsigned long long)((E.tick - slept_from) / 160));
}

static void idle_gui_loop(void)
{
    emu_close_firmware();
    for (;;) {
#ifdef HAVE_SDL2
        if (gui_enable) {
            int act = gui_poll_and_render(wall_ns());
            if (act == GUI_ACT_QUIT) longjmp(E.reset_jmp, RJ_QUIT);
            if (act == GUI_ACT_REBOOT_FIRMWARE || act == GUI_ACT_HARD_RESET) {
                if (firmware_loaded) longjmp(E.reset_jmp, RJ_POWER);
            }
            if (act == GUI_ACT_SNAPSHOT) {
                const char *st_p = st7735_out_path ? st7735_out_path : "esp8266emu_st7735.ppm";
                const char *ol_p = ssd1306_out_path ? ssd1306_out_path : "esp8266emu_ssd1306.ppm";
                if (soc_st7735_is_enabled()) soc_st7735_save_ppm(st_p);
                if (soc_ssd1306_is_enabled()) soc_ssd1306_save_ppm(ol_p);
            }
        }
#endif
        if (stdin_live) poll_input(16);
        else host_sleep_ns(16000000ull);
    }
}

static void write_xtrace(void)
{
    if (!E.xtrace || !xtrace_path) return;
    FILE *f = fopen(xtrace_path, "w");
    if (f) {
        for (uint32_t o = 0; o < 0x100000; o++)
            if (E.xtrace[o >> 3] & (1u << (o & 7))) fprintf(f, "%x\n", o);
        fclose(f);
        if (E.xfrom) {                                  // FILE.from: "offset predecessor-pc" for each first execution
            char pn[1024]; snprintf(pn, sizeof pn, "%s.from", xtrace_path);
            FILE *g = fopen(pn, "w");
            if (g) { for (uint32_t o = 0; o < 0x100000; o++) if (E.xfrom[o]) fprintf(g, "%x %x\n", o, E.xfrom[o]); fclose(g); }
        }
    }
    E.xtrace = NULL;
}

static void write_itrace(void)
{
    write_xtrace();
    if (!E.itrace || !itrace_path) return;
    FILE *f = fopen(itrace_path, "w");
    if (!f) return;
    for (uint32_t o = 0; o < 0x100000; o += 2)
        if (E.itrace[o >> 4] & (1u << ((o >> 1) & 7))) fprintf(f, "%x\n", o);
    fclose(f);
    E.itrace = NULL;
}

static void write_report(const char *why)
{
    write_itrace();
    if (!report_path) return;
    FILE *f = fopen(report_path, "w");
    if (!f) return;
    char e[1100]; json_escape(e, sizeof e, halt_msg);
    fprintf(f, "{\n  \"end\": \"%s\",\n  \"halt\": \"%s\",\n  \"stage\": \"%s\",\n  \"boots\": %llu,\n"
               "  \"virtual_us\": %llu,\n  \"instructions_since_boot\": %llu,\n  \"loop_task_dispatches\": %u,\n"
               "  \"setup_calls\": %llu,\n  \"loop_calls\": %llu,\n  \"loop_calls_all_boots\": %llu,\n"
               "  \"uart0_bytes\": %llu,\n  \"uart1_bytes\": %llu,\n"
               "  \"uart0_bytes_on_wire\": %llu,\n  \"cpu_mhz\": %u,\n  \"flash_size\": %u,\n"
               "  \"chip\": \"%s\",\n  \"flash_id\": %u",
            why, e, stage_name(E.stage), (unsigned long long)E.boot_count, (unsigned long long)now_us(),
            (unsigned long long)(E.cycles - E.boot_cycles), E.loop_dispatches, (unsigned long long)E.setup_calls,
            (unsigned long long)E.loop_calls, (unsigned long long)E.loop_total, (unsigned long long)uart_total[0],
            (unsigned long long)uart_total[1], (unsigned long long)uart_wire[0], E.cpu_mhz, E.flash_size,
            E.chip_profile ? E.chip_profile->name : "esp8266", E.flash_id);
    if (net_profile_requested()) {
        net_stats_t stats = net_get_stats();
        net_profile_match_t match = net_profile_match();
        fprintf(f, ",\n  \"network\": {\"virtual_station\": true, \"connected\": %s, "
                   "\"ip\": %u, \"tx_packets\": %llu, \"rx_packets\": %llu, "
                   "\"tx_rejected\": %llu, \"rx_dropped\": %llu, "
                   "\"image_index\": %u, \"profile_bound\": %s, "
                   "\"flash_mode_normalized\": %s, \"image_mode\": %u, \"flash_mode\": %u}",
                stats.connected ? "true" : "false", stats.ip,
                (unsigned long long)stats.tx_packets, (unsigned long long)stats.rx_packets,
                (unsigned long long)stats.tx_rejected, (unsigned long long)stats.rx_dropped,
                match.image_index, match.active ? "true" : "false",
                match.mode_normalized ? "true" : "false", match.image_mode, match.flash_mode);
    }
    {
        uint64_t hspi_b = 0, st_px = 0;
        soc_hspi_stats(&hspi_b, &st_px);
        uint64_t i2c_b = 0, ssd_b = 0;
        soc_ssd1306_stats(&i2c_b, &ssd_b);
        fprintf(f, ",\n  \"hspi_tx_bytes\": %llu,\n  \"st7735_pixels\": %llu,\n  \"i2c_tx_bytes\": %llu,\n  \"ssd1306_data_bytes\": %llu",
                (unsigned long long)hspi_b, (unsigned long long)st_px,
                (unsigned long long)i2c_b, (unsigned long long)ssd_b);
    }
    fprintf(f, ",\n  \"icache\": {\"model\": %s, \"enabled\": %s, \"spi_emu\": %s, \"size_kib\": %u, \"misses\": %llu, "
               "\"data_misses\": %llu, \"spi_xfers\": %llu, \"data_spi_xfers\": %llu, \"spi_bytes\": %llu, "
               "\"miss_ns\": %llu, \"stall_us\": %llu, \"refused\": %llu}",
            IC.model ? "true" : "false", IC.enabled ? "true" : "false", IC.spi_emu ? "true" : "false", IC.ways * 16u,
            (unsigned long long)IC.misses, (unsigned long long)IC.data_misses,
            (unsigned long long)IC.spi_xfers, (unsigned long long)IC.data_spi_xfers, (unsigned long long)IC.spi_bytes,
            (unsigned long long)IC.miss_ticks * 25 / 4,
            (unsigned long long)(IC.stall_ticks / 160), (unsigned long long)IC.refused);
    fputs("\n}\n", f);
    fclose(f);
}

static void usage_exit(int code)
{
    fprintf(code ? stderr : stdout,
        "usage: esp8266emu --flash IMAGE.bin [options]\n"
        "  --chip NAME            esp8266, esp12e, esp12f, esp8285, esp8285h16, or esp32: runs the classic ESP32 through esp32emu\n"
        "                         (cycle model + profiler, see docs/ESP32.md; --flash IMG, --symmap ELF, --line-profile F, --max-seconds S\n"
        "                         and esp32emu's own options such as --prof FILE are accepted)\n"
        "  --flash-size BYTES     set physical capacity (fixed for ESP8285 profiles)\n"
        "  --flash-id HEX         set the 24-bit JEDEC flash ID\n"
        "  --flash-latency on|off measured flash timing from HWTEST18-21 (default on); off makes ROM flash calls instant\n"
        "  --ram-fill MODE        DRAM/IRAM after reset: random (default, seeded garbage like real RAM), random:SEED, or a byte such as 0 or 0xA5\n"
        "  --reset-clock N        CPU/APB clock before the guest programs the PLL: 52 (default, the chip's real reset clock) or 80 (for images that rely on the SDK having already set 80 MHz)\n"
        "  --flash-mhz N          flash clock 20, 26, 40 or 80 MHz instead of the image header's (a real NodeMCU read a 40m DIO image as ~20 MHz: 7.6 us per cache line)\n"
        "  --flash-bad-sector A[:ignore|:stuck]  test fault: the sector at A ignores erase/program (stuck: also stays busy 1 s); repeatable\n"
        "  --flash-qe MODE        ignore (default) or strict: with strict, quad reads/programs fail (bus reads 0xFF)\n"
        "                         unless the guest has set the flash QE bit, as on chips that need it\n"
        "  --net-profile FILE     opt-in image-bound Arduino 3.1.2 virtual station\n"
        "  --net-forward HOST:GUEST   forward a loopback TCP port to 10.0.2.15\n"
        "  --net-capture FILE     write raw Ethernet packets to a PCAP file\n"
        "  --net-host NAME=IP     override a guest DNS A record for a test server\n"
        "  --net-local            keep the guest on this host: other names resolve to 10.0.2.2\n"
        "                         and packets for any other network are dropped\n"
        "  --flash-out FILE       persist flash writes (config, OTA) to FILE\n"
        "  --power-cut N:BYTES    one-shot cut on the Nth program/erase, after BYTES (0=before, after=full)\n"
        "  --power-cut-stop       exit at the cut, before cold reboot (use --flash-out for the image)\n"
        "  --speed X              1 = real time (default), 0 = as fast as possible\n"
        "  --max-seconds S        stop after S seconds of emulated time\n"
        "  --sym-setup ADDR --sym-loop ADDR   count setup()/loop() entries (from the ELF)\n"
        "  --until-loops N        stop once loop() has run N times\n"
        "  --uart-log FILE        raw copy of everything the UARTs sent\n"
        "  --vcd FILE             export GPIO waveform as IEEE 1364 VCD (PulseView/GTKWave, 1 ns timescale)\n"
        "  --gpio-csv FILE        export timestamped GPIO edges as CSV (tick,time_ns,time_us,pin,level,mode)\n"
        "  --gpio-raw FILE        export bit-packed raw samples (1 byte per 8 samples per channel, zero waste)\n"
        "  --gpio-rate HZ         sample rate for --gpio-raw (default 1M) & downsampling VCD/CSV (e.g. 250k, 1M, 10M)\n"
        "  --gpio-vkz FILE        export the raw capture as compressed VKZ1 (see tools/vkz/README.md)\n"
        "  --gpio-vkz-chunk N     VKZ chunk size in frames, each chunk coded independently and streamed (default 65536; 0 = one chunk, written at exit)\n"
        "  --gpio-vkz-noreset     do not reset LRU/slots/LZ window at each chunk (header flag bit 0 = 0; default: reset)\n"
        "  --gpio-vkz-nocrc       leave out the per-chunk CRC32 (header flag bit 1 = 0)\n"
        "  --gpio-vkz-layout L    interleave (whole frames) or 8|16|32|64|128|256 samples per symbol, one channel at a time (default 8)\n"
        "  --gpio-pins LIST       monitor/export only listed GPIO pins/ranges (e.g. 2,4,5 or 12-15 or all);\n"
        "                         `used` = all, but raw/VKZ drop channels that never changed\n"
        "  --report FILE          JSON summary at exit\n"
        "  --flash-read-trace FILE log every 32-bit data load from the flash window: pc, offset, value in hex\n"
        "  --force-branches       always take conditional branches unless the target already ran (walks unseen code; use with --exec-trace)\n"
        "  --exec-trace FILE      write flash offsets of every executed instruction start (a code map; slows the run)\n"
        "  --indirect-trace FILE  write flash offsets of CALLX0/JX targets seen (code entry points a static scan misses)\n"
        "  --i2s-out FILE         write every I2S-transmitted 32-bit word (raw little-endian) to FILE\n"
        "  --usb-ls kbd|kbd+mouse simulate a USB low-speed keyboard (+ mouse) on D+ GPIO15 / D- GPIO0 (stdin: usbkey, usbmouse, usbstat)\n"
        "  --i2s-in FILE          feed FILE's 32-bit words to the I2S receiver (zeros after the end)\n"
        "  --gpio16-rst on|off    GPIO16 wired to RST (default on): the RTC timer wakes the chip from deep sleep;\n"
        "                         off: deep sleep lasts until a reset command\n"
        "  --icache on|off        flash cache model: miss stalls, Cache_Read_Disable unmaps flash (default on);\n"
        "                         off = flash always readable at 1 cycle per instruction\n"
        "  --icache-spi           route iCache & PROGMEM refills through the SPI0 flash chip model (+ GPIO6-11 waves); default on\n"
        "  --no-icache-spi        skip the SPI0 transfer on refills: fixed miss stall only (faster, no QE/deep-power-down effects)\n"
        "  --st7735-out FILE      save virtual HSPI ST7735 framebuffer as PPM\n"
        "  --st7735-dc PIN        ST7735 D/C GPIO pin (default 5)\n"
        "  --st7735-cs PIN        ST7735 CS GPIO pin (default 4, -1 = always active)\n"
        "  --st7735-size WxH      ST7735 resolution (default 128x128)\n"
        "  --st7735-mosi PIN      TFT bit-bang SPI MOSI GPIO pin (enables bit-bang bus)\n"
        "  --st7735-sck PIN       TFT bit-bang SPI SCK GPIO pin (enables bit-bang bus)\n"
        "  --st7735-rot DEG       TFT rotation: 0..3 or 90/180/270 (default 0)\n"
        "  --tft-controller NAME  TFT controller: st7735 (default), st7789, ili9341, ili9488, gc9a01, st7796\n"
        "  --tft-offset X,Y       glass position in the controller's frame memory (hardware model, e.g. 0,0 for a\n"
        "                         240x240 ST7789, 52,40 for a 135x240 one). Without it the window follows\n"
        "                         MADCTL MX/MY/MV like earlier versions\n"
        "  --tft-gram WxH         frame-memory size (default per controller: ST7735 132x162, ST7789/ILI9341 240x320,\n"
        "                         ILI9488/ST7796 320x480, GC9A01 240x240)\n"
        "  --tft-gram-init MODE   frame memory at power-on: random (per-unit noise, the same on every power-up,\n"
        "                         like real panels) or zero (black). Default: random with --tft-offset, else zero\n"
        "  --tft-gram-seed N      which unit's power-on noise (default 0x7F7135); implies random unless zero is set\n"
        "  --tft-flip MODE        glass glued mirrored: none (default), x, y, xy (before --st7735-rot)\n"
        "  --tft-bl PIN           backlight GPIO: screen dark unless driven active in the last 20 ms (PWM = lit)\n"
        "  --tft-bl-active LEVEL  backlight active level: high (default) or low\n"
        "  --ssd1306-controller N OLED controller: ssd1306 (default), sh1106, ssd1309\n"
        "  --ssd1306-scan MODE    OLED row scan (on by default): on, off (old snapshot picture) or the time of one\n"
        "                         64-row frame in us (default 9600 = about 104 Hz; the real row time is inferred)\n"
        "  --ssd1306-scan-out F   write the light of each 1/240 s slice of the scan to F (uint16 [h][w] per slice)\n"
        "  --ssd1306-out FILE     enable virtual I2C SSD1306 and save framebuffer as PPM\n"
        "  --ssd1306-bus MODE     SSD1306 bus: i2c (default), hspi, spi\n"
        "  --ssd1306-color NAME   SSD1306 color: yb|yellow+blue, white, blue, yellow\n"
        "  --ssd1306-sda PIN      SSD1306 I2C SDA GPIO pin (default 2)\n"
        "  --ssd1306-scl PIN      SSD1306 I2C SCL GPIO pin (default 12)\n"
        "  --ssd1306-addr HEX     SSD1306 7-bit I2C address (default 0x3C)\n"
        "  --ssd1306-mosi PIN     SSD1306 SPI MOSI GPIO pin\n"
        "  --ssd1306-sck PIN      SSD1306 SPI SCK GPIO pin\n"
        "  --ssd1306-dc PIN       SSD1306 SPI D/C GPIO pin\n"
        "  --ssd1306-cs PIN       SSD1306 SPI CS GPIO pin\n"
        "  --ssd1306-rot DEG      SSD1306 rotation: 0..3 or 90/180/270 (default 0)\n"
        "  --ssd1306-size WxH     SSD1306 resolution (default 128x64)\n"
        "  --hc595                enable 74HC595 shift register GPIO expander\n"
        "  --hc595-bus MODE       74HC595 bus: spi (bit-bang, default) or hspi\n"
        "  --hc595-data PIN       74HC595 DS/SER GPIO pin (default 13)\n"
        "  --hc595-clk PIN        74HC595 SHCP/SRCLK GPIO pin (default 14)\n"
        "  --hc595-latch PIN      74HC595 STCP/RCLK GPIO pin (default 15)\n"
        "  --hc595-oe PIN         74HC595 active-low OE pin (-1 = always on)\n"
        "  --hc595-count N        daisy-chained 74HC595 chips 1..4 (8..32 bits)\n"
        "  --pcf8574              enable PCF8574/PCF8574A I2C 8-bit GPIO expander\n"
        "  --pcf8574-sda PIN      PCF8574 I2C SDA GPIO pin (default 4)\n"
        "  --pcf8574-scl PIN      PCF8574 I2C SCL GPIO pin (default 5)\n"
        "  --pcf8574-addr HEX     PCF8574 7-bit I2C address (default 0x20)\n"
        "  --gui                  open live SDL2 display window (requires HAVE_SDL2 build)\n"
        "  --gui-mode MODE        GUI layout: auto, tft, oled, dual (default auto)\n"
        "  --gui-scale N          GUI integer pixel scale 1..12 (default 4)\n"
        "  --gui-fps N            GUI refresh rate 5..120 Hz (default 30)\n"
        "  --profile FILE         write PC sampling profile to FILE\n"
        "  --symmap FILE          load symbols from a linker .map or .elf (names for --line-profile, GUI)\n"
        "  --line-profile FILE    line counters: per address exec / data read / data write / flash (PROGMEM) iCache hit+miss,\n"
        "                         written to FILE at exit, plus FILE.sym (totals per symbol) when --symmap is given.\n"
        "                         Source lines: scripts/line_profile_src.py FILE fw.elf. Live: stdin `prof lines 1|0|reset|dump F|syms F`.\n"
        "                         See docs/USER-MANUAL.md, \"Line counters\"\n"
        "  --script FILE          load scripted pin/input commands from FILE\n"
        "  --calltrace FROM:TO    log call targets between virtual cycle range FROM:TO\n"
        "  --mmiotrace LO:HI      log MMIO accesses in hex address range LO:HI\n"
        "  --watch ADDR[=NAME]    watch execution at ADDR (optional label NAME)\n"
        "  --trace                enable instruction trace output\n"
        "  --lax-flash-80         80 MHz flash refills read right even without IO_MUX_CONF bit 8 (default: wrong words, measured on a real board)\n"
        "  --iomux-conf V         IO_MUX_CONF after the ROM (default 0x205 as read on a real board: bit 9 set = HSPI at full clock until firmware clears it)\n"
        "  --lax-uart-rx          host serial input reaches UART0 even when GPIO3 is not on U0RXD (default: dropped, as on the board)\n"
        "  --lax-gpio-in          GPIO_IN shows the level of pins that are not on their GPIO function too (default: they read 0, measured on a real board)\n"
        "  --lax-flash-hold       the flash ignores its HOLD input (GPIO9 low) even while its QE bit is clear (default: it stops answering, measured)\n"
        "  --lax-gpio16           GPIO16 output reaches the pin even with the pad function at 0 (default: reads 0, measured on a real board)\n"
        "  --hspi-clock-lost off  disable the inferred HSPI quirk: a CLOCK write is lost (reads 0) while HSPI CTRL is non-zero\n"
        "  --lax-hspi             no HSPI hardware quirks: ROM-left HSPI registers, lost first CLOCK write, TFT speed limit\n"
        "  --lax-non32            allow 8/16-bit loads/stores to IRAM or flash (default: raise EXCCAUSE 3 LoadStoreError like real silicon)\n"
        "  --no-stdin             do not read commands\n"
        "  --quiet                no event stream (stderr summary only)\n"
        "  --strict               stop at the first unimplemented ROM entry\n"
        "  -h, --help             show this help and exit\n");
    exit(code);
}

static void usage(void) { usage_exit(2); }

static int st7735_ctrl = TFT_CTRL_ST7735;
static int tft_off_x = 0, tft_off_y = 0, tft_gram_w = 0, tft_gram_h = 0, tft_flip = TFT_FLIP_NONE, tft_bl = -1;
static bool tft_win_fixed = false, tft_bl_low = false;
static int tft_gram_init = -1;   // -1 auto: noise with --tft-offset (hardware model), black otherwise
static uint32_t tft_gram_seed = TFT_GRAM_SEED_DEFAULT;

static int parse_tft_flip(const char *v)
{
    if (!strcmp(v, "x")) return TFT_FLIP_X;
    if (!strcmp(v, "y")) return TFT_FLIP_Y;
    if (!strcmp(v, "xy") || !strcmp(v, "yx")) return TFT_FLIP_XY;
    return TFT_FLIP_NONE;
}

#ifndef __EMSCRIPTEN__
// `--chip esp32` runs the classic ESP32 through esp32emu (src/esp32/, separate program with its own cycle model and
// profiler). The ESP8266 options that mean the same thing are translated; everything esp32emu knows is passed through.
// Returns only when the chip is not an ESP32 (-1), or on an error (exit code); otherwise it does not return.
static int esp32_handoff(int argc, char **argv)
{
    bool esp32 = false;
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--chip") && !strcmp(argv[i + 1], "esp32")) esp32 = true;
    if (!esp32) return -1;

    static const char *own[] = { "--elf", "--ms", "--cycles", "--serial-in", "--cpenable", "--flash-mode", "--flash-mhz", "--xtal",
        "--cycle-model", "--print-cycle-model", "--prof", "--prof-lines", "--prof-folded", "--prof-from", "--trace", "--stats-json",
        "-q", "-h", "--help", NULL };
    static const char *no_arg[] = { "--cpenable", "--print-cycle-model", "-q", "-h", "--help", NULL };
    char **nv = calloc((size_t)argc + 4, sizeof *nv);
    char ms[48];
    int n = 0;
    char self[1024] = "";
    snprintf(self, sizeof self, "%s", argv[0]);
    char *slash = strrchr(self, '/');
#ifdef _WIN32
    char *bs = strrchr(self, '\\');
    if (bs && (!slash || bs > slash)) slash = bs;
#endif
    char exe[1100];
    if (slash) { slash[1] = 0; snprintf(exe, sizeof exe, "%sesp32emu%s", self,
#ifdef _WIN32
        ".exe"
#else
        ""
#endif
    ); }
    else snprintf(exe, sizeof exe, "esp32emu");
    if (!nv) return 2;
    nv[n++] = exe;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        bool has_v = i + 1 < argc;
        if (!strcmp(a, "--chip")) { i++; continue; }
        if (!strcmp(a, "--flash") && has_v) { nv[n++] = argv[++i]; continue; }                       // the image is positional there
        if (!strcmp(a, "--symmap") && has_v) { nv[n++] = "--elf"; nv[n++] = argv[++i]; continue; }
        if (!strcmp(a, "--line-profile") && has_v) { nv[n++] = "--prof-lines"; nv[n++] = argv[++i]; continue; }
        if (!strcmp(a, "--max-seconds") && has_v) {
            snprintf(ms, sizeof ms, "%.3f", atof(argv[++i]) * 1000.0);
            nv[n++] = "--ms"; nv[n++] = ms; continue;
        }
        bool known = false, takes_arg = true;
        for (int k = 0; own[k]; k++) if (!strcmp(a, own[k])) known = true;
        for (int k = 0; no_arg[k]; k++) if (!strcmp(a, no_arg[k])) takes_arg = false;
        if (known) {
            nv[n++] = argv[i];
            if (takes_arg && has_v) nv[n++] = argv[++i];
            continue;
        }
        if (a[0] != '-') { nv[n++] = argv[i]; continue; }                                              // IMAGE
        if (!strcmp(a, "--gui"))
            fprintf(stderr, "esp8266emu: the SDL GUI shows an ESP8266 only; esp32emu has no display yet. Profile an ESP32 image with the web GUI "
                            "(gui/server.py, ESP32 cycle profile panel) or run `--chip esp32 --prof FILE`\n");
        else
            fprintf(stderr, "esp8266emu: option %s is not supported with --chip esp32 (see: esp32emu --help)\n", a);
        free(nv);
        return 2;
    }
    nv[n] = NULL;
    fflush(stdout);
#ifdef _WIN32
    int rc = (int)_spawnv(_P_WAIT, exe, (const char *const *)nv);
    if (rc == -1) { fprintf(stderr, "esp8266emu: cannot run %s: %s\n", exe, strerror(errno)); free(nv); return 2; }
    exit(rc);
#else
    execv(exe, nv);
    if (!slash) execvp("esp32emu", nv);
    fprintf(stderr, "esp8266emu: cannot run %s: %s (build it with `make esp32`)\n", exe, strerror(errno));
    free(nv);
    return 2;
#endif
}
#endif

int main(int argc, char **argv)
{
#ifndef __EMSCRIPTEN__
    { int rc = esp32_handoff(argc, argv); if (rc >= 0) return rc; }
#endif
    E.flash_latency = 1; // measured flash timing on by default
    E.dram_fill = -1;    // garbage RAM after reset, like real hardware
    uint32_t forced_size = 0, forced_id = 0;
    const char *network_profile = NULL, *network_capture = NULL;
    unsigned forwards[16][2], forward_count = 0, dns_count = 0;
    bool network_local = false;
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--flash") && v) { flash_path = v; i++; }
        else if (!strcmp(a, "--chip") && v) {
            selected_chip = chip_profile_find(v);
            if (!selected_chip) { fprintf(stderr, "unknown chip profile: %s\n", v); return 2; }
            i++;
        }
        else if (!strcmp(a, "--flash-size") && v) {
            forced_size = flash_option(v, a);
            if (!forced_size) { fprintf(stderr, "flash size must be greater than zero\n"); return 2; }
            i++;
        }
        else if (!strcmp(a, "--flash-id") && v) {
            forced_id = flash_option(v, a);
            if (!forced_id || forced_id > 0xffffffu) {
                fprintf(stderr, "flash ID must be a nonzero 24-bit value\n"); return 2;
            }
            i++;
        }
        else if (!strcmp(a, "--ram-fill") && v) {
            char *end;
            if (!strncmp(v, "random", 6) && (!v[6] || v[6] == ':')) {
                E.dram_fill = -1;
                E.ram_seed = v[6] ? strtoull(v + 7, &end, 0) : 0;
                if (v[6] && (!v[7] || *end)) { fprintf(stderr, "--ram-fill random:SEED needs a number\n"); return 2; }
            } else {
                unsigned long f = strtoul(v, &end, 0);
                if (!*v || *end || f > 255) { fprintf(stderr, "--ram-fill takes random, random:SEED or a byte (0..255)\n"); return 2; }
                E.dram_fill = (int16_t)f;
            }
            i++;
        }
        else if (!strcmp(a, "--flash-latency") && v) {
            if (!strcmp(v, "off")) E.flash_latency = 0;
            else if (!strcmp(v, "on")) E.flash_latency = 1;
            else { fprintf(stderr, "--flash-latency takes on or off\n"); return 2; }
            i++;
        }
        else if (!strcmp(a, "--reset-clock") && v) {
            int mhz = atoi(v);
            if (mhz != 52 && mhz != 80) { fprintf(stderr, "--reset-clock takes 52 or 80\n"); return 2; }
            clock_set_reset_khz((uint32_t)mhz * 1000u);
            i++;
        }
        else if (!strcmp(a, "--flash-mhz") && v) {
            int mhz = atoi(v);
            if (mhz != 20 && mhz != 26 && mhz != 40 && mhz != 80) { fprintf(stderr, "--flash-mhz takes 20, 26, 40 or 80\n"); return 2; }
            E.flash_mhz = mhz;
            i++;
        }
        else if (!strcmp(a, "--flash-bad-sector") && v) {
            char *end; uint32_t addr = (uint32_t)strtoul(v, &end, 0);
            bool stuck = *end == ':' && !strcmp(end + 1, "stuck");
            if (*end && !(*end == ':' && (stuck || !strcmp(end + 1, "ignore")))) { fprintf(stderr, "--flash-bad-sector expects ADDR[:ignore|:stuck]\n"); return 2; }
            if (flash_chip_add_bad_sector(addr, stuck)) { fprintf(stderr, "too many --flash-bad-sector\n"); return 2; }
            i++;
        }
        else if (!strcmp(a, "--flash-qe") && v) {
            if (!strcmp(v, "strict")) E.flash_qe_strict = true;
            else if (!strcmp(v, "ignore")) E.flash_qe_strict = false;
            else { fprintf(stderr, "--flash-qe takes ignore or strict\n"); return 2; }
            i++;
        }
        else if (!strcmp(a, "--net-profile") && v) { network_profile = v; i++; }
        else if (!strcmp(a, "--net-capture") && v) { network_capture = v; i++; }
        else if (!strcmp(a, "--net-local")) network_local = true;
        else if (!strcmp(a, "--net-host") && v) {
            const char *separator = strchr(v, '=');
            char name[254], error[128];
            if (!separator || separator == v || (size_t)(separator - v) >= sizeof name) {
                fprintf(stderr, "network host requires NAME=IP\n"); return 2;
            }
            memcpy(name, v, (size_t)(separator - v)); name[separator - v] = 0;
            if (!host_dns_add(name, separator + 1, error, sizeof error)) {
                fprintf(stderr, "network: %s\n", error); return 2;
            }
            dns_count++; i++;
        }
        else if (!strcmp(a, "--net-forward") && v) {
            char extra;
            if (forward_count == 16 || sscanf(v, "%u:%u%c", &forwards[forward_count][0],
                                               &forwards[forward_count][1], &extra) != 2) {
                fprintf(stderr, "network forwarding requires HOST_PORT:GUEST_PORT\n"); return 2;
            }
            forward_count++; i++;
        }
        else if (!strcmp(a, "--flash-out") && v) { flash_out = v; i++; }
        else if (!strcmp(a, "--power-cut") && v) {
            char operations[32], bytes[32], extra;
            if (sscanf(v, "%31[^:]:%31s%c", operations, bytes, &extra) != 2 ||
                !arm_power_cut(operations, bytes)) {
                fprintf(stderr, "--power-cut requires N:BYTES (N >= 1, BYTES >= 0 or after)\n");
                return 2;
            }
            i++;
        }
        else if (!strcmp(a, "--power-cut-stop")) power_cut_stop = true;
        else if (!strcmp(a, "--speed") && v) { speed = atof(v); i++; }
        else if (!strcmp(a, "--max-seconds") && v) { max_vsec = atof(v); i++; }
        else if (!strcmp(a, "--sym-setup") && v) { E.sym_setup = (uint32_t)strtoul(v, NULL, 0); i++; }
        else if (!strcmp(a, "--sym-loop") && v) { E.sym_loop = (uint32_t)strtoul(v, NULL, 0); i++; }
        else if (!strcmp(a, "--until-loops") && v) { until_loops = strtoull(v, NULL, 0); i++; }
        else if (!strcmp(a, "--uart-log") && v) { uart_log_path = v; i++; }
        else if (!strcmp(a, "--vcd") && v) { vcd_out_path = v; i++; }
        else if (!strcmp(a, "--gpio-csv") && v) { gpio_csv_path = v; i++; }
        else if (!strcmp(a, "--gpio-raw") && v) { gpio_raw_path = v; i++; }
        else if (!strcmp(a, "--gpio-vkz") && v) { gpio_vkz_path = v; i++; }
        else if (!strcmp(a, "--gpio-vkz-chunk") && v) { gpio_vkz_chunk = (size_t)strtoull(v, NULL, 10); i++; }
        else if (!strcmp(a, "--gpio-vkz-noreset")) vkz_reset = 0;
        else if (!strcmp(a, "--gpio-vkz-nocrc")) vkz_crc = 0;
        else if (!strcmp(a, "--gpio-vkz-layout") && v) {
            int w = !strcmp(v, "interleave") || !strcmp(v, "interleaved") ? 0 : atoi(v);
            if (w != 0 && w != 8 && w != 16 && w != 32 && w != 64 && w != 128 && w != 256) {
                fprintf(stderr, "error: invalid --gpio-vkz-layout '%s' (interleave, 8, 16, 32, 64, 128 or 256)\n", v);
                return 2;
            }
            vkz_layout = w; i++;
        }
        else if (!strcmp(a, "--gpio-rate") && v) {
            if (!gpio_parse_rate(v, &gpio_export_rate_hz)) {
                fprintf(stderr, "error: invalid --gpio-rate '%s' (expected 0..160M, e.g. 250k, 1M, 10MHz)\n", v);
                usage();
            }
            i++;
        }
        else if (!strcmp(a, "--gpio-pins") && v) {
            if (!gpio_parse_pin_mask(v, &g_gpio_pin_mask)) {
                fprintf(stderr, "error: invalid --gpio-pins spec '%s' (expected e.g. 2,4,5 or 12-15 or all)\n", v);
                usage();
            }
            i++;
        }
        else if (!strcmp(a, "--report") && v) { report_path = v; i++; }
        else if (!strcmp(a, "--flash-read-trace") && v) { E.frtrace = fopen(v, "w"); i++; }
        else if (!strcmp(a, "--force-branches")) { E.fbr = (uint8_t *)1; if (!E.xtrace) E.xtrace = calloc(0x20000, 1); }
        else if (!strcmp(a, "--exec-trace") && v) { xtrace_path = v; E.xtrace = calloc(0x20000, 1); E.xfrom = calloc(0x100000, 4); i++; }
        else if (!strcmp(a, "--indirect-trace") && v) { itrace_path = v; E.itrace = calloc(0x10000, 1); i++; }
        else if (!strcmp(a, "--i2s-out") && v) { if (!i2s_open_out_file(v)) { fprintf(stderr, "cannot open %s\n", v); return 2; } i++; }
        else if (!strcmp(a, "--i2s-in") && v) { if (!i2s_open_in_file(v)) { fprintf(stderr, "cannot open %s\n", v); return 2; } i++; }
        else if (!strcmp(a, "--usb-ls") && v) {      // simulated USB low-speed keyboard (+ mouse) on D+ GPIO15 / D- GPIO0
            usb_ls_cfg_t uc = { 1, 15, 0, strstr(v, "mouse") != NULL };
            soc_usb_ls_config(&uc); i++;
        }
        else if (!strcmp(a, "--usb-ls-pins") && v) {  // DP,DM
            int dp = 15, dm = 0; sscanf(v, "%d,%d", &dp, &dm);
            usb_ls_cfg_t uc = { 1, dp, dm, 1 }; soc_usb_ls_config(&uc); i++;
        }
        else if (!strcmp(a, "--gpio16-rst") && v) { E.rtc_unwired = !strcmp(v, "off"); i++; }
        else if (!strcmp(a, "--icache") && v) { IC.model = strcmp(v, "off") != 0; i++; }
        else if (!strcmp(a, "--icache-spi")) { IC.model = 1; IC.spi_emu = 1; }
        else if (!strcmp(a, "--no-icache-spi")) IC.spi_emu = 0;
        else if (!strcmp(a, "--tft-controller") && v) { st7735_ctrl = !strcmp(v,"st7796") ? TFT_CTRL_ST7796 : !strcmp(v,"gc9a01") ? TFT_CTRL_GC9A01 : !strcmp(v,"ili9488") ? TFT_CTRL_ILI9488 : !strcmp(v,"ili9341") ? TFT_CTRL_ILI9341 : !strcmp(v,"st7789") ? TFT_CTRL_ST7789 : TFT_CTRL_ST7735; i++; }
        else if (!strcmp(a, "--ssd1306-controller") && v) { ssd1306_ctrl = !strcmp(v,"sh1106") ? SSD_CTRL_SH1106 : !strcmp(v,"ssd1309") ? SSD_CTRL_SSD1309 : SSD_CTRL_SSD1306; ssd1306_enable = true; i++; }
        else if (!strcmp(a, "--st7735-out") && v) { st7735_out_path = v; i++; }
        else if (!strcmp(a, "--st7735-dc") && v) { st7735_dc = atoi(v); i++; }
        else if (!strcmp(a, "--st7735-cs") && v) { st7735_cs = atoi(v); i++; }
        else if (!strcmp(a, "--st7735-size") && v) { sscanf(v, "%dx%d", &st7735_w, &st7735_h); i++; }
        else if (!strcmp(a, "--ssd1306-scan") && v) { soc_ssd1306_set_scan(!strcmp(v, "off") ? 0.0 : !strcmp(v, "on") ? 9600.0 : atof(v)); i++; }
        else if (!strcmp(a, "--ssd1306-scan-out") && v) { soc_ssd1306_set_scan_out(v); ssd1306_enable = true; i++; }
        else if (!strcmp(a, "--ssd1306-out") && v) { ssd1306_out_path = v; ssd1306_enable = true; i++; }
        else if (!strcmp(a, "--ssd1306-sda") && v) { ssd1306_sda = atoi(v); ssd1306_enable = true; i++; }
        else if (!strcmp(a, "--ssd1306-scl") && v) { ssd1306_scl = atoi(v); ssd1306_enable = true; i++; }
        else if (!strcmp(a, "--ssd1306-addr") && v) { ssd1306_addr = (int)strtol(v, NULL, 0); ssd1306_enable = true; i++; }
        else if (!strcmp(a, "--st7735-mosi") && v) { st7735_mosi = atoi(v); st7735_bus = ST_BUS_BITBANG; i++; }
        else if (!strcmp(a, "--st7735-sck") && v) { st7735_sck = atoi(v); st7735_bus = ST_BUS_BITBANG; i++; }
        else if (!strcmp(a, "--tft-offset") && v) {
            if (sscanf(v, "%d,%d", &tft_off_x, &tft_off_y) != 2 && sscanf(v, "%dx%d", &tft_off_x, &tft_off_y) != 2) usage();
            tft_win_fixed = true; i++;
        }
        else if (!strcmp(a, "--tft-gram") && v) { if (sscanf(v, "%dx%d", &tft_gram_w, &tft_gram_h) != 2) usage(); i++; }
        else if (!strcmp(a, "--tft-flip") && v) { tft_flip = parse_tft_flip(v); i++; }
        else if (!strcmp(a, "--tft-gram-init") && v) { tft_gram_init = !strcmp(v, "zero") ? 0 : !strcmp(v, "random") ? 1 : -1; i++; }
        else if (!strcmp(a, "--tft-gram-seed") && v) { tft_gram_seed = (uint32_t)strtoul(v, NULL, 0); if (tft_gram_init < 0) tft_gram_init = 1; i++; }
        else if (!strcmp(a, "--tft-bl") && v) { tft_bl = atoi(v); i++; }
        else if (!strcmp(a, "--tft-bl-active") && v) { tft_bl_low = !strcmp(v, "low"); i++; }
        else if (!strcmp(a, "--st7735-rot") && v) { int r = atoi(v); st7735_rot = (r >= 90 ? (r / 90) : r) & 3; i++; }
        else if (!strcmp(a, "--ssd1306-size") && v) { sscanf(v, "%dx%d", &ssd1306_w, &ssd1306_h); ssd1306_enable = true; i++; }
        else if (!strcmp(a, "--ssd1306-bus") && v) {
            if (!strcmp(v, "i2c")) ssd1306_bus = SSD_BUS_I2C;
            else if (!strcmp(v, "hspi")) ssd1306_bus = SSD_BUS_HSPI;
            else if (!strcmp(v, "spi")) ssd1306_bus = SSD_BUS_BITBANG_SPI;
            else { fprintf(stderr, "unknown --ssd1306-bus: %s (expected i2c|hspi|spi)\n", v); return 2; }
            ssd1306_enable = true; i++;
        }
        else if (!strcmp(a, "--ssd1306-color") && v) {
            if (!strcmp(v, "yb") || !strcmp(v, "yellow+blue")) ssd1306_color = SSD_COLOR_YELLOW_BLUE;
            else if (!strcmp(v, "white")) ssd1306_color = SSD_COLOR_WHITE;
            else if (!strcmp(v, "blue")) ssd1306_color = SSD_COLOR_BLUE;
            else if (!strcmp(v, "yellow")) ssd1306_color = SSD_COLOR_YELLOW;
            else { fprintf(stderr, "unknown --ssd1306-color: %s (expected yb|white|blue|yellow)\n", v); return 2; }
            ssd1306_enable = true; i++;
        }
        else if (!strcmp(a, "--ssd1306-mosi") && v) { ssd1306_mosi = atoi(v); ssd1306_enable = true; i++; }
        else if (!strcmp(a, "--ssd1306-sck") && v) { ssd1306_sck = atoi(v); ssd1306_enable = true; i++; }
        else if (!strcmp(a, "--ssd1306-dc") && v) { ssd1306_dc = atoi(v); ssd1306_enable = true; i++; }
        else if (!strcmp(a, "--ssd1306-cs") && v) { ssd1306_cs = atoi(v); ssd1306_enable = true; i++; }
        else if (!strcmp(a, "--ssd1306-rot") && v) { int r = atoi(v); ssd1306_rot = (r >= 90 ? (r / 90) : r) & 3; ssd1306_enable = true; i++; }
        else if (!strcmp(a, "--hc595")) { hc595_enable = true; }
        else if (!strcmp(a, "--hc595-bus") && v) {
            if (!strcmp(v, "spi")) hc595_bus = HC595_BUS_SPI;
            else if (!strcmp(v, "hspi")) hc595_bus = HC595_BUS_HSPI;
            else { fprintf(stderr, "unknown --hc595-bus: %s (expected spi|hspi)\n", v); return 2; }
            hc595_enable = true; i++;
        }
        else if (!strcmp(a, "--hc595-data") && v) { hc595_data = atoi(v); hc595_enable = true; i++; }
        else if (!strcmp(a, "--hc595-clk") && v) { hc595_clk = atoi(v); hc595_enable = true; i++; }
        else if (!strcmp(a, "--hc595-latch") && v) { hc595_latch = atoi(v); hc595_enable = true; i++; }
        else if (!strcmp(a, "--hc595-oe") && v) { hc595_oe = atoi(v); hc595_enable = true; i++; }
        else if (!strcmp(a, "--hc595-count") && v) { hc595_count = atoi(v); hc595_enable = true; i++; }
        else if (!strcmp(a, "--pcf8574")) { pcf8574_enable = true; }
        else if (!strcmp(a, "--pcf8574-sda") && v) { pcf8574_sda = atoi(v); pcf8574_enable = true; i++; }
        else if (!strcmp(a, "--pcf8574-scl") && v) { pcf8574_scl = atoi(v); pcf8574_enable = true; i++; }
        else if (!strcmp(a, "--pcf8574-addr") && v) { pcf8574_addr = (int)strtol(v, NULL, 0); pcf8574_enable = true; i++; }
        else if (!strcmp(a, "--gui")) gui_enable = true;
        else if (!strcmp(a, "--gui-scale") && v) { gui_scale = atoi(v); i++; }
        else if (!strcmp(a, "--gui-fps") && v) { gui_fps = atoi(v); i++; }
        else if (!strcmp(a, "--gui-mode") && v) {
            if (!strcmp(v, "auto")) gui_mode = GUI_MODE_AUTO;
            else if (!strcmp(v, "tft")) gui_mode = GUI_MODE_TFT;
            else if (!strcmp(v, "oled")) gui_mode = GUI_MODE_OLED;
            else if (!strcmp(v, "dual")) gui_mode = GUI_MODE_DUAL;
            else { fprintf(stderr, "unknown --gui-mode: %s (expected auto|tft|oled|dual)\n", v); return 2; }
            i++;
        }
        else if (!strcmp(a, "--profile") && v) { profile_path = v; i++; }
        else if (!strcmp(a, "--symmap") && v) { char err[128] = ""; if (emu_sym_load_map(v, err, sizeof err) < 0) { fprintf(stderr, "--symmap %s: %s\n", v, err); return 2; } i++; }
        else if (!strcmp(a, "--line-profile") && v) { line_profile_path = v; line_prof_set_active(true); i++; }
        else if (!strcmp(a, "--script") && v) { load_script(v); i++; }
        else if (!strcmp(a, "--calltrace") && v) { unsigned long long f = 0, t = 0; sscanf(v, "%llu:%llu", &f, &t); E.ctrace_from = f; E.ctrace_to = t; E.ctrace = 1; i++; }
        else if (!strcmp(a, "--mmiotrace") && v) { unsigned long lo = 0, hi = 0; sscanf(v, "%lx:%lx", &lo, &hi); E.mtrace_lo = (uint32_t)lo; E.mtrace_hi = (uint32_t)hi; i++; }
        else if (!strcmp(a, "--watch") && v) { char nm[96] = "fn"; uint32_t ad = (uint32_t)strtoul(v, NULL, 0); const char *eq = strchr(v, '='); if (eq) snprintf(nm, sizeof nm, "%s", eq + 1); watch_add(ad, nm); i++; }
        else if (!strcmp(a, "--no-stdin")) stdin_live = 0;
        else if (!strcmp(a, "--quiet")) quiet = 1;
        else if (!strcmp(a, "--strict")) E.strict = true;
        else if (!strcmp(a, "--trace")) E.trace = true;
        else if (!strcmp(a, "--lax-non32")) E.lax_non32 = true;
        else if (!strcmp(a, "--lax-flash-80")) E.lax_flash80 = true;
        else if (!strcmp(a, "--lax-gpio16")) E.lax_gpio16 = true;
        else if (!strcmp(a, "--lax-gpio-in")) E.lax_gpio_in = true;
        else if (!strcmp(a, "--lax-flash-hold")) E.lax_flash_hold = true;
        else if (!strcmp(a, "--lax-uart-rx")) E.lax_uart_rx = true;
        else if (!strcmp(a, "--lax-hspi")) E.lax_hspi = true;
        else if (!strcmp(a, "--hspi-clock-lost") && v) { E.hspi_clock_lost = !strcmp(v, "off"); i++; }
        else if (!strcmp(a, "--iomux-conf") && v) { E.iomux_conf_reset = (uint32_t)strtoul(v, NULL, 0); E.iomux_conf_set = true; i++; }
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) { usage_exit(0); }
        else usage();
    }
    if (power_cut_stop && !flash_out) {
        fprintf(stderr, "--power-cut-stop requires --flash-out FILE\n");
        return 2;
    }
    g_forced_flash_size = forced_size;
    g_forced_flash_id = forced_id;
#ifdef HAVE_SDL2
    if (!flash_path && !gui_enable) { gui_enable = true; stdin_live = 0; }
#endif
    if (!flash_path && !gui_enable) usage();
    if (flash_path) {
        char lerr[256] = "";
        FILE *tf = fopen(flash_path, "rb");
        uint8_t mag[4] = {0};
        bool is_elf = (tf && fread(mag, 1, 4, tf) == 4 && mag[0] == 0x7Fu && mag[1] == 'E' && mag[2] == 'L' && mag[3] == 'F');
        if (tf) fclose(tf);
        if (is_elf) {
            if (!emu_load_firmware(flash_path, 0, false, lerr, sizeof lerr)) {
                fprintf(stderr, "cannot load ELF %s: %s\n", flash_path, lerr);
                return 2;
            }
        } else {
            load_flash(forced_size, forced_id);
            firmware_loaded = true;
            set_firmware_basename(flash_path);
        }
    }
    if (!network_profile && (network_capture || forward_count || dns_count || network_local)) {
        fprintf(stderr, "network options require --net-profile\n"); return 2;
    }
    if (network_profile) {
        char error[256];
        if (!isfinite(speed) || speed <= 0) {
            fprintf(stderr, "live networking requires a positive --speed (use 1)\n"); return 2;
        }
        if (!net_profile_load(network_profile, error, sizeof error) ||
            !host_net_open(network_capture, error, sizeof error)) {
            fprintf(stderr, "network: %s\n", error); return 2;
        }
        if (network_local) {     // names without an override lead to this host, nothing else leaves
            if (!host_dns_set_fallback("10.0.2.2", error, sizeof error)) {
                fprintf(stderr, "network: %s\n", error); return 2;
            }
            host_net_set_local_only();
        }
        for (unsigned i = 0; i < forward_count; i++)
            if (!host_net_forward(forwards[i][0], forwards[i][1], error, sizeof error)) {
                fprintf(stderr, "network: %s\n", error); return 2;
            }
    }
    if (uart_log_path) uart_log = fopen(uart_log_path, "wb");
    {
        st7735_cfg_t stc = {
            .enabled = true, .bus_mode = st7735_bus,
            .dc_pin = st7735_dc, .cs_pin = st7735_cs,
            .mosi_pin = st7735_mosi, .sck_pin = st7735_sck,
            .w = st7735_w, .h = st7735_h, .rotation = st7735_rot,
            .controller = st7735_ctrl,
            .panel_bgr = (st7735_ctrl != TFT_CTRL_ST7789),
            .panel_inv = (st7735_ctrl == TFT_CTRL_ST7789 || st7735_ctrl == TFT_CTRL_GC9A01),
            .window_fixed = tft_win_fixed, .x_off = tft_off_x, .y_off = tft_off_y,
            .gram_w = tft_gram_w, .gram_h = tft_gram_h, .flip = tft_flip,
            .bl_pin = tft_bl, .bl_active_low = tft_bl_low,
            .gram_random = (tft_gram_init < 0) ? tft_win_fixed : (tft_gram_init != 0), .gram_seed = tft_gram_seed
        };
        soc_st7735_config_ex(&stc);
        ssd1306_cfg_t ssd = {
            .enabled = ssd1306_enable, .bus_mode = ssd1306_bus,
            .sda_pin = ssd1306_sda, .scl_pin = ssd1306_scl, .addr = (uint8_t)ssd1306_addr,
            .mosi_pin = ssd1306_mosi, .sck_pin = ssd1306_sck, .dc_pin = ssd1306_dc, .cs_pin = ssd1306_cs,
            .w = ssd1306_w, .h = ssd1306_h, .color_mode = ssd1306_color, .rotation = ssd1306_rot,
            .controller = ssd1306_ctrl
        };
        soc_ssd1306_config_ex(&ssd);
        hc595_cfg_t hc = {
            .enabled = hc595_enable, .bus_mode = hc595_bus,
            .data_pin = hc595_data, .clk_pin = hc595_clk,
            .latch_pin = hc595_latch, .oe_pin = hc595_oe, .count = hc595_count
        };
        soc_hc595_config(&hc);
        pcf8574_cfg_t pcf = {
            .enabled = pcf8574_enable, .sda_pin = pcf8574_sda,
            .scl_pin = pcf8574_scl, .addr = (uint8_t)(pcf8574_addr & 0x7F)
        };
        soc_pcf8574_config(&pcf);
    }
    if (gui_enable) {
        watch_pins = watch_serial = watch_buzz = watch_net = false;
#ifdef HAVE_SDL2
        if (!gui_init(gui_mode, gui_scale, gui_fps, "esp8266emu")) return 2;
#else
        fprintf(stderr, "--gui requires an SDL2 build (run 'make gui' or 'build-win.bat' with SDL2 installed)\n");
        return 2;
#endif
    }
    rom_init();
    wall_ref_ns = stat_ns_ref = wall_ns();

    int code = setjmp(E.reset_jmp);
    switch (code) {
    case RJ_FLASH_CUT:
        report_power_cut();
        if (power_cut_stop) {
            if (flash_out && E.flash_dirty) return 2; // cut image could not be saved
            longjmp(E.reset_jmp, RJ_QUIT);
        }
        /* fall through */
    case 0:
    case RJ_POWER:
        if (!firmware_loaded) { idle_gui_loop(); break; }
        E.reset_reason = 1; soc_power_on(); E.tick_epoch = E.tick; E.cycles = 0; break;
    case RJ_IDLE:
        idle_gui_loop();
        break;
    case RJ_EXT:
        E.reset_reason = 2; soc_reset(true); E.tick_epoch = E.tick; E.cycles = 0; break;
    case RJ_DEEPSLEEP:
        deep_sleep();                           // returns when the RTC timer wakes the chip
        E.reset_reason = 2;                     // GPIO16 -> RST pulse: the ROM reports an external reset
        soc_reset(true); E.tick_epoch = E.tick; E.cycles = 0; break;
    case RJ_SOFT:
        break;                                  // jump to the reset vector: peripherals and RAM keep their state
    case RJ_WDT:
        E.reset_reason = 4; soc_reset(true); E.tick_epoch = E.tick; E.cycles = 0; break;
    case RJ_HALT:
        halted_loop();
        break;
    case RJ_QUIT:
    default:
        flush_uart();
        save_flash();
        write_report(halt_msg[0] ? "halt" : "quit");
        if (st7735_out_path) {
            size_t l = strlen(st7735_out_path);
            if (l >= 4 && !strcmp(st7735_out_path + l - 4, ".png")) soc_st7735_save_png(st7735_out_path);
            else soc_st7735_save_ppm(st7735_out_path);
        }
        if (ssd1306_out_path) {
            size_t l = strlen(ssd1306_out_path);
            if (l >= 4 && !strcmp(ssd1306_out_path + l - 4, ".png")) soc_ssd1306_save_png(ssd1306_out_path);
            else soc_ssd1306_save_ppm(ssd1306_out_path);
        }
        prof_dump();
        if (line_profile_path) {
            line_prof_dump(line_profile_path);
            if (emu_sym_count() > 0) {
                char sp[1100];
                snprintf(sp, sizeof sp, "%s.sym", line_profile_path);
                line_prof_dump_symbols(sp);
            }
        }
        gpio_export_close(E.tick);
        fflush(stdout);
        if (quiet) fprintf(stderr, "end: stage %s, %llu us virtual, %llu insn, loop() %llu, loop task %u\n",
                           stage_name(E.stage), (unsigned long long)now_us(), (unsigned long long)(E.cycles - E.boot_cycles),
                           (unsigned long long)E.loop_calls, E.loop_dispatches);
        {
            bool failed = net_profile_requested() && halt_msg[0];
#ifdef HAVE_SDL2
            if (gui_enable) gui_shutdown();
#endif
            net_profile_close();
            host_net_close();
            if (power_cut_stop && !power_cut_triggered) {
                fprintf(stderr, "power cut was not reached\n");
                return 2;
            }
            return failed ? 1 : 0;
        }
    }
    E.boot_count++;
    net_profile_reset(E.boot_count);
    E.call_depth = 0;
    E.fault_jmp = NULL;
    E.boot_cycles = E.cycles;
    // A rapid watchdog reset must not postpone host I/O and --max-seconds forever.
    if (code != RJ_WDT) E.slice_end = E.tick + 160000;
    cpu_fetch_invalidate();
    static bool gpio_export_opened = false;
    if ((vcd_out_path || gpio_csv_path || gpio_raw_path || gpio_vkz_path) && !gpio_export_opened) {
        gpio_export_opened = true;
        uint32_t init_lv = 0;
        for (int p = 0; p <= 16; p++) { int lv = 0; char m = 0; soc_pin_state(p, &lv, &m); if (lv) init_lv |= (1u << p); }
        int hc_bits = 0; bool hc_oe = true; uint32_t hc_init = 0;
        if (soc_hc595_is_enabled()) hc_init = soc_hc595_outputs(&hc_bits, &hc_oe);
        bool pcf_en = soc_pcf8574_is_enabled();
        uint8_t pcf_init = pcf_en ? soc_pcf8574_state(NULL, NULL, NULL) : 0xFFu;
        gpio_export_set_vkz(gpio_vkz_path, gpio_vkz_chunk);
        gpio_export_set_ext(hc_bits, hc_init, hc_oe, pcf_en, pcf_init);
        if (!gpio_export_open(vcd_out_path, gpio_csv_path, gpio_raw_path, g_gpio_pin_mask, gpio_export_rate_hz, init_lv)) return 2;
    }
    if (code != RJ_SOFT) emit_pins(1);
    rom_boot();
    cpu_run(0);
    return 0;
}

void emu_watchdog_reset(void)
{
    longjmp(E.reset_jmp, RJ_WDT);
}

#ifdef __EMSCRIPTEN__
static void wasm_do_boot(int reason)
{
    E.reset_reason = reason;
    if (reason == 1) {
        soc_power_on();
    } else if (reason == 2 || reason == 4) {
        soc_reset(true);
    }
    if (reason != 3) {
        E.tick_epoch = E.tick;
        E.cycles = 0;
    }
    E.boot_count++;
    E.call_depth = 0;
    E.fault_jmp = NULL;
    E.boot_cycles = E.cycles;
    if (reason != 4) E.slice_end = E.tick + 160000;
    cpu_fetch_invalidate();
    if (reason != 3) emit_pins(1);
    rom_boot();
}

EMSCRIPTEN_KEEPALIVE
int wasm_boot_mem(const uint8_t *data, uint32_t len, uint32_t forced_size)
{
    if (!data || len < 16 || data[0] != 0xE9) return -1;
    static const uint32_t sizes[16] = {
        512*1024, 256*1024, 1024*1024, 2*1024*1024, 4*1024*1024, 2*1024*1024, 4*1024*1024, 4*1024*1024,
        8*1024*1024, 16*1024*1024, 4*1024*1024, 4*1024*1024, 4*1024*1024, 4*1024*1024, 4*1024*1024, 4*1024*1024
    };
    uint32_t fsize = forced_size ? forced_size : sizes[(data[3] >> 4) & 0xF];
    if (fsize < len) {
        fsize = 1024 * 1024;
        while (fsize < len && fsize < 16 * 1024 * 1024) fsize <<= 1;
    }
    flash_pages_invalidate();
    free(E.flash);
    E.flash = malloc(fsize + 8);
    if (!E.flash) return -2;
    memset(E.flash, 0xFF, fsize + 8);
    memcpy(E.flash, data, len);
    E.flash_size = fsize;
    E.flash_latency = 1; // measured flash timing, same default as the native CLI
    E.dram_fill = -1;    // garbage RAM after reset, like real hardware
    int cap = 0; while ((1u << cap) < fsize) cap++;
    E.flash_id = 0xEFu | (0x40u << 8) | ((uint32_t)cap << 16);
    E.chip_profile = selected_chip ? selected_chip : chip_profile_find("esp8266");
    E.boot_count = 0;
    E.flash_cut_remaining = 0;
    E.flash_cut_fired = false;
    E.tick = 0;
    E.cycles = 0;
    E.loop_calls = 0;
    E.loop_total = 0;
    E.loop_dispatches = 0;
    E.setup_calls = 0;
    halt_msg[0] = 0;
    quiet = 0;
    stdin_live = 0;
    gui_enable = false;
    speed = 1.0;
    firmware_loaded = true;
    wasm_halted = 0;
    rom_init();
    wall_ref_ns = stat_ns_ref = last_out_ns = last_stat_ns = wall_ns();
    tick_ref = 0;
    wasm_do_boot(1);
    flush_uart();
    fflush(stdout);
    return 0;
}

EMSCRIPTEN_KEEPALIVE
int wasm_step(int max_slices)
{
    if (!firmware_loaded) return 2;
    if (wasm_halted) return 1;
    if (emu_paused) {
        if (dbg_dirty) { dbg_dirty = false; emit_dbg(); }
        flush_uart();
        fflush(stdout);
        return 0;
    }
    if (max_slices < 1) max_slices = 1;
    int code = setjmp(E.reset_jmp);
    switch (code) {
    case 0:
        break;
    case RJ_FLASH_CUT:
        report_power_cut();
        /* fall through */
    case RJ_POWER:
        wasm_do_boot(1);
        break;
    case RJ_EXT:
        wasm_do_boot(2);
        break;
    case RJ_SOFT:
        wasm_do_boot(3);
        break;
    case RJ_WDT:
        wasm_do_boot(4);
        break;
    case RJ_DEEPSLEEP:
        soc_reset(true);
        if (E.sleep_wake_tick == UINT64_MAX) { wasm_halted = 1; return 1; }   // asleep until a reset command
        E.tick = E.sleep_wake_tick;
        wasm_do_boot(2);
        break;
    case RJ_HALT:
        ev_stage(STAGE_HALTED);
        flush_uart();
        fflush(stdout);
        wasm_halted = 1;
        return 1;
    case RJ_QUIT:
    default:
        flush_uart();
        fflush(stdout);
        return 2;
    }
    wasm_slices_left = max_slices;
    E.wasm_yield = 0;
    cpu_run(0);
    flush_uart();
    fflush(stdout);
    return wasm_halted ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE
void wasm_cmd(const char *line)
{
    if (!line || !line[0]) return;
    char buf[2048];
    snprintf(buf, sizeof buf, "%s", line);
    int code = setjmp(E.reset_jmp);
    if (code == 0) {
        handle_command(buf);
    } else if (code == RJ_POWER || code == RJ_FLASH_CUT) {
        if (code == RJ_FLASH_CUT) report_power_cut();
        wasm_halted = 0;
        wasm_do_boot(1);
    } else if (code == RJ_EXT) {
        wasm_halted = 0;
        wasm_do_boot(2);
    } else if (code == RJ_SOFT) {
        wasm_halted = 0;
        wasm_do_boot(3);
    } else if (code == RJ_WDT) {
        wasm_halted = 0;
        wasm_do_boot(4);
    }
    flush_uart();
    fflush(stdout);
}

// Code map for the flasher's "shift around bad sectors": call wasm_trace_start() before wasm_boot_mem(), step the emulator, then read the
// two bitmaps (which 0: executed instruction starts, 1: flash offsets loaded as window pointers; one bit per byte offset, 128 KiB each).
EMSCRIPTEN_KEEPALIVE
void wasm_trace_start(void)
{
    free(E.xtrace); free(E.frptr);
    E.xtrace = calloc(0x20000, 1);
    E.frptr = calloc(0x20000, 1);
}

EMSCRIPTEN_KEEPALIVE
uintptr_t wasm_trace_ptr(int which)
{
    return which ? (uintptr_t)E.frptr : (uintptr_t)E.xtrace;
}

EMSCRIPTEN_KEEPALIVE
uint32_t wasm_trace_us(void)
{
    return (uint32_t)total_us();
}

EMSCRIPTEN_KEEPALIVE
void wasm_trace_stop(void)
{
    free(E.xtrace); free(E.frptr);
    E.xtrace = NULL; E.frptr = NULL;
}

EMSCRIPTEN_KEEPALIVE
uintptr_t wasm_flash_ptr(void)
{
    return (uintptr_t)E.flash;
}

EMSCRIPTEN_KEEPALIVE
uint32_t wasm_flash_size(void)
{
    return E.flash_size;
}
#endif
