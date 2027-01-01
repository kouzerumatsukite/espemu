// Glue between the CPU-independent peripheral library (src/components/esp32_*.c: DPORT + interrupt matrix, RTC_CNTL, clocks,
// UART0-2, GPIO + IO_MUX, TIMG0/1, I2C, LEDC, eFuse) and the device registry in dev32.c.
// The library counts CPU cycles; this file converts to the runner's time (x32_now / XE.cycles for the access, XE.tick for events).
#include "esp32.h"
#include "x32_internal.h"
#include "dev32.h"
#include "../components/esp32_periph.h"
#include <string.h>

FILE *x32_uart_out, *x32_uart1_out;

static void uart_to_stdout(int port, uint8_t c, uint64_t cyc)
{
    if (port == 1) { if (x32_uart1_out) fputc(c, x32_uart1_out); return; }
    if (port != 0) return;
    if (x32_uart_out) { fputc(c, x32_uart_out); if (c == '\n') fflush(x32_uart_out); }
}

static void sync_clock(void)
{
    const struct esp32_clk *k = esp32_clk_get();
    uint32_t cpu = (k->cpu_hz + 500u) / 1000u, apb = (k->apb_hz + 500u) / 1000u;   // kHz
    if (!cpu) cpu = 1;
    if (!apb) apb = 1;
    if (cpu != XE.cpu_khz || apb != XE.apb_khz) {
        if (!x32_quiet) x32_log("CPU clock %u.%03u MHz, APB %u.%03u MHz (cycle %llu)", cpu / 1000, cpu % 1000, apb / 1000, apb % 1000, (unsigned long long)XE.cycles);
        x32_set_clock_khz(cpu, apb);
    }
}

static void dport_write_hook(uint32_t off, uint32_t v, uint64_t cyc)
{
    if (off >= 0x2C && off <= 0x38) x32_appcpu_ctrl_written();                             // DPORT_APPCPU_CTRL_A..D: start / stop the APP CPU (smp32.c)
    if (off == 0x40) { XE.cache_on = (v >> 3) & 1; if (v & 0x10) x32_cache_flush(); }   // DPORT_PRO_CACHE_CTRL: enable, flush
}

// ---- register windows: one device per library window, all sharing these handlers ----
static uint32_t lib_read(uint32_t a, uint32_t pc, uint32_t *extra)
{
    // The cost table (X32C) owns the standard DPORT / APB load cost. The library only adds what a window costs beyond a plain
    // APB access: today the RTC_CNTL / RTCIO / SENS bridge (a - 0x3FF48000 < 0x1000).
    if (a - 0x3FF48000u < 0x1000u) {
        // Board: an RTC register read takes the same time at 80 and 240 MHz (about 600 ns), so it is a time, not CPU or APB cycles.
        uint32_t total = (uint32_t)(((uint64_t)X32C.rtc_load_ns * XE.cpu_khz + 999999) / 1000000);
        uint32_t plain = 2 + (X32C.periph_load_apb * XE.cpu_khz + XE.apb_khz - 1) / XE.apb_khz;
        *extra = total > plain ? total - plain : 0;
    }
    return esp32_periph_read(a, x32_now, NULL);
}

// A reset requested by a register write, a software reset bit or a watchdog: the chip reboots (esp32emu main loop). With --wdt off
// the watchdog causes are ignored.
static void reset_check(void)
{
    int cause;
    int scope = esp32_reset_pending(&cause);
    if (!scope) return;
    int wdt = cause == 7 || cause == 8 || cause == 9 || cause == 11 || cause == 13 || cause == 16;   // TG0/TG1/RTC watchdog reset reasons;
    if (wdt && !x32_wdt_resets) return;
    if (!XE.stop) { XE.stop = 4; XE.reboot_cause = cause; }
}

