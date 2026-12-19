// Streaming GPIO / logic-analyzer file exporter (IEEE 1364 VCD, CSV, and bit-packed raw binary samples)
// with pin filtering, optional fixed sample-rate resampling, and virtual GPIO expander channels (74HC595 + PCF8574).
#include "components/gpio_export.h"
#include "components/vkz.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>

#define EMU_TICK_HZ   160000000ull
#define CH_HC595_BASE 17
#define CH_HC595_OE   49
#define CH_PCF_BASE   50
#define MAX_CH        58

bool     g_gpio_export_active = false;
bool     g_gpio_used_only     = false;
static const char *vkz_out_path = NULL;
static const char *raw_out_path = NULL;
uint32_t g_gpio_pin_mask      = GPIO_EXPORT_ALL_PINS;

static FILE    *vcd_fp = NULL;
static FILE    *csv_fp = NULL;
static FILE    *raw_fp = NULL;
static vkz_stream_t *vkz_zs = NULL;   // chunked streaming encoder (--gpio-vkz-chunk)
static FILE    *vkz_fp = NULL;
static size_t   vkz_chunk = 65536;   // frames per independent chunk; streamed while recording (0 or `used` = encoded at exit)
static uint64_t export_ch_mask = GPIO_EXPORT_ALL_PINS;
static uint64_t export_rate_hz = 0;  // 0 = edge-triggered for VCD/CSV; >0 = uniform sample rate

// Pending expander config (set via gpio_export_set_ext before gpio_export_open)
static int      ext_hc_bits = 0;
static uint32_t ext_hc_init = 0;
static bool     ext_hc_oe   = true;
static bool     ext_pcf_en  = false;
static uint8_t  ext_pcf_init = 0xFF;

// Active channel table (subset of 0..57)
static int      ch_list[MAX_CH];
static int      ch_count = 0;

// Current live 58-channel state and last emitted VCD/CSV states
static uint64_t cur_levels = 0;
static uint64_t last_export_tick = 0;
static char     cur_modes[MAX_CH];
static uint64_t vcd_last_levels = 0;
static uint64_t vcd_last_ns = UINT64_MAX;
static uint64_t csv_last_levels = 0;

// Uniform sample grid state: sample k occurs at tick = (k * 160,000,000) / rate_hz
static uint64_t next_sample_idx = 0;
static uint64_t raw_samples_written = 0;
static uint64_t raw_bytes_written = 0;

// Bit-packed raw format: 1 byte per 8 samples per active channel (LSB-first, zero wasted bits).
// Every 8 samples emits one block of `ch_count` bytes: [ch0_8s, ch1_8s, ..., ch(N-1)_8s].
static uint8_t  raw_cur_byte[MAX_CH];
static int      raw_bit_pos = 0; // 0..7
static uint8_t  raw_buf[4096];
static size_t   raw_buf_len = 0;

static inline uint64_t tick_to_ns(uint64_t tick)
{
    return (tick * 1000ull + 80ull) / 160ull;
}

static inline uint64_t sample_idx_to_tick(uint64_t idx)
{
    return (uint64_t)(((__uint128_t)idx * EMU_TICK_HZ) / export_rate_hz);
}

static const char *ch_name(int ch, char buf[16])
{
    if (ch >= 0 && ch <= 16) { snprintf(buf, 16, "GPIO%d", ch); return buf; }
    if (ch >= CH_HC595_BASE && ch < CH_HC595_OE) { snprintf(buf, 16, "HC595_Q%d", ch - CH_HC595_BASE); return buf; }
    if (ch == CH_HC595_OE) return "HC595_OE";
    if (ch >= CH_PCF_BASE && ch < MAX_CH) { snprintf(buf, 16, "PCF_P%d", ch - CH_PCF_BASE); return buf; }
    return "?";
}

static inline char ch_vcd_id(int ch)
{
    return (char)('!' + ch); // '!' (33) .. 'Z' (90) for 0..57
}

