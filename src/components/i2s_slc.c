// I2S + SLC DMA model. Register layout follows pvvx/esp8266web include/hw/i2s_reg.h and slc_register.h.
//  - I2S transmit/receive clock: 160 MHz / (CLKM_DIV_NUM * BCK_DIV_NUM) = BCK; one 32-bit FIFO word every 32 BCK for
//    16-bit samples (both channels in one word) and BITS_MOD BCK for wider ones. E.tick runs at 160 MHz, so one word
//    lasts CLKM_DIV * BCK_DIV * bits * (2 if bits <= 16) ticks. Slave mode is clocked like master (no external clock).
//  - 128-word TX and RX FIFOs; I2STXFIFO / I2SRXFIFO are the CPU ports. With FIFO_CONF.DSCR_EN the FIFOs are fed and
//    drained by the SLC: the SLC RX link (memory -> peripheral) fills the I2S TX FIFO, the SLC TX link (peripheral ->
//    memory) drains the I2S RX FIFO.
//  - Descriptors (3 words): [11:0] blocksize, [23:12] datalen, [29] sub_sof, [30] eof, [31] owner (1 = DMA); buf; next.
//    A finished descriptor is written back with owner cleared (and datalen/eof for the TX link); a next descriptor the
//    DMA does not own stops the link and raises *_DSCR_ERR / TX_DSCR_EMPTY, as on hardware.
//  - Both blocks share CPU interrupt INUM_SLC. TX pin routing (IOMUX func 1: GPIO15=BCK, GPIO2=WS, GPIO3=DATA) is
//    modelled on hardware-verified timing (hwtest11: 160 MHz / (clkm*bck), transitions on BCK fall, sample on BCK rise,
//    left-justified [31:16] on WS=0 and [15:0] on WS=1, underrun repeats last popped word, CONF=0xF clears FIFO + tx_hold
//    without resetting the stopped BCK serializer). RX pins (12/14/13) are not modelled; use the taps.
#include "../emu.h"
#include "i2s_slc.h"
#include "gpio.h"
#include <string.h>

#define FIFO_WORDS 128u

// I2S registers
enum { I2S_TXFIFO = 0x00, I2S_RXFIFO = 0x04, I2S_CONF = 0x08, I2S_INT_RAW = 0x0C, I2S_INT_ST = 0x10, I2S_INT_ENA = 0x14,
       I2S_INT_CLR = 0x18, I2S_TIMING = 0x1C, I2S_FIFO_CONF = 0x20, I2S_RXEOF_NUM = 0x24, I2S_SINGLE = 0x28, I2S_CHAN = 0x2C };
#define CONF_TX_RESET        (1u << 0)
#define CONF_RX_RESET        (1u << 1)
#define CONF_TXF_RESET       (1u << 2)
#define CONF_RXF_RESET       (1u << 3)
#define CONF_RIGHT_FIRST     (1u << 6)
#define CONF_MSB_RIGHT       (1u << 7)
#define CONF_TX_START        (1u << 8)
#define CONF_RX_START        (1u << 9)
#define CONF_TRANS_MSB_SHIFT (1u << 10)
#define CONF_RESETS          0xFu
#define FC_DSCR_EN (1u << 12)
// I2S interrupt bits
#define II_RX_TAKE (1u << 0)
#define II_TX_PUT (1u << 1)
#define II_RX_WFULL (1u << 2)
#define II_RX_REMPTY (1u << 3)
#define II_TX_WFULL (1u << 4)
#define II_TX_REMPTY (1u << 5)

// SLC registers
enum { SLC_CONF0 = 0x00, SLC_INT_RAW = 0x04, SLC_INT_ST = 0x08, SLC_INT_ENA = 0x0C, SLC_INT_CLR = 0x10, SLC_RX_STATUS = 0x14,
       SLC_RX_FIFO_PUSH = 0x18, SLC_TX_STATUS = 0x1C, SLC_TX_FIFO_POP = 0x20, SLC_RX_LINK = 0x24, SLC_TX_LINK = 0x28,
       SLC_INTVEC_TOHOST = 0x2C, SLC_RX_EOF_DES = 0x48, SLC_TX_EOF_DES = 0x4C, SLC_RXLINK_DSCR = 0x6C, SLC_TXLINK_DSCR = 0x60 };
