// esp32emu: classic ESP32 (PRO CPU) runner with a cycle cost model and profiler.
#include "esp32.h"
#include "x32_internal.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "emu.h"

extern int x32_flash_mode_override;
#include "components/esp32_spi.h"
#include "components/esp32_periph.h"
int x32_display_option(const char *name, const char *val, st7735_cfg_t *cfg, int *bus);
void x32_display_attach(st7735_cfg_t *cfg, int bus);
void x32_display_finish(void);
int x32_oled_option(const char *name, const char *val);
void x32_oled_attach(void);
void x32_oled_finish(void);

static void usage(int code)
{
    fprintf(code ? stderr : stdout,
        "usage: esp32emu [options] IMAGE\n"
        "  IMAGE                 flash image (bootloader at 0x1000 + partition table), app image (0xE9..., placed at 0x10000) or ELF\n"
        "  --elf FILE            symbols for the profiler and messages (default: IMAGE when it is an ELF)\n"
        "  --ms N                stop after N ms of emulated time (default 10000)\n"
        "  --cycles N            stop after N CPU cycles\n"
        "  --serial-in TEXT      bytes for UART0 RX (\\n, \\r and \\xHH escapes)\n"
        "  --wdt on|off          watchdog resets reboot the chip with the ROM banner (default on); off ignores them\n"
        "  --cpenable            start with CPENABLE = 1 (FPU on). Default 0: the bootloader is not known to enable it\n"
        "  --flash-mode M        qio | qout | dio | dout: override the image header for cache refill timing\n"
        "  --flash-mhz N         flash SPI clock for cache refills (default: from the image header)\n"
        "  --psram SIZE          add PSRAM at 0x3F800000 through the cache: bytes, or N with K/M suffix (max 4M)\n"
        "  --psram-mhz N         PSRAM SPI clock for cache refills and stores (40 or 80, default 40)\n"
        "  --xtal N              crystal MHz (default 40)\n"
        "  --flash-fixed         flash SPI clock stays at the header value when APB changes (default: it follows APB, as a fixed SPI divider does)\n"
        "  --rc8m-khz N          RC fast clock in kHz (default 8500, +-5%% per chip): CPU/APB when SOC_CLK_SEL = 2\n"
        "  --cycle-model FILE    load cost table overrides ('name value' lines); --print-cycle-model shows the table\n"
        "  --prof FILE           per-function cycles (self, inclusive, calls, CPI, stalls by cause); the APP CPU, if it ran, goes to FILE.app\n"
        "  --prof-lines FILE     per-instruction-address cycles\n"
        "  --prof-folded FILE    call stacks with cycles (flamegraph.pl / speedscope 'folded' format)\n"
        "  --prof-from SYMBOL    start profiling when PC first reaches SYMBOL (e.g. loop); default: from the entry\n"
        "  --trace N             print the first N instructions to stderr\n"
        "  --stats-json FILE     write the run summary as JSON\n"
        "  --tft-spi BUS         attach an SPI TFT to hspi (SPI2) or vspi (SPI3); needs the options below\n"
        "  --tft-controller C    st7735 (default), st7789, ili9341, ili9488, gc9a01, st7796\n"
        "  --tft-size WxH        panel size (default 128x128)\n"
        "  --tft-dc PIN          data/command GPIO (default 2); --tft-cs PIN chip select GPIO (default none: always selected)\n"
        "  --tft-offset X,Y      glass position in the controller's frame memory\n"
        "  --tft-out FILE.png    write the screen at the end of the run\n"
        "  --uart1-in TEXT       bytes on UART1 RX (same escapes as --serial-in), one per frame time; --uart1-in-ms N: first byte N ms from start (default 0)\n"
        "  --uart1-out FILE      bytes UART1 transmits (also what UHCI0 DMA sends)\n"
        "  --oled-i2c SDA,SCL[,ADDR]  SSD1306 on bit-banged I2C GPIO pins (addr default 0x3C, external pull-ups assumed)\n"
        "  --oled-spi MOSI,SCK,DC[,CS]  SSD1306 on bit-banged SPI GPIO pins (CS optional)\n"
        "  --oled-size WxH       panel size (default 128x64); --oled-controller ssd1306|sh1106|ssd1309\n"
        "  --oled-out FILE.png   write the OLED picture at the end of the run\n"
        "  -q                    no emulator messages (UART output still goes to stdout)\n"
        "  -h, --help            this text\n"
        "Timing values are inferred until a board run confirms them: see docs/ESP32.md.\n");
    exit(code);
}

