// I2C controllers 0/1 (0x3FF53000, 0x3FF67000), master mode with the command registers and the FIFOs. A transaction is run
// against the attached esp32_i2c_dev when TRANS_START is written; the interrupts rise after the time the bytes take on the
// bus (SCL period from the high/low period registers). Slave mode and SDA/SCL pin signals are not modelled.
#include "esp32_periph_internal.h"

enum {
    I_SCL_LOW = 0x00, I_CTR = 0x04, I_SR = 0x08, I_FIFO_CONF = 0x18, I_DATA = 0x1C, I_INT_RAW = 0x20, I_INT_CLR = 0x24,
    I_INT_ENA = 0x28, I_INT_ST = 0x2C, I_SCL_HIGH = 0x38, I_SCL_START_HOLD = 0x40, I_SCL_RSTART_SETUP = 0x44,
    I_SCL_STOP_HOLD = 0x48, I_SCL_STOP_SETUP = 0x4C, I_COMD0 = 0x58,
    INT_TXFIFO_EMPTY = 1u << 1, INT_ACK_ERR = 1u << 10, INT_TRANS_COMPLETE = 1u << 7, INT_MASTER_COMP = 1u << 6,
    INT_TRANS_START = 1u << 9, INT_END_DETECT = 1u << 12, INT_RXFIFO_FULL = 1u << 0,
    OP_RSTART = 0, OP_WRITE = 1, OP_READ = 2, OP_STOP = 3, OP_END = 4,
};
#define FIFO 32
struct i2c {
    int port;
    uint32_t r[0x100 / 4];
    uint8_t tx[FIFO]; int tx_cnt;
    uint8_t rx[FIFO]; int rx_cnt;
    uint32_t done_raw; uint64_t done_apb; int busy;     // interrupts to raise at done_apb
    struct esp32_i2c_dev dev;
};
static struct i2c bus[2];

void esp32_i2c_attach(int port, const struct esp32_i2c_dev *d)
{
    if (port < 0 || port > 1) return;
    if (d) bus[port].dev = *d; else memset(&bus[port].dev, 0, sizeof bus[port].dev);
}

static void irq_update(struct i2c *c) { esp32_irq_set(ESP32_SRC_I2C0 + c->port, (c->r[I_INT_RAW >> 2] & c->r[I_INT_ENA >> 2]) != 0); }

static uint32_t period(struct i2c *c)       // APB clocks per SCL cycle
{
    uint32_t lo = c->r[I_SCL_LOW >> 2] & 0x3FFF, hi = c->r[I_SCL_HIGH >> 2] & 0x3FFF;
    return lo + hi ? lo + hi : 1;
}

static void run(struct i2c *c, uint64_t apb)
{
    uint64_t t = 0, per = period(c);
    uint32_t raw = INT_TRANS_START;
    int expect_addr = 0, in_txn = 0, abort = 0, rw = 0;
    int txpos = 0;
    for (int i = 0; i < 16 && !abort; i++) {
        uint32_t cmd = c->r[(I_COMD0 >> 2) + i];
        uint32_t op = (cmd >> 11) & 7, n = cmd & 0xFF;
        c->r[(I_COMD0 >> 2) + i] = cmd | (1u << 31);                          // command done
        if (op == OP_RSTART) { t += c->r[I_SCL_RSTART_SETUP >> 2] + c->r[I_SCL_START_HOLD >> 2] + per; expect_addr = 1; in_txn = 1; }
        else if (op == OP_WRITE) {
            for (uint32_t k = 0; k < n; k++) {
                uint8_t b = txpos < c->tx_cnt ? c->tx[txpos++] : 0xFF;
                int ack = 0;
                t += 9 * per;
                if (expect_addr) {
                    rw = b & 1; expect_addr = 0;
                    ack = c->dev.addr ? c->dev.addr(c->dev.ctx, b >> 1, rw) : 0;
                } else ack = c->dev.write ? c->dev.write(c->dev.ctx, b) : 0;
                if ((cmd >> 8 & 1) && ack != (int)((cmd >> 9 & 1) ^ 1)) { raw |= INT_ACK_ERR; abort = 1; break; }   // ack_exp 0 = expect ACK
            }
        } else if (op == OP_READ) {
            for (uint32_t k = 0; k < n; k++) {
                uint8_t b = 0xFF;
                int last = (k == n - 1) && (cmd >> 10 & 1);
                if (c->dev.read) c->dev.read(c->dev.ctx, &b, last);
                if (c->rx_cnt < FIFO) c->rx[c->rx_cnt++] = b;
                t += 9 * per;
            }
        } else if (op == OP_STOP) { t += c->r[I_SCL_STOP_SETUP >> 2] + c->r[I_SCL_STOP_HOLD >> 2] + per; if (in_txn && c->dev.stop) c->dev.stop(c->dev.ctx); in_txn = 0; raw |= INT_TRANS_COMPLETE; break; }
        else if (op == OP_END) { raw |= INT_END_DETECT; break; }
        else break;
    }
    if (abort && in_txn && c->dev.stop) c->dev.stop(c->dev.ctx);
    if (c->tx_cnt && txpos) { memmove(c->tx, c->tx + txpos, c->tx_cnt - txpos); c->tx_cnt -= txpos; }
    raw |= INT_MASTER_COMP;
    c->done_raw = raw; c->done_apb = apb + t; c->busy = 1;
    c->r[I_SR >> 2] |= 1u << 4;                                              // BUS_BUSY
}