#define SC_TXLINK_RST (1u << 0)
#define SC_RXLINK_RST (1u << 1)
#define LINK_ADDR 0x000FFFFFu
#define LINK_STOP (1u << 28)
#define LINK_START (1u << 29)
#define LINK_RESTART (1u << 30)
#define LINK_BASE 0x3FF00000u
// SLC interrupt bits
#define SI_RX_START (1u << 8)
#define SI_TX_START (1u << 9)
#define SI_TX_DONE (1u << 14)
#define SI_TX_SUC_EOF (1u << 15)
#define SI_RX_DONE (1u << 16)
#define SI_RX_EOF (1u << 17)
#define SI_TX_DSCR_ERR (1u << 19)
#define SI_RX_DSCR_ERR (1u << 20)
#define SI_TX_DSCR_EMPTY (1u << 21)

typedef struct {
    int active;                 // link running
    uint32_t desc;              // current descriptor address (0: none loaded)
    uint32_t buf, pos, len;     // data pointer, bytes done, bytes available (RX link: datalen; TX link: capacity)
    uint32_t next;              // next descriptor from the loaded one
    uint32_t start_addr;        // address latched by START (shown in the register)
} link_t;

static struct {
    uint32_t conf, timing, fifo_conf, eof_num, single, chan;
    uint32_t raw, ena;
    uint32_t tx[FIFO_WORDS], rx[FIFO_WORDS];
    unsigned tx_n, tx_r, rx_n, rx_r;
    uint32_t tx_hold, tx_shift;
    uint8_t  bit_idx, bck_lv, ws_lv, dat_lv, half_mode;
    uint64_t due;
} I2S;

static struct {
    uint32_t conf0, raw, ena, intvec, rx_eof_des, tx_eof_des;
    uint32_t misc[32];          // TOKEN0/1, CONF1, BRIDGE_CONF, RX_DSCR_CONF ... (stored, no behaviour)
    link_t rxl, txl;            // rx link feeds the I2S transmitter, tx link takes from the I2S receiver
} SLC;

i2s_stats_t I2S_STATS;
void (*i2s_tx_sink)(uint32_t word, uint64_t tick);
uint32_t (*i2s_rx_source)(void);
static FILE *out_file, *in_file;

static void irq_sync(void)
{
    int on = (I2S.raw & I2S.ena) || (SLC.raw & SLC.ena);
    if (on) E.irq_lines |= 1u << INUM_SLC; else E.irq_lines &= ~(1u << INUM_SLC);
    irq_update();
}

static void iraise(uint32_t b) { I2S.raw |= b; }
static void sraise(uint32_t b) { SLC.raw |= b; }

static uint32_t i2s_ch_bits(void) { uint32_t b = (I2S.conf >> 12) & 0xF; return b ? b : 16u; }
static uint32_t i2s_bck_ticks(void)
{
    uint32_t c = (I2S.conf >> 16) & 0x3F, b = (I2S.conf >> 22) & 0x3F;
    return (c ? c : 1u) * (b ? b : 1u);
}
static uint32_t half_step_ticks(int bck_lv)
{
    uint32_t bt = i2s_bck_ticks(), lo = bt / 2;
    return bck_lv ? (bt - lo) : lo;
}
static int tx_pins_muxed(void) { return pin_func(15) == 1 || pin_func(2) == 1 || pin_func(3) == 1; }
static int want_half_mode(void) { return (I2S.conf & CONF_TX_START) && tx_pins_muxed() && i2s_bck_ticks() >= 2; }