static size_t unescape(const char *s, uint8_t *out, size_t cap)
{
    size_t n = 0;
    for (; *s && n < cap; s++) {
        if (*s != '\\') { out[n++] = (uint8_t)*s; continue; }
        s++;
        if (*s == 'n') out[n++] = '\n';
        else if (*s == 'r') out[n++] = '\r';
        else if (*s == 'x' && s[1] && s[2]) { char h[3] = { s[1], s[2], 0 }; out[n++] = (uint8_t)strtoul(h, NULL, 16); s += 2; }
        else if (*s) out[n++] = (uint8_t)*s;
        else break;
    }
    return n;
}

static const char *cat_name[X32_C_N] = { "issue", "interlock", "branch", "ifetch", "dfetch", "periph", "div", "exc", "rom" };

static int cpen_flag, x32_flash_fixed;
static const char *image_path;
static st7735_cfg_t *g_tft; static int g_tft_bus;

// Reset the chip and enter the app the way the bootloader does (the ROM and the second-stage bootloader are not run).
static int enter_app(int first, int cause)
{
    x32_set_clock(80, 80);                   // the second-stage bootloader hands over at 80 MHz
    x32_mem_reset();
    if (first) x32_peri_reset(); else x32_peri_reboot();
    if (first) { x32_display_attach(g_tft, g_tft_bus); x32_oled_attach(); }
    x32_cpu_reset();
    x32_smp_reset();
    char err[256];
    if (first) {
        if (x32_load_image(image_path, err, sizeof err)) { fprintf(stderr, "esp32emu: %s\n", err); return -1; }
    } else {
        // The bootloader loads the app again: RAM segments are copied back, the flash MMU is programmed again.
        if (x32_load_image(image_path, err, sizeof err)) { fprintf(stderr, "esp32emu: %s\n", err); return -1; }
        X.ccount_adj = (uint32_t)0 - (uint32_t)XE.cycles;       // CCOUNT restarts at 0
    }
    x32_rom_install();
    if (XE.rom_boot) { x32_peri_rom_boot(); if (first) { if (!x32_quiet) x32_log("ROM boot from flash 0x1000: CPU on the 40 MHz crystal"); x32_rom_boot_log(); } }
    XE.flash_ref_apb_khz = x32_flash_fixed ? 0 : XE.apb_khz;      // the flash divider was programmed at this APB clock (80 MHz after the bootloader, 40 MHz from the ROM)
    x32_last_reset = cause;
    X.pc = XE.entry;
    X.ps = X32_PS_WOE | X32_PS_UM | (2u << X32_PS_CALLINC_SH);
    X.wb = 0; X.ws = 1;
    X.ar[1] = 0x3FFE3F20u;                   // bootloader stack (inferred: ROM/bootloader stack top region)
    // The bootloader's own frame may be spilled by a window overflow: its base save area (a1 - 12)
    // has to point at a stack frame of its caller, as on the chip. Give it one just above.
    { uint32_t up = X.ar[1] + 0x40; uint8_t *sp = x32_ram_ptr(X.ar[1] - 12, 4); if (sp) memcpy(sp, &up, 4); }
    X.ar[8] = (2u << 30) | 0x00000000u;      // return address of the bootloader frame: returning there halts
    X.cpenable = cpen_flag ? 1 : 0;
    return 0;
}