static uint32_t rd(void *ctx, uint32_t off, uint64_t cyc)
{
    struct i2c *c = ctx;
    switch (off) {
    case I_DATA: { if (!c->rx_cnt) return 0; uint8_t b = c->rx[0]; memmove(c->rx, c->rx + 1, --c->rx_cnt); return b; }
    case I_INT_ST: return c->r[I_INT_RAW >> 2] & c->r[I_INT_ENA >> 2];
    case I_SR: return (c->r[I_SR >> 2] & ~(0x3Fu << 8 | 0x3Fu << 18)) | ((uint32_t)c->rx_cnt << 8) | ((uint32_t)c->tx_cnt << 18);
    }
    return c->r[(off >> 2) % (0x100 / 4)];
}

static void wr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc)
{
    struct i2c *c = ctx;
    switch (off) {
    case I_DATA: if (c->tx_cnt < FIFO) c->tx[c->tx_cnt++] = (uint8_t)v; return;
    case I_INT_RAW: case I_INT_ST: return;
    case I_INT_CLR: c->r[I_INT_RAW >> 2] &= ~v; irq_update(c); return;
    case I_INT_ENA: c->r[off >> 2] = v; irq_update(c); return;
    case I_FIFO_CONF:
        c->r[off >> 2] = v & ~((1u << 12) | (1u << 13));
        if (v & (1u << 12)) c->rx_cnt = 0;                           // RX_FIFO_RST (assumed bit)
        if (v & (1u << 13)) c->tx_cnt = 0;
        return;
    case I_CTR:
        c->r[off >> 2] = v & ~(1u << 5);
        if ((v >> 5 & 1) && !c->busy) run(c, esp32_apb_now(cyc));
        return;
    }
    c->r[(off >> 2) % (0x100 / 4)] = v;
}

static uint64_t due(void *ctx) { struct i2c *c = ctx; return c->busy ? esp32_apb_cyc(c->done_apb) : UINT64_MAX; }

static void event(void *ctx, uint64_t cyc)
{
    struct i2c *c = ctx;
    c->r[I_INT_RAW >> 2] |= c->done_raw;
    c->r[I_SR >> 2] &= ~(1u << 4);
    c->busy = 0;
    irq_update(c);
}

static void rst(void *ctx, int cold)
{
    struct i2c *c = ctx;
    int p = c->port; struct esp32_i2c_dev d = c->dev;
    memset(c, 0, sizeof *c);
    c->port = p; c->dev = d;
    c->r[I_SCL_LOW >> 2] = 0; c->r[I_SCL_HIGH >> 2] = 0;
    irq_update(c);
}

void esp32_i2c_init(void)
{
    static const struct esp32_bus_ops ops = { rd, wr, due, event, rst };
    bus[0].port = 0; bus[1].port = 1;
    esp32_bus_register("i2c0", 0x3FF53000u, 0x1000, ESP32_BUS_APB, &ops, &bus[0]);
    esp32_bus_register("i2c1", 0x3FF67000u, 0x1000, ESP32_BUS_APB, &ops, &bus[1]);
}
