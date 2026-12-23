#include "soc_internal.h"
#include "components/uart.h"
#include "components/gpio.h"

// ---------------------------------------------------------------- UART
// Modelled on the ESP8266 UART (TRM ch. 11; register map cross-checked with pvvx/esp8266web include/hw/uart_register.h
// and info/libs/bios/uartdev.c). One bit lasts 2*CLKDIV ticks (UART clock = APB, 80 MHz normally; E.tick 160 MHz).
//  * TX: a 128-byte FIFO feeds a shifter that sends one frame per start+data+parity+stop bits; TXFIFO_CNT counts
//    only bytes still waiting. TXD_BRK holds the line low, TX_FLOW_EN waits for CTS.
//  * RX: bytes injected by the host arrive one frame apart into a 128-byte FIFO; parity/frame errors, break,
//    overflow, line inversion, baud mismatch, RX timeout and RTS flow control are derived from the line state.
//  * LOOPBACK connects TXD->RXD, RTS->CTS and DTR->DSR inside the chip.
//  * AUTOBAUD measures pulse widths of incoming frames (LOWPULSE/HIGHPULSE/PULSE_NUM).
#define U_RXFIFO_FULL 0
#define U_TXFIFO_EMPTY 1
#define U_PARITY_ERR 2
#define U_FRM_ERR 3
#define U_RXFIFO_OVF 4
#define U_DSR_CHG 5
#define U_CTS_CHG 6
#define U_BRK_DET 7
#define U_RXFIFO_TOUT 8
#define UF_SIZE 128
#define UP_SIZE 1024
typedef struct { uint8_t d, f; uint64_t due; uint32_t baud; } uart_pend_t;
typedef struct {
    uint32_t raw, ena, clkdiv, conf0, conf1;
    uint32_t autobaud, lowpulse, highpulse, pulse_num;
    uint8_t rx[UF_SIZE]; int rx_head, rx_count;
    uint8_t txq[UF_SIZE]; int tx_head, tx_count;
    int tx_active; uint8_t tx_cur; uint64_t tx_done;      // frame being shifted out
    uint64_t brk_start; int brk_sent;                      // TXD_BRK held since
    uart_pend_t pend[UP_SIZE]; int pend_head, pend_count; uint64_t rx_free;
    uint32_t host_baud; int host_inv;                      // external sender's line (0 = same as the UART)
    int cts_ext, dsr_ext;                                  // external CTS/DSR input level (1 = idle/deasserted)
    int cts_last, dsr_last;
    uint64_t last_rx, next;
} uart_t;
static uart_t uart[2];

static int uart_frame_halves(const uart_t *U)
{
    int nb = 5 + ((U->conf0 >> 2) & 3), pe = (U->conf0 >> 1) & 1, st = (U->conf0 >> 4) & 3;
    return (1 + nb + pe) * 2 + (st == 3 ? 4 : st == 2 ? 3 : 2);
}
static uint64_t uart_frame_ticks(const uart_t *U, uint32_t baud)
{
    uint64_t halves = (uint64_t)uart_frame_halves(U);
    if (baud) return halves * (80000000u / baud);
    return (halves * U->clkdiv * 80000ull + E.apb_khz / 2) / E.apb_khz;   // half a bit = clkdiv/2 APB clocks
}
static int uart_rtsn(const uart_t *U)
{
    int n;
    if ((U->conf1 >> 23) & 1) n = U->rx_count >= (int)((U->conf1 >> 16) & 0x7F) ? 1 : 0;   // RX_FLOW: deassert when filling up
    else n = (U->conf0 >> 6 & 1) ? 0 : 1;                                                      // SW_RTS=1 pulls RTS low
    return n ^ (int)(U->conf0 >> 23 & 1);
}
static int uart_dtrn(const uart_t *U) { return ((U->conf0 >> 7 & 1) ? 0 : 1) ^ (int)(U->conf0 >> 24 & 1); }
static int uart_ctsn(const uart_t *U)
{
    int v = (U->conf0 >> 14 & 1) ? uart_rtsn(U) : U->cts_ext;
    return v ^ (int)(U->conf0 >> 20 & 1);
}
static int uart_dsrn(const uart_t *U)
{
    int v = (U->conf0 >> 14 & 1) ? uart_dtrn(U) : U->dsr_ext;
    return v ^ (int)(U->conf0 >> 21 & 1);
}

static int uart_parity_bit(const uart_t *U, uint8_t d)
{
    int x = __builtin_parity(d);
    return (U->conf0 & 1) ? !x : x;        // PARITY=1: odd parity (total ones odd), 0: even
}

