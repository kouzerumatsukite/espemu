// UART0/1/2 (0x3FF40000, 0x3FF50000, 0x3FF6E000; UART0 also at the AHB alias 0x60000000 handled by the caller).
// 128-byte FIFOs, baud from CLKDIV on the APB clock, frame length from CONF0, TX drain timing, RX thresholds and timeout.
#include "esp32_periph_internal.h"

enum {
    U_FIFO = 0x00, U_INT_RAW = 0x04, U_INT_ST = 0x08, U_INT_ENA = 0x0C, U_INT_CLR = 0x10, U_CLKDIV = 0x14,
    U_STATUS = 0x1C, U_CONF0 = 0x20, U_CONF1 = 0x24, U_MEM_CONF = 0x58, U_MEM_TX_STATUS = 0x5C, U_MEM_RX_STATUS = 0x60,
    I_RXFULL = 1u << 0, I_TXEMPTY = 1u << 1, I_FRM_ERR = 1u << 3, I_RXOVF = 1u << 4, I_RXTOUT = 1u << 8, I_TXDONE = 1u << 14,
    FIFO_SZ = 128,
};
#define NPORT 3

struct uart {
    int port;
    uint32_t r[0x80 / 4];
    uint8_t rx[FIFO_SZ]; int rx_head, rx_cnt;
    uint64_t tx_done[FIFO_SZ];                 // APB clock at which each queued byte has left the shifter
    int tx_head, tx_cnt;
    uint64_t rx_at;                            // APB clock of the last received byte (for the timeout)
    int tout_armed;
    int tx_empty_seen, tx_done_seen;
};
static struct uart ua[NPORT];
static esp32_uart_tx_fn tx_hook;
static const int src_of[NPORT] = { ESP32_SRC_UART0, ESP32_SRC_UART1, ESP32_SRC_UART2 };

void esp32_uart_set_tx_hook(esp32_uart_tx_fn fn) { tx_hook = fn; }

// APB clocks for one character frame (start + data + parity + stop), baud divider in 1/16 clocks.
static uint64_t bit_x16(const struct uart *u)
{
    uint32_t d = u->r[U_CLKDIV >> 2];
    uint32_t whole = d & 0xFFFFF, frac = (d >> 20) & 0xF;
    if (!whole) whole = 1;
    return (uint64_t)whole * 16 + frac;
}
static uint64_t frame_bits_x2(const struct uart *u)       // in half bits
{
    uint32_t c = u->r[U_CONF0 >> 2];
    uint32_t data = 5 + ((c >> 2) & 3), parity = (c >> 1) & 1, stop = (c >> 4) & 3;
    return 2 * (1 + data + parity) + (stop == 3 ? 4 : stop == 2 ? 3 : 2);
}
static uint64_t frame_apb(const struct uart *u) { return (bit_x16(u) * frame_bits_x2(u)) / 32; }

static int tx_count(struct uart *u, uint64_t apb)
{
    while (u->tx_cnt && u->tx_done[u->tx_head] <= apb) { u->tx_head = (u->tx_head + 1) % FIFO_SZ; u->tx_cnt--; }
    return u->tx_cnt;
}

static void irq_update(struct uart *u)
{
    uint32_t en = u->r[U_INT_ENA >> 2], raw = u->r[U_INT_RAW >> 2];
    esp32_irq_set(src_of[u->port], (raw & en) != 0);
}

static void rx_check(struct uart *u)
{
    uint32_t thr = u->r[U_CONF1 >> 2] & 0x7F;
    if (u->rx_cnt >= (int)thr && thr) u->r[U_INT_RAW >> 2] |= I_RXFULL;
}

void esp32_uart_rx(int port, uint8_t b, uint64_t cyc)
{
    struct uart *u = &ua[port % NPORT];
    if (u->rx_cnt >= FIFO_SZ) { u->r[U_INT_RAW >> 2] |= I_RXOVF; irq_update(u); return; }
    u->rx[(u->rx_head + u->rx_cnt++) % FIFO_SZ] = b;
    u->rx_at = esp32_apb_now(cyc); u->tout_armed = 1;
    rx_check(u); irq_update(u);
}

static uint32_t status(struct uart *u, uint64_t cyc)
{
    return (uint32_t)u->rx_cnt | ((uint32_t)tx_count(u, esp32_apb_now(cyc)) << 16);
}

static uint32_t rd(void *ctx, uint32_t off, uint64_t cyc)
{
    struct uart *u = ctx;
    switch (off) {
    case U_FIFO:
        if (!u->rx_cnt) return 0;
        { uint8_t b = u->rx[u->rx_head]; u->rx_head = (u->rx_head + 1) % FIFO_SZ; u->rx_cnt--;
          if (!u->rx_cnt) u->tout_armed = 0;
          return b; }
    case U_INT_ST: return u->r[U_INT_RAW >> 2] & u->r[U_INT_ENA >> 2];
    case U_STATUS: return status(u, cyc);
    case U_MEM_TX_STATUS: return ((u->tx_head + u->tx_cnt) % FIFO_SZ) << 10;
    case U_MEM_RX_STATUS: return (u->rx_head << 10) | (((u->rx_head + u->rx_cnt) % FIFO_SZ) << 20);
    }
    return u->r[(off >> 2) % (0x80 / 4)];
}