static void raw_buf_flush(void)
{
    if ((raw_fp || vkz_zs) && raw_buf_len > 0) {
        if (raw_fp) fwrite(raw_buf, 1, raw_buf_len, raw_fp);
        if (vkz_zs && ch_count > 0) vkz_stream_push(vkz_zs, raw_buf, raw_buf_len / (size_t)ch_count);
        raw_bytes_written += raw_buf_len;
        raw_buf_len = 0;
    }
}

static inline void raw_emit_block(const uint8_t *blk)
{
    if (raw_buf_len + (size_t)ch_count > sizeof(raw_buf)) raw_buf_flush();
    memcpy(raw_buf + raw_buf_len, blk, (size_t)ch_count);
    raw_buf_len += (size_t)ch_count;
}

static void raw_emit_repeat(uint64_t levels, uint64_t count)
{
    if ((!raw_fp && !vkz_zs) || count == 0 || ch_count <= 0) return;
    raw_samples_written += count;

    // 1. Finish partial 8-sample block if any
    if (raw_bit_pos > 0) {
        int rem = 8 - raw_bit_pos;
        uint64_t take = (count < (uint64_t)rem) ? count : (uint64_t)rem;
        uint8_t mask = (uint8_t)(((1u << take) - 1u) << raw_bit_pos);
        for (int i = 0; i < ch_count; i++) {
            if ((levels >> ch_list[i]) & 1ull) raw_cur_byte[i] |= mask;
        }
        raw_bit_pos += (int)take;
        count -= take;
        if (raw_bit_pos == 8) {
            raw_emit_block(raw_cur_byte);
            memset(raw_cur_byte, 0, (size_t)ch_count);
            raw_bit_pos = 0;
        }
    }

    // 2. Bulk-emit full 8-sample blocks (each channel is 0xFF or 0x00)
    uint64_t full_blocks = count >> 3;
    if (full_blocks > 0) {
        uint8_t full_blk[MAX_CH];
        for (int i = 0; i < ch_count; i++) {
            full_blk[i] = ((levels >> ch_list[i]) & 1ull) ? 0xFFu : 0x00u;
        }
        while (full_blocks > 0) {
            raw_emit_block(full_blk);
            full_blocks--;
        }
        count &= 7ull;
    }

    // 3. Stash trailing 1..7 samples
    if (count > 0) {
        uint8_t mask = (uint8_t)((1u << count) - 1u);
        for (int i = 0; i < ch_count; i++) {
            if ((levels >> ch_list[i]) & 1ull) raw_cur_byte[i] |= mask;
        }
        raw_bit_pos = (int)count;
    }
}

static void vcd_emit_mask_diff(uint64_t tick, uint64_t levels)
{
    if (!vcd_fp) return;
    uint64_t diff = (levels ^ vcd_last_levels) & export_ch_mask;
    if (!diff) return;
    uint64_t ns = tick_to_ns(tick);
    if (ns != vcd_last_ns) {
        fprintf(vcd_fp, "#%llu\n", (unsigned long long)ns);
        vcd_last_ns = ns;
    }
    for (int i = 0; i < ch_count; i++) {
        int ch = ch_list[i];
        if (diff & (1ull << ch)) {
            int lv = (int)((levels >> ch) & 1ull);
            fprintf(vcd_fp, "%d%c\n", lv, ch_vcd_id(ch));
        }
    }
    vcd_last_levels = levels;
}

