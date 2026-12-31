#include "esp32_i2s.h"
#include <string.h>

enum { R_CONF = 0x08 / 4, R_INT_RAW = 0x0C / 4, R_INT_ST = 0x10 / 4, R_INT_ENA = 0x14 / 4, R_INT_CLR = 0x18 / 4,
       R_FIFO_CONF = 0x20 / 4, R_RXEOF_NUM = 0x24 / 4, R_OUT_LINK = 0x30 / 4, R_IN_LINK = 0x34 / 4,
       R_CLKM_CONF = 0xAC / 4, R_SAMPLE_RATE = 0xB0 / 4, R_STATE = 0xBC / 4 };
#define CONF_TX_RESET (1u << 0)
#define CONF_RX_RESET (1u << 1)
#define CONF_TX_FIFO_RESET (1u << 2)
#define CONF_RX_FIFO_RESET (1u << 3)
#define CONF_TX_START (1u << 4)
#define CONF_RX_START (1u << 5)
#define LINK_STOP (1u << 28)
#define LINK_START (1u << 29)
#define LINK_RESTART (1u << 30)
// interrupt bits (i2s_struct.h order, unverified): 0 rx_take, 1 tx_put, 2 rx_wfull, 3 rx_rempty, 4 tx_wfull, 5 tx_rempty,
// 6 rx_hung, 7 tx_hung, 8 in_done, 9 in_suc_eof, 10 in_err_eof, 11 out_done, 12 out_eof, 13 in_dscr_err, 14 out_dscr_err,
// 15 in_dscr_empty, 16 out_total_eof
enum { I_TX_REMPTY = 5, I_IN_DONE = 8, I_IN_SUC_EOF = 9, I_OUT_DONE = 11, I_OUT_EOF = 12, I_IN_DSCR_ERR = 13, I_OUT_DSCR_ERR = 14, I_OUT_TOTAL_EOF = 16 };

static int irq_source(const struct esp32_i2s *s) { return s->port ? ESP32_I2S1_IRQ : ESP32_I2S0_IRQ; }

static void irq_update(struct esp32_i2s *s)
{
    s->r[R_INT_ST] = s->r[R_INT_RAW] & s->r[R_INT_ENA];
    x32_irq_set(irq_source(s), s->r[R_INT_ST] != 0);
}
static void raise(struct esp32_i2s *s, int bit) { s->r[R_INT_RAW] |= 1u << bit; irq_update(s); }

static void dma_events(struct esp32_i2s *s, int ev, int tx)
{
    if (tx) {
        if (ev & DMA_EV_DESC_DONE) raise(s, I_OUT_DONE);
        if (ev & DMA_EV_EOF) raise(s, I_OUT_EOF);
        if (ev & DMA_EV_TOTAL_EOF) raise(s, I_OUT_TOTAL_EOF);
        if (ev & DMA_EV_DSCR_ERR) raise(s, I_OUT_DSCR_ERR);
    } else {
        if (ev & DMA_EV_DESC_DONE) raise(s, I_IN_DONE);
        if (ev & DMA_EV_EOF) raise(s, I_IN_SUC_EOF);
        if (ev & DMA_EV_DSCR_ERR) raise(s, I_IN_DSCR_ERR);
    }
}

void esp32_i2s_init(struct esp32_i2s *s, int port)
{
    memset(s, 0, sizeof *s);
    s->port = port; s->base = port ? ESP32_I2S1_BASE : ESP32_I2S0_BASE;
    esp32_i2s_reset(s);
}

void esp32_i2s_reset(struct esp32_i2s *s)
{
    esp32_i2s_sink_fn sk = s->sink; void *skc = s->sink_ctx; esp32_i2s_src_fn sr = s->src; void *src = s->src_ctx; uint64_t apll = s->apll_hz;
    memset(s->r, 0, sizeof s->r);
    memset(&s->out, 0, sizeof s->out); memset(&s->in, 0, sizeof s->in);
    s->tx_n = s->tx_head = s->rx_n = 0; s->tx_on = s->rx_on = 0; s->tx_next = s->rx_next = UINT64_MAX;
    s->words_sent = 0; s->slot_phase = 0; s->rx_words_done = 0;
    s->sink = sk; s->sink_ctx = skc; s->src = sr; s->src_ctx = src; s->apll_hz = apll;
    s->r[R_SAMPLE_RATE] = 0x00004608 | 0;    // reset: TX/RX_BCK_DIV_NUM = 6 / 24 style defaults are not documented; pick benign values
    s->r[R_CLKM_CONF] = 0;
}

