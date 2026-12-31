#include "esp32_spi.h"
#include <string.h>

// register word indices
enum { R_CMD = 0x00 / 4, R_ADDR = 0x04 / 4, R_CTRL = 0x08 / 4, R_CLOCK = 0x18 / 4, R_USER = 0x1C / 4, R_USER1 = 0x20 / 4,
       R_USER2 = 0x24 / 4, R_MOSI_DLEN = 0x28 / 4, R_MISO_DLEN = 0x2C / 4, R_PIN = 0x34 / 4, R_SLAVE = 0x38 / 4,
       R_W0 = 0x80 / 4, R_DMA_CONF = 0x100 / 4, R_DMA_OUT_LINK = 0x104 / 4, R_DMA_IN_LINK = 0x108 / 4,
       R_DMA_INT_ENA = 0x110 / 4, R_DMA_INT_RAW = 0x114 / 4, R_DMA_INT_ST = 0x118 / 4, R_DMA_INT_CLR = 0x11C / 4 };
#define CMD_USR (1u << 18)
#define USER_DOUTDIN (1u << 0)
#define USER_CS_SETUP (1u << 5)
#define USER_CS_HOLD (1u << 4)
#define USER_WR_BYTE_ORDER (1u << 10)
#define USER_RD_BYTE_ORDER (1u << 11)
#define USER_MOSI (1u << 27)
#define USER_MISO (1u << 28)
#define USER_DUMMY (1u << 29)
#define USER_ADDR (1u << 30)
#define USER_COMMAND (1u << 31)
#define CTRL_WR_BIT_ORDER (1u << 26)
#define CTRL_RD_BIT_ORDER (1u << 25)
#define SLAVE_TRANS_DONE (1u << 4)
#define SLAVE_TRANS_INTEN (1u << 9)
#define DMA_CONF_OUT_RST (1u << 4)
#define DMA_CONF_IN_RST (1u << 2)
#define LINK_STOP (1u << 28)
#define LINK_START (1u << 29)
#define LINK_RESTART (1u << 30)
// DMA interrupt bits
enum { DI_IN_DONE, DI_IN_SUC_EOF, DI_IN_ERR_EOF, DI_OUT_DONE, DI_OUT_EOF, DI_OUT_TOTAL_EOF, DI_IN_DSCR_ERR, DI_OUT_DSCR_ERR };

static int irq_source(const struct esp32_spi *s) { return s->bus == 2 ? ESP32_SPI_HSPI_IRQ : ESP32_SPI_VSPI_IRQ; }

static void irq_update(struct esp32_spi *s)
{
    uint32_t st = s->r[R_DMA_INT_RAW] & s->r[R_DMA_INT_ENA];
    s->r[R_DMA_INT_ST] = st;
    int lvl = st != 0 || ((s->r[R_SLAVE] & SLAVE_TRANS_DONE) && (s->r[R_SLAVE] & SLAVE_TRANS_INTEN));
    x32_irq_set(irq_source(s), lvl);
}

void esp32_spi_init(struct esp32_spi *s, int bus)
{
    memset(s, 0, sizeof *s);
    s->bus = bus;
    s->base = bus == 2 ? ESP32_SPI_HSPI_BASE : ESP32_SPI_VSPI_BASE;
    esp32_spi_reset(s);
}

void esp32_spi_reset(struct esp32_spi *s)
{
    esp32_spi_slave_fn f = s->slave; void *c = s->slave_ctx;
    memset(s->r, 0, sizeof s->r);
    s->busy_until = 0; s->txlog_n = 0; s->nbits_total = 0;
    memset(&s->out, 0, sizeof s->out); memset(&s->in, 0, sizeof s->in);
    s->slave = f; s->slave_ctx = c;
    s->r[R_CLOCK] = 0x80003043;     // reset value in the ESP-IDF header: CLK_EQU_SYSCLK, div 1... (inferred, treat as 80 MHz)
}

void esp32_spi_set_slave(struct esp32_spi *s, esp32_spi_slave_fn fn, void *ctx) { s->slave = fn; s->slave_ctx = ctx; }

static uint32_t clk_apb(const struct esp32_spi *s)
{
    uint32_t c = s->r[R_CLOCK];
    if (c & (1u << 31)) return 1;
    return ((c >> 18 & 0x1FFF) + 1) * ((c >> 12 & 0x3F) + 1);
}