// What the ROM prints on every reset (the user's board log, hwtest_all): reason, boot mode, flash configuration.
static void reset_banner(int cause)
{
    static const struct { int n; const char *s; } names[] = {
        { 1, "POWERON_RESET" }, { 3, "SW_RESET" }, { 4, "OWDT_RESET" }, { 5, "DEEPSLEEP_RESET" }, { 6, "SDIO_RESET" },
        { 7, "TG0WDT_SYS_RESET" }, { 8, "TG1WDT_SYS_RESET" }, { 9, "RTCWDT_SYS_RESET" }, { 10, "INTRUSION_RESET" },
        { 11, "TGWDT_CPU_RESET" }, { 12, "SW_CPU_RESET" }, { 13, "RTCWDT_CPU_RESET" }, { 14, "EXT_CPU_RESET" },
        { 15, "RTCWDT_BROWN_OUT_RESET" }, { 16, "RTCWDT_RTC_RESET" } };
    const char *nm = "UNKNOWN";
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) if (names[i].n == cause) nm = names[i].s;
    char buf[400];
    int n = snprintf(buf, sizeof buf, "ets Jun  8 2016 00:22:57\r\n\r\nrst:0x%x (%s),boot:0x13 (SPI_FAST_FLASH_BOOT)\r\n"
                     "configsip: 0, SPIWP:0xee\r\nclk_drv:0x00,q_drv:0x00,d_drv:0x00,cs0_drv:0x00,hd_drv:0x00,wp_drv:0x00\r\n"
                     "mode:%s, clock div:2\r\n", cause, nm,
                     XE.flash_lines == 4 ? (XE.flash_addr_lines == 4 ? "QIO" : "QOUT") : (XE.flash_addr_lines == 2 ? "DIO" : "DOUT"));
    for (int i = 0; i < n; i++) x32_uart_tx((uint8_t)buf[i]);
}