void esp32_i2s_set_apll_hz(struct esp32_i2s *s, uint64_t hz) { s->apll_hz = hz; }
void esp32_i2s_set_sink(struct esp32_i2s *s, esp32_i2s_sink_fn fn, void *ctx) { s->sink = fn; s->sink_ctx = ctx; }
void esp32_i2s_set_source(struct esp32_i2s *s, esp32_i2s_src_fn fn, void *ctx) { s->src = fn; s->src_ctx = ctx; }

static int bits_mod(const struct esp32_i2s *s, int tx) { int b = s->r[R_SAMPLE_RATE] >> (tx ? 12 : 18) & 0x3F; return b ? b : 16; }

uint64_t esp32_i2s_bck_ticks_fp(const struct esp32_i2s *s, int tx)
{
    uint32_t cm = s->r[R_CLKM_CONF];
    uint32_t n = cm & 0xFF, b = cm >> 8 & 0x3F, a = cm >> 14 & 0x3F;
    if (n == 0) n = 1;
    if (a == 0) a = 1;
    uint64_t div_fp = ((uint64_t)n << 16) + ((uint64_t)b << 16) / a;    // N + B/A
    uint32_t bck = s->r[R_SAMPLE_RATE] >> (tx ? 0 : 6) & 0x3F;
    if (bck == 0) bck = 1;
    uint64_t src_ticks_fp;                                              // ticks per source clock, 16.16
    uint64_t hz = 480000000ull;
    if ((cm & (1u << 21)) && s->apll_hz) src_ticks_fp = (hz << 16) / s->apll_hz;
    else src_ticks_fp = (hz << 16) / 160000000ull;                      // PLL_D2 = 160 MHz
    return (src_ticks_fp * div_fp >> 16) * bck;
}

// FIFO word holds two 16-bit samples (FIFO_CONF modes 0/1) or one 32-bit sample (2/3).
static int samples_per_word(const struct esp32_i2s *s, int tx)
{
    uint32_t mod = s->r[R_FIFO_CONF] >> (tx ? 16 : 16) & 7;   // TX and RX modes share FIFO_CONF bits 18:16 in this model
    (void)tx;
    return mod < 2 ? 2 : 1;
}

uint64_t esp32_i2s_word_ticks_fp(const struct esp32_i2s *s, int tx)
{
    return esp32_i2s_bck_ticks_fp(s, tx) * bits_mod(s, tx) * samples_per_word(s, tx);
}

static uint64_t ticks_from_fp(uint64_t fp) { return (fp + 0x8000) >> 16; }

static void tx_refill(struct esp32_i2s *s)
{
    uint8_t b[4]; int ev = 0;
    while (s->tx_n < ESP32_I2S_FIFO_WORDS && s->out.running) {
        if (esp32_dma_pull(&s->out, b, 4, &ev) < 4) break;
        s->txf[(s->tx_head + s->tx_n++) % ESP32_I2S_FIFO_WORDS] = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
    }
    dma_events(s, ev, 1);
}

static void tx_start(struct esp32_i2s *s)
{
    uint64_t now = XE.tick;
    s->tx_on = 1;
    s->t_first = now;
    s->words_sent = 0;
    tx_refill(s);
    s->tx_next = now + 1;   // first word one tick after start (first-slot delay is not measured)
}