static void csv_emit_mask_diff(uint64_t tick, uint64_t levels)
{
    if (!csv_fp) return;
    uint64_t diff = (levels ^ csv_last_levels) & export_ch_mask;
    if (!diff) return;
    uint64_t ns = tick_to_ns(tick);
    uint64_t us = tick / 160ull;
    char nb[16];
    for (int i = 0; i < ch_count; i++) {
        int ch = ch_list[i];
        if (diff & (1ull << ch)) {
            int lv = (int)((levels >> ch) & 1ull);
            if (ch <= 16) {
                fprintf(csv_fp, "%llu,%llu,%llu,%d,%d,%c\n",
                        (unsigned long long)tick, (unsigned long long)ns, (unsigned long long)us,
                        ch, lv, cur_modes[ch] ? cur_modes[ch] : '?');
            } else {
                fprintf(csv_fp, "%llu,%llu,%llu,%s,%d,%c\n",
                        (unsigned long long)tick, (unsigned long long)ns, (unsigned long long)us,
                        ch_name(ch, nb), lv, cur_modes[ch] ? cur_modes[ch] : 'e');
            }
        }
    }
    csv_last_levels = levels;
}

static void advance_sample_grid(uint64_t tick, bool inclusive)
{
    if (export_rate_hz == 0) return;
    __uint128_t num = (__uint128_t)tick * export_rate_hz;
    uint64_t target_next;
    if (inclusive) {
        target_next = (uint64_t)(num / EMU_TICK_HZ) + 1ull;
    } else {
        target_next = (num == 0) ? 0ull : (uint64_t)((num - 1u) / EMU_TICK_HZ) + 1ull;
    }
    if (target_next <= next_sample_idx) return;

    uint64_t first_tick = sample_idx_to_tick(next_sample_idx);
    vcd_emit_mask_diff(first_tick, cur_levels);
    csv_emit_mask_diff(first_tick, cur_levels);

    uint64_t count = target_next - next_sample_idx;
    if (raw_fp || vkz_zs) {
        raw_emit_repeat(cur_levels, count);
    }
    next_sample_idx = target_next;
}

bool gpio_parse_pin_mask(const char *spec, uint32_t *out_mask)
{
    if (!spec || !*spec || !out_mask) return false;
    g_gpio_used_only = false;
    if (!strcmp(spec, "all") || !strcmp(spec, "ALL") || !strcmp(spec, "*")) {
        *out_mask = GPIO_EXPORT_ALL_PINS;
        return true;
    }
    if (!strcmp(spec, "used") || !strcmp(spec, "USED")) {   // everything, minus channels that never changed (raw/VKZ only)
        *out_mask = GPIO_EXPORT_ALL_PINS;
        g_gpio_used_only = true;
        return true;
    }
    uint32_t mask = 0;
    const char *p = spec;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        if ((p[0] == 'g' || p[0] == 'G') && (p[1] == 'p' || p[1] == 'P') &&
            (p[2] == 'i' || p[2] == 'I') && (p[3] == 'o' || p[3] == 'O')) {
            p += 4;
        }
        if (!isdigit((unsigned char)*p)) return false;
        char *end = NULL;
        long lo = strtol(p, &end, 10);
        if (end == p || lo < 0 || lo > 16) return false;
        p = end;
        long hi = lo;
        if (*p == '-') {
            p++;
            if ((p[0] == 'g' || p[0] == 'G') && (p[1] == 'p' || p[1] == 'P') &&
                (p[2] == 'i' || p[2] == 'I') && (p[3] == 'o' || p[3] == 'O')) {
                p += 4;
            }
            if (!isdigit((unsigned char)*p)) return false;
            hi = strtol(p, &end, 10);
            if (end == p || hi < 0 || hi > 16) return false;
            p = end;
            if (hi < lo) { long tmp = lo; lo = hi; hi = tmp; }
        }
        for (long pin = lo; pin <= hi; pin++) mask |= (1u << pin);
        if (*p && *p != ',' && *p != ' ' && *p != '\t') return false;
    }
    if (!mask) return false;
    *out_mask = mask;
    return true;
}