static int width_out(uint32_t user)
{
    if (user & (1u << 15)) return 4;   // FWRITE_QIO
    if (user & (1u << 13)) return 4;   // FWRITE_QUAD
    if (user & (1u << 14)) return 2;   // FWRITE_DIO
    if (user & (1u << 12)) return 2;   // FWRITE_DUAL
    return 1;
}
static int width_in(uint32_t ctrl)
{
    if (ctrl & (1u << 24) || ctrl & (1u << 20)) return 4;   // FREAD_QIO / FREAD_QUAD
    if (ctrl & (1u << 23) || ctrl & (1u << 14)) return 2;   // FREAD_DIO / FREAD_DUAL
    return 1;
}

static void phase_lens(const struct esp32_spi *s, uint32_t *cmdb, uint32_t *addrb, uint32_t *dummy, uint32_t *outb, uint32_t *inb)
{
    uint32_t u = s->r[R_USER];
    *cmdb = u & USER_COMMAND ? (s->r[R_USER2] >> 28) + 1 : 0;
    *addrb = u & USER_ADDR ? (s->r[R_USER1] >> 26) + 1 : 0;
    *dummy = u & USER_DUMMY ? (s->r[R_USER1] & 0xFF) + 1 : 0;
    *outb = u & USER_MOSI ? (s->r[R_MOSI_DLEN] & 0xFFFFFF) + 1 : 0;
    *inb = u & USER_MISO ? (s->r[R_MISO_DLEN] & 0xFFFFFF) + 1 : 0;
    if ((u & USER_DOUTDIN) && *outb && !*inb) *inb = *outb;     // full duplex uses MOSI_DLEN
}

uint64_t esp32_spi_transfer_apb(const struct esp32_spi *s)
{
    uint32_t cmdb, addrb, dummy, outb, inb, u = s->r[R_USER];
    phase_lens(s, &cmdb, &addrb, &dummy, &outb, &inb);
    int wo = width_out(u), wi = width_in(s->r[R_CTRL]);
    uint64_t cyc = cmdb + addrb + dummy;
    uint32_t dcyc = (u & USER_DOUTDIN) ? outb : (outb + wo - 1) / wo + (inb + wi - 1) / wi;
    cyc += dcyc;
    if (u & USER_CS_SETUP) cyc++;
    if (u & USER_CS_HOLD) cyc++;
    return ESP32_SPI_START_APB + cyc * clk_apb(s);
}

static uint8_t tx_byte_from_w(const struct esp32_spi *s, uint32_t k)
{
    uint32_t w = s->r[R_W0 + k / 4 % 16];
    return (uint8_t)(w >> (8 * ((s->r[R_USER] & USER_WR_BYTE_ORDER) ? 3 - k % 4 : k % 4)));
}
static void rx_byte_to_w(struct esp32_spi *s, uint32_t k, uint8_t b)
{
    uint32_t i = R_W0 + k / 4 % 16, sh = 8 * ((s->r[R_USER] & USER_RD_BYTE_ORDER) ? 3 - k % 4 : k % 4);
    s->r[i] = (s->r[i] & ~(0xFFu << sh)) | ((uint32_t)b << sh);
}

static uint32_t rev_bits8(uint32_t b) { uint32_t r = 0; for (int i = 0; i < 8; i++) r |= (b >> i & 1) << (7 - i); return r; }