void esp32_i2s_write(struct esp32_i2s *s, uint32_t off, uint32_t v)
{
    uint32_t i = off / 4;
    if (i >= sizeof s->r / sizeof s->r[0]) return;
    uint64_t now = XE.tick;
    switch (i) {
    case R_CONF: {
        uint32_t old = s->r[i];
        s->r[i] = v & ~(CONF_TX_RESET | CONF_RX_RESET | CONF_TX_FIFO_RESET | CONF_RX_FIFO_RESET);
        if (v & (CONF_TX_RESET | CONF_TX_FIFO_RESET)) { s->tx_n = 0; s->tx_head = 0; s->tx_on = 0; s->tx_next = UINT64_MAX; }
        if (v & (CONF_RX_RESET | CONF_RX_FIFO_RESET)) { s->rx_n = 0; s->rx_on = 0; s->rx_next = UINT64_MAX; }
        if ((v & CONF_TX_START) && !(old & CONF_TX_START)) tx_start(s);
        if (!(v & CONF_TX_START)) { s->tx_on = 0; s->tx_next = UINT64_MAX; }
        if ((v & CONF_RX_START) && !(old & CONF_RX_START)) { s->rx_on = 1; s->rx_words_done = 0; s->rx_next = now + 1; }
        if (!(v & CONF_RX_START)) { s->rx_on = 0; s->rx_next = UINT64_MAX; }
        return;
    }
    case R_OUT_LINK:
        s->r[i] = v & ~(LINK_START | LINK_RESTART | LINK_STOP);
        if (v & LINK_STOP) esp32_dma_stop(&s->out);
        if (v & (LINK_START | LINK_RESTART)) {
            esp32_dma_start(&s->out, 0x3FF00000u | (s->r[i] & 0xFFFFF));
            if (s->tx_on) tx_refill(s);
        }
        return;
    case R_IN_LINK:
        s->r[i] = v & ~(LINK_START | LINK_RESTART | LINK_STOP);
        if (v & LINK_STOP) esp32_dma_stop(&s->in);
        if (v & (LINK_START | LINK_RESTART)) esp32_dma_start(&s->in, 0x3FF00000u | (s->r[i] & 0xFFFFF));
        return;
    case R_INT_CLR: s->r[R_INT_RAW] &= ~v; irq_update(s); return;
    case R_INT_ENA: s->r[i] = v; irq_update(s); return;
    case R_INT_RAW: case R_INT_ST: return;
    default: s->r[i] = v;
    }
}

uint32_t esp32_i2s_read(struct esp32_i2s *s, uint32_t off)
{
    uint32_t i = off / 4;
    if (i >= sizeof s->r / sizeof s->r[0]) return 0;
    if (i == R_STATE) return (s->tx_on && s->tx_n == 0) ? 1u : 0;   // bit 0: TX FIFO empty (inferred)
    return s->r[i];
}

uint64_t esp32_i2s_due(const struct esp32_i2s *s)
{
    uint64_t a = s->tx_on ? s->tx_next : UINT64_MAX, b = s->rx_on ? s->rx_next : UINT64_MAX;
    return a < b ? a : b;
}

static void emit_word_tx(struct esp32_i2s *s, uint32_t w, uint64_t t, uint64_t slot)
{
    int bits = bits_mod(s, 1);
    if (!s->sink) return;
    if (samples_per_word(s, 1) == 2) {
        uint32_t left = w & 0xFFFF, right = w >> 16;     // right-first, MSB shifting and channel mode flags are not modelled
        s->sink(s->sink_ctx, 0, left, 16, t);
        s->sink(s->sink_ctx, 1, right, 16, t + slot);
    } else {
        s->sink(s->sink_ctx, (int)(s->words_sent & 1), w, bits > 32 ? 32 : bits, t);
    }
}