// Measure what the baud detector sees in one frame of 'd' sent at 'baud' (bit widths in 80 MHz clocks).
static void uart_autobaud_frame(uart_t *U, uint8_t d, uint32_t baud)
{
    uint32_t tb = baud ? E.apb_khz * 1000u / baud : U->clkdiv;
    int nb = 5 + ((U->conf0 >> 2) & 3), bits[16], n = 0;
    bits[n++] = 1; bits[n++] = 0;
    for (int i = 0; i < nb; i++) bits[n++] = (d >> i) & 1;
    if ((U->conf0 >> 1) & 1) bits[n++] = uart_parity_bit(U, d);
    bits[n++] = 1;
    int run = 1;
    for (int i = 1; i <= n; i++) {
        if (i < n && bits[i] == bits[i - 1]) { run++; continue; }
        if (i < n) U->pulse_num = (U->pulse_num + 1) & 0x3FF;
        if (i > 1 && i < n) {                       // runs touching the idle level are not complete pulses
            uint32_t w = run * tb; w = w > 12 ? w - 12 : 1;   // the ROM adds 12 back (uartdev.c: avg + 12)
            if (bits[i - 1] == 0) { if (!U->lowpulse || w < U->lowpulse) U->lowpulse = w; }
            else if (!U->highpulse || w < U->highpulse) U->highpulse = w;
        }
        run = 1;
    }
}

// A frame reached the receiver at time 'at'. 'f' carries UART_F_* flags from the sender.
static void uart_rx_arrive(uart_t *U, uint8_t d, int f, uint32_t baud, uint64_t at)
{
    // UART0 RX is GPIO3's IO_MUX function 0 (U0RXD): with the pad on GPIO (e.g. Arduino pinMode(3) in an I2S/OLED probe) host input never
    // reaches the receiver. Seen on the owner's board: bare-metal tftfix3 ignored USB serial keys, serialrx (pad put back on U0RXD) took them.
    if (U == &uart[0] && !E.lax_uart_rx && pin_func(3) != 0) return;
    int nb = 5 + ((U->conf0 >> 2) & 3);
    if (U->autobaud & 1) uart_autobaud_frame(U, d, baud);
    if (baud && U->clkdiv) {                          // sender and receiver disagree on the bit time
        uint32_t sd = E.apb_khz * 1000u / baud;
        uint32_t diff = sd > U->clkdiv ? sd - U->clkdiv : U->clkdiv - sd;
        if (diff * 100 > U->clkdiv * 4) {             // > ~4% off: stop bit lands in a data bit
            f |= UART_F_FRAME;
            d = (uint8_t)(d ^ (d << 1) ^ 0xA5);
        }
    }
    d &= (uint8_t)((1u << nb) - 1);
    if (f & UART_F_BREAK) { d = 0; f |= UART_F_FRAME; }
    if ((f & UART_F_PARITY) && ((U->conf0 >> 1) & 1)) U->raw |= 1u << U_PARITY_ERR;
    if (f & UART_F_FRAME) U->raw |= 1u << U_FRM_ERR;
    if (f & UART_F_BREAK) U->raw |= 1u << U_BRK_DET;
    if (U->rx_count >= UF_SIZE) { U->raw |= 1u << U_RXFIFO_OVF; return; }
    U->rx[(U->rx_head + U->rx_count++) % UF_SIZE] = d;
    U->last_rx = at;
}

// Queue a frame from the outside world; it completes one frame time after the previous one on the wire.
static void uart_rx_queue(uart_t *U, uint8_t d, int f)
{
    if (U->pend_count >= UP_SIZE) { U->raw |= 1u << U_RXFIFO_OVF; return; }
    uint64_t start = U->rx_free > E.tick ? U->rx_free : E.tick;
    uint64_t ft = U->clkdiv ? uart_frame_ticks(U, U->host_baud) : 0;
    if (f & UART_F_BREAK) ft += ft;                   // a break is low for longer than a whole frame
    uart_pend_t *p = &U->pend[(U->pend_head + U->pend_count++) % UP_SIZE];
    p->d = d; p->f = (uint8_t)f; p->baud = U->host_baud; p->due = start + ft;
    U->rx_free = p->due;
}

static void uart_tx_finish(int u, uart_t *U)
{
    uint8_t b = U->tx_cur;
    int loop = (U->conf0 >> 14) & 1, ti = (U->conf0 >> 22) & 1, ri = (U->conf0 >> 19) & 1;
    U->tx_active = 0;
    if (loop) {
        // TXD (optionally inverted) feeds RXD (optionally inverted): unequal inversion reads as a low line
        if (ti != ri) uart_rx_arrive(U, 0, UART_F_BREAK, 0, U->tx_done);
        else uart_rx_arrive(U, b, 0, 0, U->tx_done);
    }
    uart_tx_byte(u, b);
}

static int uart_tx_blocked(const uart_t *U)
{
    if ((U->conf0 >> 8) & 1) return 1;                                  // TXD_BRK: line held low
    if (((U->conf0 >> 15) & 1) && uart_ctsn(U)) return 1;               // TX_FLOW_EN waits for CTS (active low)
    return 0;
}