bool gpio_parse_rate(const char *spec, uint64_t *out_hz)
{
    if (!spec || !*spec || !out_hz) return false;
    char *end = NULL;
    double val = strtod(spec, &end);
    if (end == spec || val < 0.0) return false;
    uint64_t mult = 1;
    if (*end == 'k' || *end == 'K') { mult = 1000ull; end++; }
    else if (*end == 'm' || *end == 'M') { mult = 1000000ull; end++; }
    if ((end[0] == 'h' || end[0] == 'H') && (end[1] == 'z' || end[1] == 'Z')) end += 2;
    if (*end != '\0') return false;
    double hz_d = val * (double)mult;
    if (hz_d > (double)EMU_TICK_HZ) return false;
    uint64_t hz = (uint64_t)(hz_d + 0.5);
    if (hz > EMU_TICK_HZ) return false;
    *out_hz = hz;
    return true;
}

void gpio_export_set_vkz(const char *path, size_t chunk_frames) { vkz_out_path = path; vkz_chunk = chunk_frames; }

void gpio_export_set_ext(int hc595_bits, uint32_t hc595_init, bool hc595_oe,
                         bool pcf8574_en, uint8_t pcf8574_init)
{
    if (hc595_bits < 0) hc595_bits = 0;
    if (hc595_bits > 32) hc595_bits = 32;
    ext_hc_bits = hc595_bits;
    ext_hc_init = hc595_init;
    ext_hc_oe   = hc595_oe;
    ext_pcf_en  = pcf8574_en;
    ext_pcf_init = pcf8574_init;
}