void esp32_i2s_event(struct esp32_i2s *s, uint64_t now)
{
    while (s->tx_on && s->tx_next <= now) {
        uint64_t wt = ticks_from_fp(esp32_i2s_word_ticks_fp(s, 1));
        if (wt == 0) wt = 1;
        if (s->tx_n == 0) {
            raise(s, I_TX_REMPTY);
            s->tx_next = UINT64_MAX;          // underrun: wire idles until software or DMA restarts it
            s->tx_on = 0;
            break;
        }
        uint32_t w = s->txf[s->tx_head];
        s->tx_head = (s->tx_head + 1) % ESP32_I2S_FIFO_WORDS; s->tx_n--;
        emit_word_tx(s, w, s->tx_next, wt / samples_per_word(s, 1));
        s->words_sent++;
        tx_refill(s);
        s->tx_next += wt;
        if (s->tx_n == 0 && !s->out.running) { /* last word leaves; underrun is reported on the next slot */ }
    }
    while (s->rx_on && s->rx_next <= now) {
        uint64_t wt = ticks_from_fp(esp32_i2s_word_ticks_fp(s, 0));
        if (wt == 0) wt = 1;
        uint32_t w = 0;
        if (s->src) {
            if (samples_per_word(s, 0) == 2) w = (s->src(s->src_ctx, 0, 16, s->rx_next) & 0xFFFF) | s->src(s->src_ctx, 1, 16, s->rx_next + wt / 2) << 16;
            else w = s->src(s->src_ctx, 0, bits_mod(s, 0), s->rx_next);
        }
        uint8_t b[4] = { (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)(w >> 16), (uint8_t)(w >> 24) };
        s->rx_words_done++;
        uint32_t eofn = s->r[R_RXEOF_NUM];
        int ev = 0, last = eofn && s->rx_words_done >= eofn;
        esp32_dma_push(&s->in, b, 4, last, &ev);
        dma_events(s, ev, 0);
        if (last) s->rx_words_done = 0;
        s->rx_next += wt;
    }
}

int esp32_i2s_line_level(const struct esp32_i2s *s, int line, uint64_t tick)
{
    if (!s->tx_on || tick < s->t_first) return line == 1 ? 1 : 0;
    uint64_t bck = ticks_from_fp(esp32_i2s_bck_ticks_fp(s, 1));
    if (!bck) return 0;
    uint64_t t = tick - s->t_first, bm = bits_mod(s, 1);
    if (line == 0) return t % bck >= bck / 2;
    return (t / (bck * bm)) & 1 ? 1 : 0;   // WS: 0 = left slot, 1 = right
}

// ---- x32 device glue: I2S0 and I2S1 ----
static struct esp32_i2s i2s_m[2];
struct esp32_i2s *x32_i2s_model(int port) { return &i2s_m[port & 1]; }

#define I2S_DEV(N, BASE) \
    static uint32_t i2s##N##_read(uint32_t a, uint32_t pc, uint32_t *x) { (void)pc; (void)x; esp32_i2s_event(&i2s_m[N], XE.tick); return esp32_i2s_read(&i2s_m[N], a - (BASE)); } \
    static void i2s##N##_write(uint32_t a, uint32_t v, uint32_t pc, uint32_t *x) { (void)pc; (void)x; esp32_i2s_event(&i2s_m[N], XE.tick); esp32_i2s_write(&i2s_m[N], a - (BASE), v); } \
    static uint64_t i2s##N##_due(void) { return esp32_i2s_due(&i2s_m[N]); } \
    static void i2s##N##_event(uint64_t t) { esp32_i2s_event(&i2s_m[N], t); } \
    static void i2s##N##_reset(bool power_on) { (void)power_on; esp32_i2s_reset(&i2s_m[N]); }
I2S_DEV(0, ESP32_I2S0_BASE)
I2S_DEV(1, ESP32_I2S1_BASE)

void esp32_i2s_register(void)
{
    esp32_i2s_init(&i2s_m[0], 0);
    esp32_i2s_init(&i2s_m[1], 1);
    x32_dev_t d0 = { .name = "i2s0", .base = ESP32_I2S0_BASE, .size = 0x100, .reset = i2s0_reset, .read = i2s0_read, .write = i2s0_write, .next_event = i2s0_due, .event = i2s0_event };
    x32_dev_t d1 = { .name = "i2s1", .base = ESP32_I2S1_BASE, .size = 0x100, .reset = i2s1_reset, .read = i2s1_read, .write = i2s1_write, .next_event = i2s1_due, .event = i2s1_event };
    x32_dev_register(&d0);
    x32_dev_register(&d1);
}