void uart_update(int u)
{
    uart_t *U = &uart[u];
    uint64_t now = E.tick;
    for (int guard = 0; guard < 4 * UF_SIZE; guard++) {
        int again = 0, chain = 0;
        if (U->tx_active && now >= U->tx_done) { uart_tx_finish(u, U); again = 1; chain = 1; }
        if (!U->tx_active && U->tx_count && !uart_tx_blocked(U) && U->clkdiv) {
            uint64_t t0 = chain ? U->tx_done : now;     // back-to-back when the previous frame just ended
            U->tx_cur = U->txq[U->tx_head]; U->tx_head = (U->tx_head + 1) % UF_SIZE; U->tx_count--;
            U->tx_active = 1; U->tx_done = t0 + uart_frame_ticks(U, 0);
            again = 1;
        }
        if (U->pend_count && now >= U->pend[U->pend_head].due) {
            uart_pend_t *p = &U->pend[U->pend_head];
            int ri = (U->conf0 >> 19) & 1, f = p->f;
            if (ri != U->host_inv) f |= UART_F_BREAK;       // inverted idle looks like a permanent break
            uart_rx_arrive(U, p->d, f, p->baud, p->due);
            U->pend_head = (U->pend_head + 1) % UP_SIZE; U->pend_count--;
            again = 1;
        }
        if (!again) break;
    }
    // TXD_BRK held for longer than a frame reads back as a break when looped back
    if (!((U->conf0 >> 8) & 1)) U->brk_start = 0, U->brk_sent = 0;
    else if (!U->brk_start) U->brk_start = now ? now : 1;
    if (U->brk_start && !U->brk_sent && U->clkdiv && now >= U->brk_start + 2 * uart_frame_ticks(U, 0)) {
        U->brk_sent = 1;
        if ((U->conf0 >> 14) & 1) uart_rx_arrive(U, 0, UART_F_BREAK, 0, now);
    }

    uint32_t full_thr = U->conf1 & 0x7F, tout_en = U->conf1 >> 31;
    // ESP8266 TRM 11.4.3: FULL is count > threshold (including threshold 0).
    if (U->rx_count > (int)full_thr) U->raw |= 1u << U_RXFIFO_FULL;
    if (U->tx_count <= (int)((U->conf1 >> 8) & 0x7F)) U->raw |= 1u << U_TXFIFO_EMPTY;
    int c = uart_ctsn(U), d = uart_dsrn(U);
    if (c != U->cts_last) { U->cts_last = c; U->raw |= 1u << U_CTS_CHG; }
    if (d != U->dsr_last) { U->dsr_last = d; U->raw |= 1u << U_DSR_CHG; }

    // next time something happens: RX timeout counts eight bit periods per threshold unit from the last byte
    uint64_t nx = UINT64_MAX;
    if (U->rx_count && tout_en && U->clkdiv && !(U->raw & (1u << U_RXFIFO_TOUT))) {
        uint64_t delay = 16ull * U->clkdiv * ((U->conf1 >> 24) & 0x7f);
        uint64_t t = U->last_rx + (delay ? delay : 1);
        if (now >= t) U->raw |= 1u << U_RXFIFO_TOUT; else nx = t;
    }
    if (U->tx_active && U->tx_done < nx) nx = U->tx_done;
    if (U->pend_count && U->pend[U->pend_head].due < nx) nx = U->pend[U->pend_head].due;
    if (U->brk_start && !U->brk_sent && U->clkdiv) {
        uint64_t t = U->brk_start + 2 * uart_frame_ticks(U, 0);
        if (t < nx) nx = t;
    }
    U->next = nx;
    uint32_t line = (uart[0].raw & uart[0].ena) | (uart[1].raw & uart[1].ena);
    if (line) E.irq_lines |= 1u << INUM_UART; else E.irq_lines &= ~(1u << INUM_UART);
    irq_update();
    soc_schedule();
}

void soc_uart_rx_flags(int u, const uint8_t *d, int n, int flags)
{
    uart_t *U = &uart[u & 1];
    for (int i = 0; i < n; i++) uart_rx_queue(U, d[i], flags);
    uart_update(u & 1);
}
void soc_uart_rx(int u, const uint8_t *d, int n) { soc_uart_rx_flags(u, d, n, 0); }
void soc_uart_break(int u) { uint8_t z = 0; soc_uart_rx_flags(u, &z, 1, UART_F_BREAK); }
void soc_uart_host_line(int u, uint32_t baud, int inverted)
{
    uart[u & 1].host_baud = baud; uart[u & 1].host_inv = inverted ? 1 : 0;
    uart_update(u & 1);
}
void soc_uart_set_cts(int u, int level) { uart[u & 1].cts_ext = level ? 1 : 0; uart_update(u & 1); }
void soc_uart_set_dsr(int u, int level) { uart[u & 1].dsr_ext = level ? 1 : 0; uart_update(u & 1); }
int soc_uart_rts(int u) { return uart_rtsn(&uart[u & 1]); }      // RTS pin level (0 = asserted)
int soc_uart_dtr(int u) { return uart_dtrn(&uart[u & 1]); }