static void wr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc)
{
    struct uart *u = ctx;
    uint64_t apb = esp32_apb_now(cyc);
    switch (off) {
    case U_FIFO: {
        if (tx_count(u, apb) >= FIFO_SZ) return;                         // full: the byte is lost
        uint64_t start = u->tx_cnt ? u->tx_done[(u->tx_head + u->tx_cnt - 1) % FIFO_SZ] : apb;
        u->tx_done[(u->tx_head + u->tx_cnt) % FIFO_SZ] = start + frame_apb(u);
        u->tx_cnt++;
        u->tx_empty_seen = 0; u->tx_done_seen = 0;
        u->r[U_INT_RAW >> 2] &= ~I_TXEMPTY;
        if (tx_hook) tx_hook(u->port, (uint8_t)v, cyc);
        return; }
    case U_INT_RAW: case U_INT_ST: return;
    case U_INT_ENA: u->r[off >> 2] = v; irq_update(u); return;
    case U_INT_CLR: u->r[U_INT_RAW >> 2] &= ~v; irq_update(u); return;
    case U_CONF0:
        u->r[off >> 2] = v & ~((1u << 17) | (1u << 18));
        if (v & (1u << 17)) { u->rx_cnt = 0; u->rx_head = 0; u->tout_armed = 0; }
        if (v & (1u << 18)) { u->tx_cnt = 0; u->tx_head = 0; }
        return;
    case U_CONF1: u->r[off >> 2] = v; rx_check(u); irq_update(u); return;
    }
    u->r[(off >> 2) % (0x80 / 4)] = v;
}

static uint64_t due(void *ctx)
{
    struct uart *u = ctx;
    uint64_t d = UINT64_MAX;
    uint32_t en = u->r[U_INT_ENA >> 2];
    if (u->tx_cnt) {
        // next time the TX state can change an interrupt: FIFO level crossing the threshold, or empty
        uint32_t thr = (u->r[U_CONF1 >> 2] >> 8) & 0x7F;
        if ((en & I_TXEMPTY) && !u->tx_empty_seen && (int)thr < u->tx_cnt) {
            int idx = (u->tx_head + (u->tx_cnt - 1 - thr)) % FIFO_SZ;   // byte whose completion brings count to thr
            d = esp32_min(d, esp32_apb_cyc(u->tx_done[idx]));
        } else if ((en & I_TXEMPTY) && !u->tx_empty_seen) d = esp32_min(d, esp32_apb_cyc(u->tx_done[u->tx_head]));
        if ((en & I_TXDONE) && !u->tx_done_seen) d = esp32_min(d, esp32_apb_cyc(u->tx_done[(u->tx_head + u->tx_cnt - 1) % FIFO_SZ]));
    }
    if (u->tout_armed && (u->r[U_CONF1 >> 2] >> 31) && (en & I_RXTOUT)) {
        uint32_t t = (u->r[U_CONF1 >> 2] >> 24) & 0x7F;
        d = esp32_min(d, esp32_apb_cyc(u->rx_at + (uint64_t)(t ? t : 1) * bit_x16(u) * 11 / 16));
    }
    return d;
}

static void event(void *ctx, uint64_t cyc)
{
    struct uart *u = ctx;
    uint64_t apb = esp32_apb_now(cyc);
    uint32_t thr = (u->r[U_CONF1 >> 2] >> 8) & 0x7F;
    int n = tx_count(u, apb);
    if (n <= (int)thr && !u->tx_empty_seen) { u->r[U_INT_RAW >> 2] |= I_TXEMPTY; u->tx_empty_seen = 1; }
    if (!n && !u->tx_done_seen) { u->r[U_INT_RAW >> 2] |= I_TXDONE; u->tx_done_seen = 1; }
    if (u->tout_armed && (u->r[U_CONF1 >> 2] >> 31)) {
        uint32_t t = (u->r[U_CONF1 >> 2] >> 24) & 0x7F;
        if (apb >= u->rx_at + (uint64_t)(t ? t : 1) * bit_x16(u) * 11 / 16) { u->r[U_INT_RAW >> 2] |= I_RXTOUT; u->tout_armed = 0; }
    }
    irq_update(u);
}

static void rst(void *ctx, int cold)
{
    struct uart *u = ctx;
    int port = u->port;
    memset(u, 0, sizeof *u);
    u->port = port;
    u->r[U_CLKDIV >> 2] = 0x2B6 | (0u << 20);          // 115200 baud at 80 MHz would be 694 = 0x2B6
    u->r[U_CONF0 >> 2] = 0x0800001C;                    // 8N1 (reset value)
    u->r[U_CONF1 >> 2] = 0x60 | (0x60 << 8);            // thresholds (assumed reset values)
    esp32_irq_set(src_of[port], 0);
}

int esp32_uart_tx_busy(int port, uint64_t cyc) { return tx_count(&ua[port % NPORT], esp32_apb_now(cyc)); }

uint64_t esp32_uart_tx_wait(int port, uint64_t cyc)
{
    struct uart *u = &ua[port % NPORT];
    uint64_t apb = esp32_apb_now(cyc);
    if (tx_count(u, apb) < FIFO_SZ) return 0;
    uint64_t room = u->tx_done[u->tx_head];
    uint64_t at = esp32_apb_cyc(room);
    return at > cyc ? at - cyc : 0;
}

void esp32_uart_init(void)
{
    static const struct esp32_bus_ops ops = { rd, wr, due, event, rst };
    static const uint32_t base[NPORT] = { 0x3FF40000u, 0x3FF50000u, 0x3FF6E000u };
    for (int i = 0; i < NPORT; i++) {
        ua[i].port = i;
        esp32_bus_register(i == 0 ? "uart0" : i == 1 ? "uart1" : "uart2", base[i], 0x1000, ESP32_BUS_APB, &ops, &ua[i]);
    }
}
