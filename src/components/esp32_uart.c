// UART0/1/2 (0x3FF40000, 0x3FF50000, 0x3FF6E000; UART0 also at the AHB alias 0x60000000 handled by the caller).
// 128-byte FIFOs, baud from CLKDIV on the APB clock, frame length from CONF0, TX drain timing, RX thresholds and timeout.
#include "esp32_periph_internal.h"
#include "esp32_dma.h"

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
    uint64_t x16 = (uint64_t)whole * 16 + frac;
    // CONF0 bit 27 (TICK_REF_ALWAYS_ON) clear: the divider counts the 1 MHz REF_TICK instead of APB clocks
    if (!((u->r[U_CONF0 >> 2] >> 27) & 1)) x16 = x16 * esp32_clk.apb_hz / 1000000u;
    return x16;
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

static int uhci_rx(int port, uint8_t b, uint64_t cyc);

void esp32_uart_rx(int port, uint8_t b, uint64_t cyc)
{
    struct uart *u = &ua[port % NPORT];
    if (uhci_rx(port, b, cyc)) return;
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

// Queue one byte into the TX FIFO (CPU write or UHCI DMA); a full FIFO loses the byte.
static void uh_loop_byte(uint8_t b, uint64_t done_apb);
static void tx_push(struct uart *u, uint8_t b, uint64_t cyc)
{
    uint64_t apb = esp32_apb_now(cyc);
    if (tx_count(u, apb) >= FIFO_SZ) return;
    uint64_t start = u->tx_cnt ? u->tx_done[(u->tx_head + u->tx_cnt - 1) % FIFO_SZ] : apb;
    u->tx_done[(u->tx_head + u->tx_cnt) % FIFO_SZ] = start + frame_apb(u);
    u->tx_cnt++;
    u->tx_empty_seen = 0; u->tx_done_seen = 0;
    u->r[U_INT_RAW >> 2] &= ~I_TXEMPTY;
    if (u->port == 1 && esp32_gpio_routes(17, 17)) uh_loop_byte(b, u->tx_done[(u->tx_head + u->tx_cnt - 1) % FIFO_SZ]);   // U1TXD (17) -> pad -> U1RXD (17)
    if (tx_hook) tx_hook(u->port, b, cyc);
}

static void wr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc)
{
    struct uart *u = ctx;
    switch (off) {
    case U_FIFO: tx_push(u, (uint8_t)v, cyc); return;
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


// ---- UHCI0 (0x3FF54000): UART1 <-> linked-list DMA --------------------------------------------------------------------
// Register layout and bits as ESP32fun's fun_uart_udma_esp32.h uses them (from ESP-IDF uhci_reg.h): CONF0 0x00 (bit0 IN_RST, 1 OUT_RST,
// 10 UART1_CE, 19 UART_IDLE_EOF_EN), INT_RAW/ST/ENA/CLR 0x04/08/0C/10, DMA_OUT_LINK 0x24 and DMA_IN_LINK 0x28 (low 20 bits address,
// bit 28 stop, bit 29 start). Interrupt bits: 4 IN_DONE, 5 IN_SUC_EOF, 7 OUT_DONE, 8 OUT_EOF, 9 IN_DSCR_ERR, 10 OUT_DSCR_ERR,
// 13 OUT_TOTAL_EOF. Inferred: the DMA fills the TX FIFO as fast as it has room (no AHB timing), RX EOF comes RX_IDLE_THRHD source
// clocks (UART IDLE_CONF 0x40, bits 9:0; 1 MHz REF_TICK or APB) after the last byte, RX bytes bypass the RX FIFO while the IN link runs.
#define UH_BASE 0x3FF54000u
enum { UH_CONF0 = 0x00, UH_RAW = 0x04, UH_ST = 0x08, UH_ENA = 0x0C, UH_CLR = 0x10, UH_OUT_LINK = 0x24, UH_IN_LINK = 0x28,
       UI_IN_DONE = 4, UI_IN_SUC_EOF = 5, UI_OUT_DONE = 7, UI_OUT_EOF = 8, UI_IN_DSCR_ERR = 9, UI_OUT_DSCR_ERR = 10, UI_OUT_TOTAL_EOF = 13,
       LINK_STOP = 1u << 28, LINK_START = 1u << 29, LINK_RESTART = 1u << 30, UH_SRC = 12, RXBUF = 4096 };
static struct {
    uint32_t r[0x80 / 4];
    struct esp32_dma_ch out, in;
    uint8_t rxbuf[RXBUF]; int rxn; uint64_t rx_last;       // bytes of the packet being received, APB clock of the last one
    uint8_t inj[4096]; int inj_n, inj_i; uint64_t inj_at;   // host line injection (--uart1-in)
} uh;

static void uh_irq(void) { esp32_irq_set(UH_SRC, (uh.r[UH_RAW >> 2] & uh.r[UH_ENA >> 2]) != 0); }
static void uh_ev(int ev, int rx)
{
    uint32_t raw = 0;
    if (rx) {
        if (ev & DMA_EV_DESC_DONE) raw |= 1u << UI_IN_DONE;
        if (ev & DMA_EV_EOF) raw |= 1u << UI_IN_SUC_EOF;
        if (ev & DMA_EV_DSCR_ERR) raw |= 1u << UI_IN_DSCR_ERR;
    } else {
        if (ev & DMA_EV_DESC_DONE) raw |= 1u << UI_OUT_DONE;
        if (ev & DMA_EV_EOF) raw |= 1u << UI_OUT_EOF;
        if (ev & (DMA_EV_EOF | DMA_EV_TOTAL_EOF)) raw |= 1u << UI_OUT_TOTAL_EOF;
        if (ev & DMA_EV_DSCR_ERR) raw |= 1u << UI_OUT_DSCR_ERR;
    }
    uh.r[UH_RAW >> 2] |= raw;
    uh_irq();
}

static int uhci_rx(int port, uint8_t b, uint64_t cyc)
{
    if (port != 1 || !uh.in.running || !((uh.r[UH_CONF0 >> 2] >> 10) & 1)) return 0;
    if (uh.rxn < RXBUF) uh.rxbuf[uh.rxn++] = b;
    uh.rx_last = esp32_apb_now(cyc);
    return 1;
}

// Pad loopback: a byte sent on UART1 comes back on UART1 RX when its frame ends (inferred: no pad delay).
static void uh_loop_byte(uint8_t b, uint64_t done_apb)
{
    if (uh.inj_i >= uh.inj_n) { uh.inj_i = uh.inj_n = 0; uh.inj_at = done_apb; }
    if (uh.inj_n < (int)sizeof uh.inj) uh.inj[uh.inj_n++] = b;
}

static uint64_t idle_apb(void)            // RX idle threshold in APB clocks
{
    const struct uart *u = &ua[1];
    uint32_t t = u->r[0x40 >> 2] & 0x3FF;
    if (!t) t = 1;
    return ((u->r[U_CONF0 >> 2] >> 27) & 1) ? t : (uint64_t)t * esp32_clk.apb_hz / 1000000u;
}

static uint64_t uh_due(void *ctx)
{
    (void)ctx;
    uint64_t d = UINT64_MAX;
    struct uart *u = &ua[1];
    if (uh.out.running && u->tx_cnt >= FIFO_SZ) d = esp32_min(d, esp32_apb_cyc(u->tx_done[u->tx_head]));
    else if (uh.out.running) d = 0;
    if (uh.in.running && uh.rxn && ((uh.r[UH_CONF0 >> 2] >> 19) & 1)) d = esp32_min(d, esp32_apb_cyc(uh.rx_last + idle_apb()));
    if (uh.inj_i < uh.inj_n) d = esp32_min(d, esp32_apb_cyc(uh.inj_at));
    return d;
}

static void uh_event(void *ctx, uint64_t cyc)
{
    (void)ctx;
    struct uart *u = &ua[1];
    uint64_t apb = esp32_apb_now(cyc);
    while (uh.inj_i < uh.inj_n && uh.inj_at <= apb) {                       // host bytes arrive on the RX pin
        esp32_uart_rx(1, uh.inj[uh.inj_i++], esp32_apb_cyc(uh.inj_at));
        uh.inj_at += frame_apb(&ua[1]);
    }
    if (uh.out.running) {                                                   // DMA -> TX FIFO while there is room
        int room = FIFO_SZ - tx_count(u, apb), ev = 0;
        uint8_t buf[FIFO_SZ];
        if (room > 0) {
            size_t n = esp32_dma_pull(&uh.out, buf, (size_t)room, &ev);
            for (size_t i = 0; i < n; i++) tx_push(u, buf[i], cyc);
            if (ev) uh_ev(ev, 0);
        }
    }
    if (uh.in.running && uh.rxn && ((uh.r[UH_CONF0 >> 2] >> 19) & 1) && apb >= uh.rx_last + idle_apb()) {   // idle: end of packet
        int ev = 0;
        esp32_dma_push(&uh.in, uh.rxbuf, (size_t)uh.rxn, 1, &ev);
        uh.rxn = 0;
        uh_ev(ev, 1);
    }
}

static uint32_t uh_rd(void *ctx, uint32_t off, uint64_t cyc)
{
    (void)ctx; (void)cyc;
    if (off == UH_ST) return uh.r[UH_RAW >> 2] & uh.r[UH_ENA >> 2];
    return uh.r[(off >> 2) % (0x80 / 4)];
}

static void uh_wr(void *ctx, uint32_t off, uint32_t v, uint64_t cyc)
{
    (void)ctx; (void)cyc;
    switch (off) {
    case UH_CONF0:
        uh.r[off >> 2] = v & ~0xFu;
        if (v & 1) { esp32_dma_stop(&uh.in); uh.rxn = 0; }
        if (v & 2) esp32_dma_stop(&uh.out);
        return;
    case UH_RAW: case UH_ST: return;
    case UH_ENA: uh.r[off >> 2] = v; uh_irq(); return;
    case UH_CLR: uh.r[UH_RAW >> 2] &= ~v; uh_irq(); return;
    case UH_OUT_LINK: case UH_IN_LINK: {
        struct esp32_dma_ch *c = off == UH_OUT_LINK ? &uh.out : &uh.in;
        uh.r[off >> 2] = v & 0xFFFFFu;
        if (v & LINK_STOP) esp32_dma_stop(c);
        if (v & (LINK_START | LINK_RESTART)) esp32_dma_start(c, 0x3FF00000u | (v & 0xFFFFFu));
        return; }
    }
    uh.r[(off >> 2) % (0x80 / 4)] = v;
}

static void uh_rst(void *ctx, int cold) { (void)ctx; (void)cold; memset(&uh, 0, sizeof uh); esp32_irq_set(UH_SRC, 0); }

// Host side of UART1's RX pin: `n` bytes, the first at APB clock `at_apb`, then one per UART1 frame time.
void esp32_uart1_inject(const uint8_t *p, size_t n, uint64_t at_apb)
{
    if (n > sizeof uh.inj) n = sizeof uh.inj;
    memcpy(uh.inj, p, n); uh.inj_n = (int)n; uh.inj_i = 0; uh.inj_at = at_apb;
}

void esp32_uart_init(void)
{
    static const struct esp32_bus_ops ops = { rd, wr, due, event, rst };
    static const uint32_t base[NPORT] = { 0x3FF40000u, 0x3FF50000u, 0x3FF6E000u };
    for (int i = 0; i < NPORT; i++) {
        ua[i].port = i;
        esp32_bus_register(i == 0 ? "uart0" : i == 1 ? "uart1" : "uart2", base[i], 0x1000, ESP32_BUS_APB, &ops, &ua[i]);
    }
    static const struct esp32_bus_ops uops = { uh_rd, uh_wr, uh_due, uh_event, uh_rst };
    esp32_bus_register("uhci0", UH_BASE, 0x1000, ESP32_BUS_APB, &uops, NULL);
}