void uart_reset(void)
{
    memset(uart, 0, sizeof uart);
    uart[0].next = uart[1].next = UINT64_MAX;
    uart[0].cts_ext = uart[0].dsr_ext = uart[1].cts_ext = uart[1].dsr_ext = 1;
    uart[0].cts_last = uart[0].dsr_last = uart[1].cts_last = uart[1].dsr_last = 1;
    uart[0].clkdiv = uart[1].clkdiv = 80000000 / 74880 * 26 / 40;  // ROM sets 74880 baud on a 26 MHz crystal
    uart[0].conf0 = uart[1].conf0 = 0x1C;
}

void uart_update_if_due(int u, uint64_t now) { if (now >= uart[u].next) uart_update(u); }

uint64_t uart_due(void) { return uart[0].next < uart[1].next ? uart[0].next : uart[1].next; }

uint32_t uart_read(int u, uint32_t off)
{
    uart_t *U = &uart[u];
    if (E.tick >= U->next) uart_update(u);
    switch (off) {
    case 0x00: {
        if (!U->rx_count) return 0;
        uint8_t b = U->rx[U->rx_head];
        U->rx_head = (U->rx_head + 1) % UF_SIZE;
        U->rx_count--;
        uart_update(u);
        return b;
    }
    case 0x04: return U->raw;
    case 0x08: return U->raw & U->ena;
    case 0x0C: return U->ena;
    case 0x14: return U->clkdiv;
    case 0x18: return U->autobaud;
    case 0x1C: {
        int txd = !(((U->conf0 >> 8) & 1) ^ ((U->conf0 >> 22) & 1)) ? 1 : 0;   // idle high; TXD_BRK low; TXD_INV flips
        if (U->tx_active) txd = 1;
        return (uint32_t)(U->rx_count & 0xFF) | (uint32_t)(U->tx_count & 0xFF) << 16 | (1u << 15) |
               (uint32_t)uart_dsrn(U) << 13 | (uint32_t)uart_ctsn(U) << 14 |
               (uint32_t)uart_dtrn(U) << 29 | (uint32_t)uart_rtsn(U) << 30 | (uint32_t)txd << 31;
    }
    case 0x20: return U->conf0;
    case 0x24: return U->conf1;
    case 0x28: return U->lowpulse;
    case 0x2C: return U->highpulse;
    case 0x30: return U->pulse_num;
    case 0x78: return 0x062000;
    case 0x7C: return 0x0500;
    default:   return 0;
    }
}

void uart_write(int u, uint32_t off, uint32_t v)
{
    uart_t *U = &uart[u];
    if (E.tick >= U->next) uart_update(u);
    switch (off) {
    case 0x00:
        if (U->tx_count < UF_SIZE) { U->txq[(U->tx_head + U->tx_count++) % UF_SIZE] = (uint8_t)v; }
        else U->raw |= 0;                                     // full: the byte is lost
        break;
    case 0x0C: U->ena = v & 0x1FF; break;
    case 0x10: U->raw &= ~v; break;
    case 0x14: U->clkdiv = v & 0xFFFFF; break;
    case 0x18:
        if ((v & 1) && !(U->autobaud & 1)) U->lowpulse = U->highpulse = U->pulse_num = 0;
        U->autobaud = v & 0xFF01;
        break;
    case 0x20:
        U->conf0 = v & 0x1FFFFFF;
        if (v & (1u << 17)) {
            U->rx_count = 0; U->rx_head = 0;
            U->raw &= ~((1u << U_RXFIFO_FULL) | (1u << U_RXFIFO_TOUT));
        }
        if (v & (1u << 18)) { U->tx_count = 0; U->tx_head = 0; }
        break;
    case 0x24: U->conf1 = v; break;
    default: return;
    }
    uart_update(u);
}

uint32_t soc_uart_baud(int u) { return uart[u].clkdiv ? E.apb_khz * 1000u / uart[u].clkdiv : 0; }

// Is this UART's TX routed to a pad? U0TXD = GPIO1 function 0 (or GPIO15 function 4 after Serial.swap());
// U1TXD = GPIO2 function 2. Bytes sent while unrouted never reach the wire on a real board.
int soc_uart_on_pad(int u)
{
    if (u == 0) return pin_func(1) == 0 || pin_func(15) == 4;
    return pin_func(2) == 2;
}