static void tx_update_pins(void)
{
    uint32_t cb = i2s_ch_bits(), wb = 2u * cb, k = I2S.bit_idx % wb;
    uint32_t ws_k = (k + ((I2S.conf & CONF_TRANS_MSB_SHIFT) ? 1u : 0u)) % wb;
    int ws_sec = ws_k >= cb;
    I2S.ws_lv = (uint8_t)((I2S.conf & CONF_RIGHT_FIRST) ? !ws_sec : ws_sec);
    int d_sec = k >= cb;
    int ch_ws = (I2S.conf & CONF_RIGHT_FIRST) ? !d_sec : d_sec;
    int upper = (ch_ws != 0) == ((I2S.conf & CONF_MSB_RIGHT) != 0);
    uint32_t half16 = upper ? (I2S.tx_shift >> 16) : (I2S.tx_shift & 0xFFFFu);
    uint32_t b = k % cb;
    I2S.dat_lv = (uint8_t)((half16 >> (cb - 1u - b)) & 1u);
}

int i2s_pin_level(int pin, int func)
{
    if (func != 1) return -1;
    if (pin == 15) return I2S.bck_lv;
    if (pin == 2)  return I2S.ws_lv;
    if (pin == 3)  return I2S.dat_lv;
    return -1;
}

uint32_t i2s_word_ticks(void)
{
    uint32_t bits = i2s_ch_bits();
    return i2s_bck_ticks() * bits * (bits <= 16 ? 2u : 1u);
}

static int running(void) { return (I2S.conf & (CONF_TX_START | CONF_RX_START)) != 0; }

// ---- descriptors
static void desc_load(link_t *l, uint32_t addr, int tx_link)
{
    uint32_t w0 = hle_rd32(addr);
    l->desc = addr;
    l->buf = hle_rd32(addr + 4);
    l->next = hle_rd32(addr + 8);
    l->pos = 0;
    l->len = tx_link ? (w0 & 0xFFF) : ((w0 >> 12) & 0xFFF);
}

static int desc_owned(uint32_t addr) { return (int)(hle_rd32(addr) >> 31); }

// Make sure the RX link has a descriptor with data left; returns 0 when it ran dry.
static int rxl_ready(void)
{
    link_t *l = &SLC.rxl;
    while (l->active) {
        if (l->desc && l->pos < l->len) return 1;
        if (l->desc) {                          // finished: write back and move on
            uint32_t w0 = hle_rd32(l->desc), eof = (w0 >> 30) & 1;
            hle_wr32(l->desc, w0 & 0x7FFFFFFFu);
            I2S_STATS.rxlink_desc++;
            sraise(SI_RX_DONE);
            if (eof) { sraise(SI_RX_EOF); SLC.rx_eof_des = l->desc; }
            uint32_t nx = l->next;
            l->desc = 0;
            if (!nx) { l->active = 0; return 0; }
            if (!desc_owned(nx)) { l->active = 0; sraise(SI_RX_DSCR_ERR); return 0; }
            desc_load(l, nx, 0);
            continue;
        }
        return 0;
    }
    return 0;
}

static void rxl_start(uint32_t addr)
{
    link_t *l = &SLC.rxl;
    memset(l, 0, sizeof *l);
    l->start_addr = addr;
    if (!desc_owned(addr)) { sraise(SI_RX_DSCR_ERR); return; }
    l->active = 1;
    desc_load(l, addr, 0);
    sraise(SI_RX_START);
}

static void txl_start(uint32_t addr)
{
    link_t *l = &SLC.txl;
    memset(l, 0, sizeof *l);
    l->start_addr = addr;
    if (!desc_owned(addr)) { sraise(SI_TX_DSCR_EMPTY); return; }
    l->active = 1;
    desc_load(l, addr, 1);
    sraise(SI_TX_START);
}

static void txl_finish(link_t *l)
{
    uint32_t w0 = hle_rd32(l->desc);
    w0 = (w0 & 0x00000FFFu) | ((l->pos & 0xFFF) << 12) | (1u << 30);   // datalen, eof, owner -> CPU
    hle_wr32(l->desc, w0);
    I2S_STATS.txlink_desc++;
    SLC.tx_eof_des = l->desc;
    sraise(SI_TX_DONE | SI_TX_SUC_EOF);
    uint32_t nx = l->next;
    l->desc = 0;
    if (!nx || !desc_owned(nx)) { l->active = 0; sraise(SI_TX_DSCR_EMPTY); return; }
    desc_load(l, nx, 1);
}