static void lib_write(uint32_t a, uint32_t v, uint32_t pc, uint32_t *extra)
{
    if (a - 0x3FF48000u < 0x1000u) { uint32_t t = (uint32_t)(((uint64_t)X32C.rtc_store_ns * XE.cpu_khz + 999999) / 1000000); *extra = t > 1 ? t - 1 : 0; }   // about 500 ns at any clock
    esp32_periph_write(a, v, x32_now, NULL);
    sync_clock();
    reset_check();
}

// ---- time: library events are CPU cycles, the registry's are ticks ----
static uint64_t lib_next_event(void)
{
    uint64_t d = esp32_periph_due();
    if (d == UINT64_MAX) return UINT64_MAX;
    return d <= XE.cycles ? XE.tick : XE.tick + (((d - XE.cycles) * XE.tpc_fp) >> 16);
}

static void lib_event(uint64_t tick)
{
    esp32_periph_event(XE.cycles);
    reset_check();
}

static void lib_reset(bool power_on)
{
    esp32_periph_reset(power_on);
    esp32_clk_set_xtal(XE.xtal_mhz * 1000000u);
    // State after the ESP-IDF second-stage bootloader (inferred from ESP-IDF v4.4 bootloader_clock / rtc_clk code):
    // PLL, CPU 80 MHz, cache enabled.
    esp32_periph_post_bootloader();
    esp32_dport_poke(0x40, 1u << 3);                  // DPORT_PRO_CACHE_CTRL: cache enabled
    for (int p = 0; p < 40; p++) esp32_gpio_set_input(p, 1, 0);   // unconnected inputs read high (pulled up, inferred)
    XE.cache_on = true;
    sync_clock();
}

void x32_peri_rom_boot(void)
{
    esp32_periph_rom_boot();
    sync_clock();
    // The ROM programs the console divider for 115200 baud from the crystal: uart_div_modify(0, (40 MHz << 4) / 115200) = 5555
    esp32_periph_write(0x3FF40014u, (XE.xtal_mhz * 1000000u << 4) / 115200u >> 4 | (((XE.xtal_mhz * 1000000u << 4) / 115200u) & 15u) << 20, XE.cycles, NULL);
}

static void irq_set(int core, int source, int level) { x32_irq_set_core(core, source, level != 0); }
static void irq_route(int core, int source, int line) { x32_irq_route_core(core, source, line); }

void x32_devlib_register(void)
{
    static int inited;
    if (!inited) {
        esp32_periph_init();
        esp32_uart_set_tx_hook(uart_to_stdout);
        esp32_dport_set_write_hook(dport_write_hook);
        inited = 1;
    }
    esp32_irq_set_sinks(irq_set, irq_route);
    // The pseudo device with an empty window carries reset and the library's event time.
    x32_dev_t ev = { .name = "esp32-lib", .base = 0, .size = 0, .reset = lib_reset, .next_event = lib_next_event, .event = lib_event };
    x32_dev_register(&ev);
    for (int i = 0; i < esp32_bus_count(); i++) {
        x32_dev_t d = { .read = lib_read, .write = lib_write };
        enum esp32_bus bus;
        if (esp32_bus_info(i, &d.name, &d.base, &d.size, &bus)) continue;
        x32_dev_register(&d);
    }
}

// ROM output path (ets_printf, uart_tx_one_char): waits like the ROM if the FIFO is full.
void x32_uart_tx(uint8_t c)
{
    uint64_t w = esp32_uart_tx_wait(0, XE.cycles);
    if (w) x32_add_cycles(w, X32_C_ROM);
    esp32_periph_write(0x3FF40000u, c, XE.cycles, NULL);
}

void x32_uart1_inject(const uint8_t *p, size_t n, double at_ms)
{
    esp32_uart1_inject(p, n, esp32_apb_now(XE.cycles) + (uint64_t)(at_ms * esp32_clk_get()->apb_hz / 1000.0));
}

void x32_uart_rx_push(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) esp32_uart_rx(0, p[i], XE.cycles);
}