static void start_transfer(struct esp32_spi *s)
{
    uint32_t u = s->r[R_USER], ctrl = s->r[R_CTRL];
    uint32_t cmdb, addrb, dummy, outb, inb;
    phase_lens(s, &cmdb, &addrb, &dummy, &outb, &inb);
    int wo = width_out(u), wi = width_in(ctrl);
    uint64_t now = XE.tick, bit = x32_apb_ticks(clk_apb(s));
    int use_dma = s->out.running || s->in.running;
    uint64_t lead = x32_apb_ticks(ESP32_SPI_START_APB + (use_dma ? ESP32_SPI_DMA_START_APB : 0));
    s->t_start = now;
    s->bit_ticks = bit;
    s->cs_from = now + lead - ((u & USER_CS_SETUP) ? bit : 0);
    uint64_t t = now + lead;
    s->txlog_n = 0;
    int ev = 0;
    // command and address (MSB first, lines: 1 unless QIO/DIO which widen address too; modelled as 1 line = conservative)
    if (cmdb) {
        uint32_t v = s->r[R_USER2] & 0xFFFF;
        if (s->slave) s->slave(s->slave_ctx, 0, v, cmdb, t);
        t += cmdb * bit;
    }
    if (addrb) {
        if (s->slave) s->slave(s->slave_ctx, 1, s->r[R_ADDR] >> (32 - addrb), addrb, t);
        t += addrb * bit;
    }
    t += dummy * bit;
    s->data_from = t;
    uint32_t nbytes_out = (outb + 7) / 8, nbytes_in = (inb + 7) / 8;
    uint8_t buf[4096];
    if (nbytes_out > sizeof buf) nbytes_out = sizeof buf;
    if (nbytes_in > sizeof buf) nbytes_in = sizeof buf;
    if (outb) {
        if (s->out.running) {
            size_t got = esp32_dma_pull(&s->out, buf, nbytes_out, &ev);
            for (size_t k = got; k < nbytes_out; k++) buf[k] = 0;
        } else {
            for (uint32_t k = 0; k < nbytes_out; k++) buf[k] = tx_byte_from_w(s, k);
        }
    }
    // data phase: bytes go to the slave one at a time with their own start tick
    uint8_t rx[4096];
    uint32_t nb = nbytes_out > nbytes_in ? nbytes_out : nbytes_in;
    if (u & USER_DOUTDIN) nb = nbytes_out;
    for (uint32_t k = 0; k < nb; k++) {
        uint32_t bits_left_out = outb > k * 8 ? (outb - k * 8 > 8 ? 8 : outb - k * 8) : 0;
        uint32_t byte_start_cycles = (u & USER_DOUTDIN) ? k * 8 : (k < nbytes_out ? k * 8 / wo : (nbytes_out * 8 + wo - 1) / wo + (k - nbytes_out) * 8 / wi);
        uint64_t tb = t + byte_start_cycles * bit;
        uint32_t o = 0xFF;
        if (k < nbytes_out) {
            o = buf[k];
            if (ctrl & CTRL_WR_BIT_ORDER) o = rev_bits8(o);
            s->tx_bytes_total++;
            if (s->txlog_n < sizeof s->txlog) s->txlog[s->txlog_n++] = (uint8_t)o;
        }
        uint32_t in = 0xFF;
        if (s->slave) {
            if (k < nbytes_out && bits_left_out) in = s->slave(s->slave_ctx, 2, o, wo, tb);
            else in = s->slave(s->slave_ctx, 3, 0xFF, wi, tb);
        }       // no slave: MISO reads high (pulled up, inferred)
        if (ctrl & CTRL_RD_BIT_ORDER) in = rev_bits8(in);
        rx[k] = (uint8_t)in;
    }
    if (inb) {
        uint32_t n = nbytes_in;
        if (s->in.running) esp32_dma_push(&s->in, rx, n, 1, &ev);
        else for (uint32_t k = 0; k < n; k++) rx_byte_to_w(s, k, rx[k]);
    }
    uint32_t dcyc = (u & USER_DOUTDIN) ? outb : (outb + wo - 1) / wo + (inb + wi - 1) / wi;
    t += dcyc * bit;
    if (u & USER_CS_HOLD) t += bit;
    s->cs_to = t;
    s->busy_until = t;
    s->nbits_total = cmdb + addrb + dummy + dcyc;
    // DMA status bits come when the data has moved, at the end of the transfer
    s->out_total_eof_pending = (uint32_t)ev;
}

uint32_t esp32_spi_read(struct esp32_spi *s, uint32_t off)
{
    uint32_t i = off / 4;
    if (i >= sizeof s->r / sizeof s->r[0]) return 0;
    if (i == R_CMD) return s->busy_until ? s->r[R_CMD] | CMD_USR : s->r[R_CMD] & ~CMD_USR;
    return s->r[i];
}

void esp32_spi_write(struct esp32_spi *s, uint32_t off, uint32_t v)
{
    uint32_t i = off / 4;
    if (i >= sizeof s->r / sizeof s->r[0]) return;
    switch (i) {
    case R_CMD:
        s->r[R_CMD] = v;
        if ((v & CMD_USR) && !s->busy_until) start_transfer(s);
        return;
    case R_DMA_OUT_LINK:
        s->r[i] = v & ~(LINK_START | LINK_RESTART | LINK_STOP);
        if (v & LINK_STOP) esp32_dma_stop(&s->out);
        if (v & (LINK_START | LINK_RESTART)) esp32_dma_start(&s->out, 0x3FF00000u | (s->r[i] & 0xFFFFF));
        return;
    case R_DMA_IN_LINK:
        s->r[i] = v & ~(LINK_START | LINK_RESTART | LINK_STOP);
        if (v & LINK_STOP) esp32_dma_stop(&s->in);
        if (v & (LINK_START | LINK_RESTART)) esp32_dma_start(&s->in, 0x3FF00000u | (s->r[i] & 0xFFFFF));
        return;
    case R_DMA_INT_CLR:
        s->r[R_DMA_INT_RAW] &= ~v;
        irq_update(s);
        return;
    case R_DMA_INT_ENA:
        s->r[i] = v; irq_update(s); return;
    case R_SLAVE:
        s->r[i] = v; irq_update(s); return;
    case R_DMA_INT_RAW: case R_DMA_INT_ST:
        return;
    default:
        s->r[i] = v;
    }
}