// ---- FIFOs
static void tx_fill(void)
{
    if (!(I2S.fifo_conf & FC_DSCR_EN)) return;
    link_t *l = &SLC.rxl;
    if (I2S.tx_n > FIFO_WORDS / 2) return;      // the DMA refills in bursts once the FIFO is half empty
    while (I2S.tx_n < FIFO_WORDS && rxl_ready()) {
        I2S.tx[(I2S.tx_r + I2S.tx_n++) % FIFO_WORDS] = hle_rd32(l->buf + l->pos);
        l->pos += 4;
    }
    rxl_ready();                                // retire a descriptor that has just emptied
}

static void rx_drain(void)
{
    if (!(I2S.fifo_conf & FC_DSCR_EN)) return;
    link_t *l = &SLC.txl;
    uint32_t lim_words = I2S.eof_num & 0xFFFFFF;
    while (I2S.rx_n && l->active && l->desc) {
        uint32_t cap = l->len;
        if (lim_words && lim_words * 4 < cap) cap = lim_words * 4;
        if (l->pos + 4 > cap) { txl_finish(l); continue; }
        hle_wr32(l->buf + l->pos, I2S.rx[I2S.rx_r]);
        I2S.rx_r = (I2S.rx_r + 1) % FIFO_WORDS;
        I2S.rx_n--;
        l->pos += 4;
        if (l->pos + 4 > cap) txl_finish(l);
    }
}

static uint32_t src_word(void)
{
    if (i2s_rx_source) return i2s_rx_source();
    uint32_t w = 0;
    if (in_file && fread(&w, 4, 1, in_file) != 1) { fclose(in_file); in_file = NULL; w = 0; }
    return w;
}

static void word_slot(uint64_t when)
{
    if (I2S.conf & CONF_TX_START) {
        tx_fill();
        uint32_t w;
        if (I2S.tx_n) {
            w = I2S.tx[I2S.tx_r];
            I2S.tx_r = (I2S.tx_r + 1) % FIFO_WORDS;
            I2S.tx_n--;
            I2S.tx_hold = w;
        } else {
            I2S_STATS.tx_underruns++;
            iraise(II_TX_REMPTY);
            w = I2S.tx_hold;
        }
        if (!I2S.half_mode) I2S.tx_shift = I2S.tx_hold;
        I2S_STATS.tx_words++;
        if (i2s_tx_sink) i2s_tx_sink(w, when);
        if (out_file) fwrite(&w, 4, 1, out_file);
        if (I2S.tx_n <= ((I2S.fifo_conf >> 6) & 0x3F)) iraise(II_TX_PUT);
    }
    if (I2S.conf & CONF_RX_START) {
        uint32_t w = src_word();
        I2S_STATS.rx_words++;
        if (I2S.rx_n == FIFO_WORDS) {
            I2S_STATS.rx_overruns++;
            iraise(II_RX_WFULL);
        } else {
            I2S.rx[(I2S.rx_r + I2S.rx_n++) % FIFO_WORDS] = w;
            rx_drain();
            unsigned thr = I2S.fifo_conf & 0x3F;
            if (thr && I2S.rx_n >= thr) iraise(II_RX_TAKE);
        }
    }
}

uint64_t i2s_slc_due(void) { return I2S.due; }

void i2s_slc_event(uint64_t now)
{
    if (I2S.half_mode) {
        int guard = 4096 * 64;
        while (I2S.due != UINT64_MAX && I2S.due <= now && guard--) {
            uint64_t due = I2S.due;
            I2S.bck_lv ^= 1u;
            if (I2S.bck_lv == 0) {
                uint32_t wb = 2u * i2s_ch_bits();
                if (++I2S.bit_idx >= wb) {
                    I2S.bit_idx = 0;
                    I2S.tx_shift = I2S.tx_hold;
                    word_slot(due);
                }
                tx_update_pins();
            }
            uint64_t t = due > gpio_last_eval_tick ? due : gpio_last_eval_tick;
            E.tick = t;
            gpio_eval();
            E.tick = now;
            if (want_half_mode()) {
                I2S.due = due + half_step_ticks(I2S.bck_lv);
            } else {
                I2S.half_mode = 0;
                I2S.due = running() ? due + i2s_word_ticks() : UINT64_MAX;
                break;
            }
        }
        if (I2S.half_mode && I2S.due != UINT64_MAX && I2S.due <= now)
            I2S.due = now + half_step_ticks(I2S.bck_lv);
    } else {
        uint32_t step = i2s_word_ticks();
        int guard = 4096;
        while (I2S.due != UINT64_MAX && I2S.due <= now && guard--) {
            word_slot(I2S.due);
            I2S.due = running() ? I2S.due + step : UINT64_MAX;
        }
        if (I2S.due != UINT64_MAX && I2S.due <= now) I2S.due = now + step;   // fell too far behind: resynchronise
    }
    irq_sync();
}