bool gpio_export_open(const char *vcd_path, const char *csv_path, const char *raw_path,
                      uint32_t pin_mask, uint64_t rate_hz, uint32_t init_levels)
{
    gpio_export_close(0);
    raw_out_path = (raw_path && *raw_path) ? raw_path : NULL;
    uint32_t gpio_m = (pin_mask & GPIO_EXPORT_ALL_PINS) ? (pin_mask & GPIO_EXPORT_ALL_PINS) : GPIO_EXPORT_ALL_PINS;

    export_ch_mask = (uint64_t)gpio_m;
    cur_levels = (uint64_t)(init_levels & GPIO_EXPORT_ALL_PINS);
    last_export_tick = 0;
    ch_count = 0;
    for (int ch = 0; ch < MAX_CH; ch++) cur_modes[ch] = 'i';

    for (int p = 0; p <= 16; p++) {
        if (gpio_m & (1u << p)) ch_list[ch_count++] = p;
    }
    if (ext_hc_bits > 0) {
        for (int b = 0; b < ext_hc_bits; b++) {
            int ch = CH_HC595_BASE + b;
            export_ch_mask |= (1ull << ch);
            ch_list[ch_count++] = ch;
            cur_modes[ch] = 'o';
            if ((ext_hc_init >> b) & 1u) cur_levels |= (1ull << ch);
        }
        export_ch_mask |= (1ull << CH_HC595_OE);
        ch_list[ch_count++] = CH_HC595_OE;
        cur_modes[CH_HC595_OE] = 'o';
        if (ext_hc_oe) cur_levels |= (1ull << CH_HC595_OE);
    }
    if (ext_pcf_en) {
        for (int b = 0; b < 8; b++) {
            int ch = CH_PCF_BASE + b;
            export_ch_mask |= (1ull << ch);
            ch_list[ch_count++] = ch;
            cur_modes[ch] = 'e';
            if ((ext_pcf_init >> b) & 1u) cur_levels |= (1ull << ch);
        }
    }

    vcd_last_levels = cur_levels;
    csv_last_levels = cur_levels;
    vcd_last_ns = UINT64_MAX;
    next_sample_idx = 0;
    raw_samples_written = 0;
    raw_bytes_written = 0;
    raw_buf_len = 0;
    memset(raw_cur_byte, 0, sizeof raw_cur_byte);
    raw_bit_pos = 0;

    // If raw export is requested without explicit rate, default to 1 MHz
    export_rate_hz = rate_hz;
    if (((raw_path && *raw_path) || (vkz_out_path && *vkz_out_path)) && export_rate_hz == 0) {
        export_rate_hz = 1000000ull;
    }

    if (vcd_path && *vcd_path) {
        vcd_fp = fopen(vcd_path, "w");
        if (!vcd_fp) {
            fprintf(stderr, "error: cannot open VCD file '%s' for writing\n", vcd_path);
            return false;
        }
        fputs("$version esp8266emu GPIO logic analyzer $end\n"
              "$timescale 1ns $end\n"
              "$scope module esp8266 $end\n", vcd_fp);
        for (int p = 0; p <= 16; p++) {
            if (gpio_m & (1u << p)) {
                fprintf(vcd_fp, "$var wire 1 %c GPIO%d $end\n", ch_vcd_id(p), p);
            }
        }
        fputs("$upscope $end\n", vcd_fp);
        if (ext_hc_bits > 0) {
            fputs("$scope module hc595 $end\n", vcd_fp);
            for (int b = 0; b < ext_hc_bits; b++) {
                fprintf(vcd_fp, "$var wire 1 %c Q%d $end\n", ch_vcd_id(CH_HC595_BASE + b), b);
            }
            fprintf(vcd_fp, "$var wire 1 %c OE $end\n", ch_vcd_id(CH_HC595_OE));
            fputs("$upscope $end\n", vcd_fp);
        }
        if (ext_pcf_en) {
            fputs("$scope module pcf8574 $end\n", vcd_fp);
            for (int b = 0; b < 8; b++) {
                fprintf(vcd_fp, "$var wire 1 %c P%d $end\n", ch_vcd_id(CH_PCF_BASE + b), b);
            }
            fputs("$upscope $end\n", vcd_fp);
        }
        fputs("$enddefinitions $end\n"
              "#0\n"
              "$dumpvars\n", vcd_fp);
        for (int i = 0; i < ch_count; i++) {
            int ch = ch_list[i];
            fprintf(vcd_fp, "%d%c\n", (int)((cur_levels >> ch) & 1ull), ch_vcd_id(ch));
        }
        fputs("$end\n", vcd_fp);
        vcd_last_ns = 0;
    }

    if (csv_path && *csv_path) {
        csv_fp = fopen(csv_path, "w");
        if (!csv_fp) {
            fprintf(stderr, "error: cannot open GPIO CSV file '%s' for writing\n", csv_path);
            gpio_export_close(0);
            return false;
        }
        fputs("tick,time_ns,time_us,pin,level,mode\n", csv_fp);
    }

    bool want_vkz = vkz_out_path && *vkz_out_path;
    bool stream_vkz = want_vkz && vkz_chunk > 0 && !g_gpio_used_only;   // `used` needs the whole capture
    if ((raw_path && *raw_path) || want_vkz) {
        if (stream_vkz) raw_fp = (raw_path && *raw_path) ? fopen(raw_path, "wb") : NULL;
        else raw_fp = (raw_path && *raw_path) ? fopen(raw_path, "w+b") : tmpfile();   // read back at close for --gpio-vkz / used
        if (!raw_fp && !(stream_vkz && !(raw_path && *raw_path))) {
            fprintf(stderr, "error: cannot open GPIO raw file '%s' for writing\n", raw_path ? raw_path : "(temp)");
            gpio_export_close(0);
            return false;
        }
        if (stream_vkz) {
            uint8_t ids[MAX_CH];
            for (int i = 0; i < ch_count; i++) ids[i] = (uint8_t)ch_list[i];
            vkz_fp = fopen(vkz_out_path, "wb");
            vkz_zs = vkz_fp ? vkz_stream_open(vkz_fp, ch_count, (uint32_t)export_rate_hz, ids, vkz_chunk) : NULL;
            if (!vkz_zs) {
                fprintf(stderr, "error: cannot open VKZ file '%s' for writing\n", vkz_out_path);
                gpio_export_close(0);
                return false;
            }
        }
    }

    g_gpio_export_active = (vcd_fp != NULL || csv_fp != NULL || raw_fp != NULL || vkz_zs != NULL);
    return true;
}