int main(int argc, char **argv)
{
    const char *image = NULL, *elf = NULL, *prof = NULL, *prof_lines = NULL, *prof_folded = NULL, *prof_from = NULL;
    const char *cm = NULL, *serial = NULL, *u1in = NULL, *u1out = NULL; double u1ms = 0; const char *stats_json = NULL;
    st7735_cfg_t tft; int tft_bus = 3; memset(&tft, 0, sizeof tft); tft.w = tft.h = 128; tft.dc_pin = 2; tft.cs_pin = -1; tft.bl_pin = -1;
    uint32_t psram_size = 0, psram_mhz = 0, rc8m_khz = 0, flash_fixed = 0;
    double ms = 10000; uint64_t max_cycles = 0; int print_cm = 0, cpen = 0; uint64_t trace = 0;
    XE.xtal_mhz = 40;
    x32_costs_default(&X32C_lo); x32_costs_default_hi(&X32C_hi); X32C = X32C_lo;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
#define NEXT() (i + 1 < argc ? argv[++i] : (usage(2), ""))
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) usage(0);
        else if (!strcmp(a, "--elf")) elf = NEXT();
        else if (!strcmp(a, "--ms")) ms = atof(NEXT());
        else if (!strcmp(a, "--cycles")) max_cycles = strtoull(NEXT(), NULL, 0);
        else if (!strcmp(a, "--serial-in")) serial = NEXT();
        else if (!strcmp(a, "--uart1-in")) u1in = NEXT();
        else if (!strcmp(a, "--uart1-in-ms")) u1ms = atof(NEXT());
        else if (!strcmp(a, "--uart1-out")) u1out = NEXT();
        else if (!strcmp(a, "--cpenable")) cpen = 1;
        else if (!strcmp(a, "--wdt")) { const char *m = NEXT(); x32_wdt_resets = !strcmp(m, "on") ? 1 : !strcmp(m, "off") ? 0 : (usage(2), 1); }
        else if (!strcmp(a, "--flash-mode")) {
            const char *m = NEXT();
            x32_flash_mode_override = !strcmp(m, "qio") ? 0 : !strcmp(m, "qout") ? 1 : !strcmp(m, "dio") ? 2 : !strcmp(m, "dout") ? 3 : (usage(2), 0);
        }
        else if (!strcmp(a, "--flash-mhz")) XE.flash_mhz = atoi(NEXT());
        else if (!strcmp(a, "--psram")) { char *e; unsigned long v = strtoul(NEXT(), &e, 0); if (*e == 'K' || *e == 'k') v <<= 10; else if (*e == 'M' || *e == 'm') v <<= 20; psram_size = (uint32_t)v; }
        else if (!strcmp(a, "--psram-mhz")) psram_mhz = (uint32_t)atoi(NEXT());
        else if (!strcmp(a, "--xtal")) XE.xtal_mhz = (uint32_t)atoi(NEXT());
        else if (!strcmp(a, "--flash-fixed")) flash_fixed = 1;
        else if (!strcmp(a, "--rc8m-khz")) rc8m_khz = (uint32_t)atoi(NEXT());
        else if (!strcmp(a, "--cycle-model")) cm = NEXT();
        else if (!strcmp(a, "--print-cycle-model")) print_cm = 1;
        else if (!strcmp(a, "--prof")) prof = NEXT();
        else if (!strcmp(a, "--prof-lines")) prof_lines = NEXT();
        else if (!strcmp(a, "--prof-folded")) prof_folded = NEXT();
        else if (!strcmp(a, "--prof-from")) prof_from = NEXT();
        else if (!strcmp(a, "--trace")) { XE.trace = true; trace = strtoull(NEXT(), NULL, 0); }
        else if (!strcmp(a, "--stats-json")) stats_json = NEXT();
        else if (!strcmp(a, "-q")) x32_quiet = 1;
        else if (i + 1 < argc && x32_oled_option(a, argv[i + 1])) i++;
        else if (i + 1 < argc && x32_display_option(a, argv[i + 1], &tft, &tft_bus)) i++;
        else if (a[0] == '-') { fprintf(stderr, "unknown option %s\n", a); usage(2); }
        else image = a;
    }
    if (cm && x32_costs_load(&X32C, cm)) { fprintf(stderr, "cannot load cycle model %s\n", cm); return 2; }
    if (psram_mhz) X32C_lo.psram_mhz = X32C_hi.psram_mhz = X32C.psram_mhz = psram_mhz;
    if (print_cm) { x32_costs_print(stdout, &X32C); if (!image) return 0; }
    if (!image) usage(2);
    x32_uart_out = stdout;
    if (u1out && !(x32_uart1_out = fopen(u1out, "wb"))) { fprintf(stderr, "cannot write %s\n", u1out); return 1; }
    XE.trace_left = trace;

    if (psram_size && x32_psram_init(psram_size)) { fprintf(stderr, "esp32emu: out of memory for PSRAM\n"); return 1; }
    image_path = image; cpen_flag = cpen; g_tft = &tft; g_tft_bus = tft_bus;
    x32_flash_fixed = (int)flash_fixed;
    if (rc8m_khz) esp32_clk_set_rc8m(rc8m_khz * 1000u);
    if (enter_app(1, 1)) return 1;
    if (elf && x32_load_symbols(elf) < 0) fprintf(stderr, "esp32emu: no symbols in %s\n", elf);
    if (u1in) { uint8_t buf[4096]; size_t n = unescape(u1in, buf, sizeof buf); x32_uart1_inject(buf, n, u1ms); }
    if (serial) { uint8_t buf[4096]; size_t n = unescape(serial, buf, sizeof buf); x32_uart_rx_push(buf, n); }

    uint32_t prof_pc = 0;
    if (prof || prof_lines || prof_folded) {
        if (prof_from) {
            prof_pc = x32_sym_addr(prof_from);
            if (!prof_pc) { fprintf(stderr, "esp32emu: symbol %s not found\n", prof_from); return 2; }
        } else { x32_prof_enable(true); x32_prof_call(XE.entry, 0); }
    }
    if (!x32_quiet) x32_log("entry %08x, flash %u KiB, %s %d MHz", XE.entry, XE.flash_size >> 10,
                            XE.flash_lines == 4 ? (XE.flash_addr_lines == 4 ? "QIO" : "QOUT") : (XE.flash_addr_lines == 2 ? "DIO" : "DOUT"), XE.flash_mhz);

    clock_t t0 = clock();
    uint64_t lim_tick = (uint64_t)(ms * 480000.0);
    while (XE.stop == 4 || !XE.stop) {
        if (XE.stop == 4) {
            // A reset was requested by a watchdog, RTC_CNTL or software: ROM banner, then the app starts again.
            int cause = XE.reboot_cause; XE.stop = 0; XE.stop_why = NULL;
            if (enter_app(0, cause)) { XE.stop = 1; XE.stop_why = "cannot reload the app"; break; }
            reset_banner(cause);
            continue;
        }
        uint64_t chunk = XE.cycles + 100000;
        if (max_cycles && chunk > max_cycles) chunk = max_cycles;
        if (prof_pc && !x32_prof_on) {
            uint64_t end = chunk;
            while (!XE.stop && XE.cycles < end && X.pc != prof_pc) x32_step_smp();    // either core may reach the symbol
            if (X.pc == prof_pc) { x32_prof_enable(true); x32_prof_call(prof_pc, 0); if (!x32_quiet) x32_log("profiling from %s at cycle %llu", prof_from, (unsigned long long)XE.cycles); }
        } else x32_run_smp(chunk);
        if (max_cycles && XE.cycles >= max_cycles) { XE.stop = 2; XE.stop_why = "cycle limit"; }
        if (!max_cycles && XE.tick >= lim_tick) { XE.stop = 2; XE.stop_why = "time limit"; }
        if (X.pc == 0 || X.pc == 0x80000000u) x32_halt("the app returned to the bootloader");
    }
    if (x32_uart1_out) fclose(x32_uart1_out);
    x32_display_finish();
    x32_oled_finish();
    double host = (double)(clock() - t0) / CLOCKS_PER_SEC;
    fflush(stdout);

    // The summary is the PRO CPU's; the APP CPU, if it ran, follows on its own line. (XE.cycles/insns/cat are those of whichever
    // core happens to be running when the run stops.)
    uint64_t tot = x32_core_cycles(0), insns0 = x32_core_insns(0);
    const uint64_t *cat0 = x32_core_cat(0);
    int app = x32_app_running() || x32_core_insns(1) > 0;
    if (!x32_quiet) {
        fprintf(stderr, "[esp32] stopped: %s at pc %08x\n", XE.stop_why ? XE.stop_why : "?", X.pc);
        fprintf(stderr, "[esp32] %llu cycles, %llu instructions, CPI %.3f, %.3f ms emulated at %u MHz, host %.2f s (%.1f MIPS)\n",
                (unsigned long long)tot, (unsigned long long)insns0, insns0 ? (double)tot / (double)insns0 : 0.0,
                (double)XE.tick / 480000.0, XE.cpu_mhz, host, host > 0 ? (double)(x32_core_insns(0) + x32_core_insns(1)) / host / 1e6 : 0.0);
        fprintf(stderr, "[esp32] cycles by cause:");
        for (int i = 0; i < X32_C_N; i++) fprintf(stderr, " %s %.1f%%", cat_name[i], tot ? 100.0 * (double)cat0[i] / (double)tot : 0.0);
        if (app) {
            uint64_t ac = x32_core_cycles(1), ai = x32_core_insns(1);
            fprintf(stderr, "\n[esp32] APP CPU: %llu cycles, %llu instructions, CPI %.3f", (unsigned long long)ac, (unsigned long long)ai, ai ? (double)ac / (double)ai : 0.0);
        }
        fprintf(stderr, "\n[esp32] flash cache: %llu hits, %llu misses (refill %u cycles); VSPI %llu bytes\n",
                (unsigned long long)x32_cache_hits(), (unsigned long long)x32_cache_misses(), x32_flash_line_cycles(),
                (unsigned long long)x32_spi_bytes(1));
        fprintf(stderr, "[esp32] cache fetch %llu hits %llu misses, data %llu hits %llu misses, %llu evictions",
                (unsigned long long)X32S.i_hits, (unsigned long long)X32S.i_misses, (unsigned long long)X32S.d_hits,
                (unsigned long long)X32S.d_misses, (unsigned long long)X32S.evictions);
        if (x32_psram_size)
            fprintf(stderr, "; PSRAM %u KiB: %llu refills (%u cycles), %llu write-through stores, %llu write-backs",
                    x32_psram_size >> 10, (unsigned long long)X32S.psram_misses, x32_psram_line_cycles(),
                    (unsigned long long)X32S.psram_stores, (unsigned long long)X32S.writebacks);
        fprintf(stderr, "\n");
    }
    if (stats_json) {
        FILE *f = fopen(stats_json, "w");
        if (f) {
            fprintf(f, "{\"stop\":\"%s\",\"pc\":%u,\"cycles\":%llu,\"insns\":%llu,\"ms\":%.6f,\"cpu_mhz\":%u,\"cache_hits\":%llu,\"cache_misses\":%llu,\"cache_i_hits\":%llu,\"cache_i_misses\":%llu,\"cache_d_hits\":%llu,\"cache_d_misses\":%llu,\"cache_evictions\":%llu,\"psram_misses\":%llu,\"psram_stores\":%llu,\"cat\":{",
                    XE.stop_why ? XE.stop_why : "", X.pc, (unsigned long long)tot, (unsigned long long)insns0, (double)XE.tick / 480000.0, XE.cpu_mhz,
                    (unsigned long long)x32_cache_hits(), (unsigned long long)x32_cache_misses(),
                    (unsigned long long)X32S.i_hits, (unsigned long long)X32S.i_misses, (unsigned long long)X32S.d_hits, (unsigned long long)X32S.d_misses,
                    (unsigned long long)X32S.evictions, (unsigned long long)X32S.psram_misses, (unsigned long long)X32S.psram_stores);
            for (int i = 0; i < X32_C_N; i++) fprintf(f, "%s\"%s\":%llu", i ? "," : "", cat_name[i], (unsigned long long)cat0[i]);
            fprintf(f, "}");
            if (app) {
                const uint64_t *cat1 = x32_core_cat(1);
                fprintf(f, ",\"app\":{\"cycles\":%llu,\"insns\":%llu,\"cat\":{", (unsigned long long)x32_core_cycles(1), (unsigned long long)x32_core_insns(1));
                for (int i = 0; i < X32_C_N; i++) fprintf(f, "%s\"%s\":%llu", i ? "," : "", cat_name[i], (unsigned long long)cat1[i]);
                fprintf(f, "}}");
            }
            fprintf(f, "}\n");
            fclose(f);
        }
    }
    if (prof && x32_prof_dump_functions(prof)) fprintf(stderr, "esp32emu: cannot write %s\n", prof);
    if (prof_lines && x32_prof_dump_lines(prof_lines)) fprintf(stderr, "esp32emu: cannot write %s\n", prof_lines);
    if (prof_folded && x32_prof_dump_folded(prof_folded)) fprintf(stderr, "esp32emu: cannot write %s\n", prof_folded);
    // The APP CPU's profile goes next to the PRO CPU's with ".app" added to the name, when it ran.
    if (x32_prof_core_used(1)) {
        const char *base[3] = { prof, prof_lines, prof_folded };
        int (*dump[3])(const char *, int) = { x32_prof_dump_functions_core, x32_prof_dump_lines_core, x32_prof_dump_folded_core };
        for (int k = 0; k < 3; k++) {
            if (!base[k]) continue;
            char app[1100];
            snprintf(app, sizeof app, "%s.app", base[k]);
            if (dump[k](app, 1)) fprintf(stderr, "esp32emu: cannot write %s\n", app);
        }
    }
    return XE.stop == 1 && XE.stop_why && strstr(XE.stop_why, "exception") ? 3 : 0;
}