void i2s_slc_reset(void)
{
    memset(&I2S, 0, sizeof I2S);
    memset(&SLC, 0, sizeof SLC);
    I2S.due = UINT64_MAX;
    memset(&I2S_STATS, 0, sizeof I2S_STATS);
}

// ---- register access
static uint32_t i2s_rd(uint32_t off)
{
    switch (off) {
    case I2S_TXFIFO: return 0;
    case I2S_RXFIFO: {
        if (!I2S.rx_n) { iraise(II_RX_REMPTY); irq_sync(); return 0; }
        uint32_t w = I2S.rx[I2S.rx_r];
        I2S.rx_r = (I2S.rx_r + 1) % FIFO_WORDS;
        I2S.rx_n--;
        return w;
    }
    case I2S_CONF: return I2S.conf;
    case I2S_INT_RAW: return I2S.raw;
    case I2S_INT_ST: return I2S.raw & I2S.ena;
    case I2S_INT_ENA: return I2S.ena;
    case I2S_TIMING: return I2S.timing;
    case I2S_FIFO_CONF: return I2S.fifo_conf;
    case I2S_RXEOF_NUM: return I2S.eof_num;
    case I2S_SINGLE: return I2S.single;
    case I2S_CHAN: return I2S.chan;
    }
    return 0;
}

static void i2s_wr(uint32_t off, uint32_t v)
{
    switch (off) {
    case I2S_TXFIFO:
        if (I2S.tx_n == FIFO_WORDS) iraise(II_TX_WFULL);
        else I2S.tx[(I2S.tx_r + I2S.tx_n++) % FIFO_WORDS] = v;
        break;
    case I2S_RXFIFO: break;
    case I2S_CONF: {
        int was_run = running(), was_half = I2S.half_mode;
        if (v & CONF_TXF_RESET) { I2S.tx_n = I2S.tx_r = 0; I2S.tx_hold = 0; }
        if (v & CONF_RXF_RESET) I2S.rx_n = I2S.rx_r = 0;
        if ((v & CONF_TX_RESET) && ((I2S.conf | v) & CONF_TX_START)) {
            I2S.bck_lv = 0; I2S.bit_idx = 0; I2S.tx_shift = 0;
            tx_update_pins();
            if (tx_pins_muxed()) gpio_eval();
        }
        I2S.conf = v & ~CONF_RESETS;            // the reset bits are pulses
        int wh = want_half_mode();
        if (!running()) {
            I2S.half_mode = 0;
            I2S.due = UINT64_MAX;
        } else if (!was_run || wh != was_half || I2S.due == UINT64_MAX) {
            I2S.half_mode = (uint8_t)wh;
            I2S.due = E.tick + (wh ? half_step_ticks(I2S.bck_lv) : i2s_word_ticks());
        }
        break;
    }
    case I2S_INT_RAW: break;
    case I2S_INT_ENA: I2S.ena = v & 0xFF; break;
    case I2S_INT_CLR: I2S.raw &= ~v; break;
    case I2S_TIMING: I2S.timing = v; break;
    case I2S_FIFO_CONF: I2S.fifo_conf = v; break;
    case I2S_RXEOF_NUM: I2S.eof_num = v; break;
    case I2S_SINGLE: I2S.single = v; break;
    case I2S_CHAN: I2S.chan = v; break;
    }
    irq_sync();
}