static void export_update_channels(uint64_t tick, uint64_t mask, uint64_t new_bits, char mode)
{
    mask &= export_ch_mask;
    if (!mask) return;
    if (tick < last_export_tick) tick = last_export_tick;
    last_export_tick = tick;
    if (export_rate_hz > 0) {
        advance_sample_grid(tick, false);
        cur_levels = (cur_levels & ~mask) | (new_bits & mask);
        for (int ch = 0; ch < MAX_CH; ch++) {
            if (mask & (1ull << ch)) cur_modes[ch] = mode;
        }
        return;
    }
    cur_levels = (cur_levels & ~mask) | (new_bits & mask);
    for (int ch = 0; ch < MAX_CH; ch++) {
        if (mask & (1ull << ch)) cur_modes[ch] = mode;
    }
    vcd_emit_mask_diff(tick, cur_levels);
    csv_emit_mask_diff(tick, cur_levels);
}

void gpio_export_edge(uint64_t tick, int pin, int level, char mode)
{
    if (pin < 0 || pin > 16) return;
    uint64_t bit = 1ull << pin;
    if (!(export_ch_mask & bit)) return;
    uint64_t val = level ? bit : 0ull;
    export_update_channels(tick, bit, val, mode);
}

void gpio_export_hc595(uint64_t tick, uint32_t outputs, bool oe_active)
{
    if (ext_hc_bits <= 0) return;
    uint64_t mask = (((ext_hc_bits >= 32) ? 0xFFFFFFFFull : ((1ull << ext_hc_bits) - 1ull)) << CH_HC595_BASE)
                  | (1ull << CH_HC595_OE);
    uint64_t vals = ((uint64_t)outputs << CH_HC595_BASE) | (oe_active ? (1ull << CH_HC595_OE) : 0ull);
    export_update_channels(tick, mask, vals, 'o');
}

void gpio_export_pcf8574(uint64_t tick, uint8_t pins)
{
    if (!ext_pcf_en) return;
    uint64_t mask = 0xFFull << CH_PCF_BASE;
    uint64_t vals = (uint64_t)pins << CH_PCF_BASE;
    export_update_channels(tick, mask, vals, 'e');
}


// Read the finished raw capture back; with `--gpio-pins used` drop channels that never changed (rewriting the
// --gpio-raw file); with --gpio-vkz encode the result as VKZ1 (channel ID = export channel number, see ch_name).
static void raw_postprocess(void)
{
    if (!g_gpio_used_only && !(vkz_out_path && *vkz_out_path && vkz_chunk == 0)) return;
    size_t n = (size_t)raw_bytes_written;
    uint8_t *buf = malloc(n ? n : 1);
    if (!buf) return;
    rewind(raw_fp);
    if (fread(buf, 1, n, raw_fp) != n) { free(buf); return; }
    int nch = ch_count;
    uint8_t ids[MAX_CH];
    for (int i = 0; i < nch; i++) ids[i] = (uint8_t)ch_list[i];
    if (g_gpio_used_only && n && nch > 0) {
        size_t blocks = n / (size_t)nch;
        uint8_t tailmask = (uint8_t)(raw_samples_written & 7 ? (1u << (raw_samples_written & 7)) - 1u : 0xFFu);
        int keep[MAX_CH], nk = 0;
        for (int c = 0; c < nch; c++) {
            uint8_t first = buf[c];
            bool constant = (first == 0x00 || first == 0xFF);
            for (size_t b = 1; constant && b < blocks; b++) {
                uint8_t want = (b == blocks - 1) ? (uint8_t)(first & tailmask) : first;
                if (buf[b * (size_t)nch + c] != want) constant = false;
            }
            if (blocks == 1) constant = (first & tailmask) == 0 || (first & tailmask) == tailmask;
            if (!constant) keep[nk++] = c;
        }
        if (nk == 0) keep[nk++] = 0;
        if (nk < nch) {
            uint8_t *nb = malloc(blocks * (size_t)nk);
            for (size_t b = 0; b < blocks; b++)
                for (int k = 0; k < nk; k++) nb[b * (size_t)nk + k] = buf[b * (size_t)nch + keep[k]];
            for (int k = 0; k < nk; k++) { ids[k] = ids[keep[k]]; ch_list[k] = ch_list[keep[k]]; }
            free(buf); buf = nb; nch = nk; n = blocks * (size_t)nk;
            ch_count = nch; raw_bytes_written = n;
            if (raw_out_path) {
                rewind(raw_fp);
                if (fwrite(buf, 1, n, raw_fp) == n) { fflush(raw_fp); if (ftruncate(fileno(raw_fp), (off_t)n)) {} }
            }
        }
    }
    if (vkz_out_path && *vkz_out_path && (vkz_chunk == 0 || g_gpio_used_only)) {
        size_t on = 0;
        vkz_chunk_frames = vkz_chunk;
        uint8_t *o = vkz_encode_raw(buf, n, nch, (uint32_t)export_rate_hz, ids, &on);
        FILE *f = o ? fopen(vkz_out_path, "wb") : NULL;
        if (f) {
            fwrite(o, 1, on, f); fclose(f);
            fprintf(stderr, "gpio-vkz: %zu channels, %llu samples @ %llu Hz, %zu bytes (raw %zu)\n", (size_t)nch,
                    (unsigned long long)raw_samples_written, (unsigned long long)export_rate_hz, on, n);
        } else fprintf(stderr, "error: cannot write VKZ1 file '%s'\n", vkz_out_path);
        free(o);
    }
    free(buf);
}