uint64_t esp32_spi_due(const struct esp32_spi *s) { return s->busy_until ? s->busy_until : UINT64_MAX; }

void esp32_spi_event(struct esp32_spi *s, uint64_t now)
{
    if (!s->busy_until || now < s->busy_until) return;
    s->busy_until = 0;
    s->r[R_CMD] &= ~CMD_USR;
    s->r[R_SLAVE] |= SLAVE_TRANS_DONE;
    uint32_t ev = s->out_total_eof_pending, raw = 0;
    if (ev & DMA_EV_DESC_DONE) raw |= 1u << DI_OUT_DONE;
    if (ev & DMA_EV_EOF) raw |= 1u << DI_OUT_EOF;
    if (ev & DMA_EV_TOTAL_EOF) raw |= 1u << DI_OUT_TOTAL_EOF;
    if (ev & DMA_EV_DSCR_ERR) raw |= 1u << DI_OUT_DSCR_ERR;
    s->r[R_DMA_INT_RAW] |= raw;
    s->out_total_eof_pending = 0;
    irq_update(s);
}

int esp32_spi_line_level(const struct esp32_spi *s, int line, uint64_t tick)
{
    int active = s->cs_to && tick >= s->cs_from && tick < s->cs_to;
    if (line == 1) return !active;
    if (!s->bit_ticks) return line == 0 ? 0 : -1;
    if (line == 0) {
        if (!active || tick < s->t_start) return 0;
        uint64_t k = (tick - s->t_start) / s->bit_ticks;
        return (tick - s->t_start) % s->bit_ticks >= s->bit_ticks / 2 && k < s->nbits_total + 4;
    }
    if (tick < s->data_from || tick >= s->cs_to) return 0;
    uint64_t bit = (tick - s->data_from) / s->bit_ticks, byte = bit / 8;
    if (byte >= s->txlog_n) return byte >= sizeof s->txlog ? -1 : 0;
    return s->txlog[byte] >> (7 - bit % 8) & 1;
}

// ---- x32 device glue: SPI2 (HSPI) and SPI3 (VSPI) ----
static struct esp32_spi spi_m[2];
struct esp32_spi *x32_spi_model(int bus) { return &spi_m[bus == 3]; }
uint64_t x32_spi_bytes(int n) { return spi_m[n & 1].tx_bytes_total; }

#define SPI_DEV(N, IDX, BASE) \
    static uint32_t spi##N##_read(uint32_t a, uint32_t pc, uint32_t *x) { (void)pc; (void)x; esp32_spi_event(&spi_m[IDX], XE.tick); return esp32_spi_read(&spi_m[IDX], a - (BASE)); } \
    static void spi##N##_write(uint32_t a, uint32_t v, uint32_t pc, uint32_t *x) { (void)pc; (void)x; esp32_spi_event(&spi_m[IDX], XE.tick); esp32_spi_write(&spi_m[IDX], a - (BASE), v); } \
    static uint64_t spi##N##_due(void) { return esp32_spi_due(&spi_m[IDX]); } \
    static void spi##N##_event(uint64_t t) { esp32_spi_event(&spi_m[IDX], t); } \
    static void spi##N##_reset(bool power_on) { (void)power_on; esp32_spi_reset(&spi_m[IDX]); spi_m[IDX].bus = N; spi_m[IDX].base = BASE; }
SPI_DEV(2, 0, ESP32_SPI_HSPI_BASE)
SPI_DEV(3, 1, ESP32_SPI_VSPI_BASE)

void esp32_spi_register(void)
{
    esp32_spi_init(&spi_m[0], 2);
    esp32_spi_init(&spi_m[1], 3);
    x32_dev_t d2 = { .name = "spi2", .base = ESP32_SPI_HSPI_BASE, .size = 0x200, .reset = spi2_reset, .read = spi2_read, .write = spi2_write, .next_event = spi2_due, .event = spi2_event };
    x32_dev_t d3 = { .name = "spi3", .base = ESP32_SPI_VSPI_BASE, .size = 0x200, .reset = spi3_reset, .read = spi3_read, .write = spi3_write, .next_event = spi3_due, .event = spi3_event };
    x32_dev_register(&d2);
    x32_dev_register(&d3);
}