void i2s_iomux_changed(void)
{
    if (!running()) return;
    int wh = want_half_mode();
    if (wh != I2S.half_mode) {
        I2S.half_mode = (uint8_t)wh;
        I2S.due = E.tick + (wh ? half_step_ticks(I2S.bck_lv) : i2s_word_ticks());
        soc_schedule();
    }
}

static uint32_t slc_rd(uint32_t off)
{
    switch (off) {
    case SLC_CONF0: return SLC.conf0;
    case SLC_INT_RAW: return SLC.raw;
    case SLC_INT_ST: return SLC.raw & SLC.ena;
    case SLC_INT_ENA: return SLC.ena;
    case SLC_RX_STATUS: return 2;               // FIFO empty
    case SLC_TX_STATUS: return 2;
    case SLC_RX_LINK: return SLC.rxl.start_addr & LINK_ADDR;
    case SLC_TX_LINK: return SLC.txl.start_addr & LINK_ADDR;
    case SLC_INTVEC_TOHOST: return SLC.intvec;
    case SLC_RX_EOF_DES: return SLC.rx_eof_des;
    case SLC_TX_EOF_DES: return SLC.tx_eof_des;
    case SLC_RXLINK_DSCR: return SLC.rxl.desc;
    case SLC_TXLINK_DSCR: return SLC.txl.desc;
    case 0x78: return 0x091700;                 // SLC_DATE
    case 0x7C: return 0;                        // SLC_ID
    }
    return off < 0x80 ? SLC.misc[off / 4] : 0;
}

static void slc_wr(uint32_t off, uint32_t v)
{
    switch (off) {
    case SLC_CONF0:
        SLC.conf0 = v & ~(SC_TXLINK_RST | SC_RXLINK_RST | 0xCu);
        if (v & SC_RXLINK_RST) memset(&SLC.rxl, 0, sizeof SLC.rxl);
        if (v & SC_TXLINK_RST) memset(&SLC.txl, 0, sizeof SLC.txl);
        break;
    case SLC_INT_ENA: SLC.ena = v; break;
    case SLC_INT_CLR: SLC.raw &= ~v; break;
    case SLC_INTVEC_TOHOST: SLC.intvec = v; break;
    case SLC_RX_STATUS: case SLC_TX_STATUS: case 0x78: case 0x7C: break;
    case SLC_RX_LINK:
    case SLC_TX_LINK: {
        link_t *l = off == SLC_RX_LINK ? &SLC.rxl : &SLC.txl;
        l->start_addr = v & LINK_ADDR;          // kept without START too: the Arduino core writes the address first
        if (v & LINK_STOP) l->active = 0;
        if (v & LINK_START) {
            if (off == SLC_RX_LINK) rxl_start(LINK_BASE | (v & LINK_ADDR)); else txl_start(LINK_BASE | (v & LINK_ADDR));
        } else if ((v & LINK_RESTART) && l->desc) l->active = 1;
        tx_fill();
        rx_drain();
        break;
    }
    default:
        if (off < 0x80) SLC.misc[off / 4] = v;
        break;
    }
    irq_sync();
}

int i2s_slc_read(uint32_t off, uint32_t *v)
{
    if (off >= I2S_OFF && off < I2S_END) { *v = i2s_rd(off - I2S_OFF); return 1; }
    if (off >= SLC_OFF && off < SLC_END) { *v = slc_rd(off - SLC_OFF); return 1; }
    return 0;
}

int i2s_slc_write(uint32_t off, uint32_t v)
{
    if (off >= I2S_OFF && off < I2S_END) { i2s_wr(off - I2S_OFF, v); return 1; }
    if (off >= SLC_OFF && off < SLC_END) { slc_wr(off - SLC_OFF, v); return 1; }
    return 0;
}

int i2s_open_out_file(const char *path) { i2s_close_files(); out_file = fopen(path, "wb"); return out_file != NULL; }
int i2s_open_in_file(const char *path) { if (in_file) fclose(in_file); in_file = fopen(path, "rb"); return in_file != NULL; }
void i2s_close_files(void) { if (out_file) fclose(out_file); out_file = NULL; if (in_file) fclose(in_file); in_file = NULL; }