void gpio_export_close(uint64_t end_tick)
{
    if (g_gpio_export_active && export_rate_hz > 0 && end_tick > 0) {
        advance_sample_grid(end_tick, true);
    }
    if (vcd_fp) {
        uint64_t ns = tick_to_ns(end_tick);
        if (end_tick > 0 && ns > vcd_last_ns) {
            fprintf(vcd_fp, "#%llu\n", (unsigned long long)ns);
        }
        fflush(vcd_fp);
        fclose(vcd_fp);
        vcd_fp = NULL;
    }
    if (csv_fp) {
        fflush(csv_fp);
        fclose(csv_fp);
        csv_fp = NULL;
    }
    if (raw_fp || vkz_zs) {
        bool had_raw_file = raw_fp != NULL;
        if (raw_bit_pos > 0) {
            raw_emit_block(raw_cur_byte);
            memset(raw_cur_byte, 0, sizeof raw_cur_byte);
            raw_bit_pos = 0;
        }
        raw_buf_flush();
        if (vkz_zs) {
            size_t vb = 0;
            int rc = vkz_stream_close(vkz_zs, &vb);
            vkz_zs = NULL;
            fclose(vkz_fp); vkz_fp = NULL;
            fprintf(stderr, "gpio-vkz: %d channels, %llu samples @ %llu Hz, %zu bytes (raw %llu), %zu-frame chunks, streamed%s\n",
                    ch_count, (unsigned long long)raw_samples_written, (unsigned long long)export_rate_hz, vb,
                    (unsigned long long)raw_bytes_written, vkz_chunk, rc ? " [WRITE ERROR]" : "");
        }
        if (raw_fp) {
            fflush(raw_fp);
            raw_postprocess();
            fclose(raw_fp);
            raw_fp = NULL;
        }
        if (had_raw_file && raw_samples_written > 0) {
            fprintf(stderr, "gpio-raw: %llu samples @ %llu Hz, %llu bytes (%d ch x 8 samples/byte LSB-first:",
                    (unsigned long long)raw_samples_written,
                    (unsigned long long)export_rate_hz,
                    (unsigned long long)raw_bytes_written,
                    ch_count);
            char nb[16];
            for (int i = 0; i < ch_count; i++) {
                fprintf(stderr, "%s%s", i ? "," : " ", ch_name(ch_list[i], nb));
            }
            fprintf(stderr, ")\n");
        }
    }
    last_export_tick = 0;
    g_gpio_export_active = false;
}
