#include "soc_internal.h"
#include "components/gpio.h"
#include "components/usb_ls.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

// ---------------------------------------------------------------- simulated low-speed USB device
// Line states: J = D- high / D+ low (idle, driven by the device's pull-up), K = D+ high, SE0 = both low.
// The host (Minespclone usb_host.h) bit-bangs 1.5 Mbit/s from CCOUNT loops. This model watches the two pins, cuts the
// host's runs into bits (NRZI, bit stuffing), decodes token / data / handshake packets, and answers by scheduling
// level changes on ext_level[] (the device's own drive, only seen while the host has the pins released).
enum { SE0 = 0, J = 1, K = 2 };
enum { PID_OUT = 0xE1, PID_IN = 0x69, PID_SETUP = 0x2D, PID_SOF = 0xA5, PID_DATA0 = 0xC3, PID_DATA1 = 0x4B,
       PID_ACK = 0xD2, PID_NAK = 0x5A, PID_STALL = 0x1E };

static usb_ls_cfg_t cfg = { 0, 15, 0, 1 };
#define BIT_TICKS3 320u                          // one bit = 320/3 ticks (1.5 Mbit/s at 160 ticks/us)
#define TURNAROUND_BITS 3u                       // gap between the host's EOP and the device's SYNC

// ---- device state
static uint8_t  addr, pending_addr, configured;
static uint8_t  setup[8], ctrl_toggle, in_status, have_setup;
static uint8_t  resp[64]; static int resp_len, resp_pos;
static uint8_t  ep_toggle[3];
static uint8_t  kq[8][8]; static int kq_n;       // queued keyboard reports (head = 0)
static uint8_t  mq[8][4]; static int mq_n;
static uint8_t  last_data[3][8]; static int last_len[3]; static int awaiting_ack[3];   // interrupt EP DATA not yet ACKed
static uint8_t  tok_pid, tok_addr, tok_ep, tok_ok;
static uint32_t n_setup, n_in, n_out, n_ack, n_nak, n_data, n_bad, n_reset, n_keep;
static uint32_t proto_requests, idle_requests;

// ---- receive: runs of the host's drive
static int      cur_state = J; static uint64_t cur_since;
#define MAXRUNS 600
static struct { uint8_t st; uint32_t ticks; } runs[MAXRUNS]; static int nruns, rec;
static int      tx_active;
static int      dbg = -1;

// ---- transmit
static uint8_t  txl[200]; static int txn, txi; static uint64_t tx_t0 = UINT64_MAX;

static uint16_t crc16(const uint8_t *p, int n)
{
    uint16_t c = 0xFFFF;
    for (int i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = (c & 1) ? (uint16_t)((c >> 1) ^ 0xA001) : (uint16_t)(c >> 1); }
    return (uint16_t)~c;
}
static uint8_t crc5(uint16_t v11)
{
    uint8_t c = 0x1F;
    for (int i = 0; i < 11; i++) { uint8_t fb = (uint8_t)((c ^ (v11 >> i)) & 1); c >>= 1; if (fb) c ^= 0x14; }
    return (uint8_t)(~c & 0x1F);
}

static void release(void)                        // idle: D- pulled up, D+ pulled down by the host side
{
    ext_level[cfg.dp_pin] = 0; ext_level[cfg.dm_pin] = 1;
}

// Build NRZI/stuffed levels for a packet (pid + payload) into txl[] and start it after the turnaround.
static void tx_packet(uint8_t pid, const uint8_t *p, int n, int with_crc, uint64_t eop_end)
{
    uint8_t bytes[16]; int nb = 0;
    bytes[nb++] = 0x80; bytes[nb++] = pid;       // SYNC (KJKJKJKK = 00000001 LSB first), PID
    for (int i = 0; i < n; i++) bytes[nb++] = p[i];
    if (with_crc) { uint16_t c = crc16(p, n); bytes[nb++] = (uint8_t)c; bytes[nb++] = (uint8_t)(c >> 8); }
    txn = 0;
    int cur = J, ones = 0;
#define PUTL(s) do { if (txn < (int)sizeof txl) txl[txn++] = (uint8_t)(s); } while (0)
    for (int b = 0; b < nb; b++)
        for (int k = 0; k < 8; k++) {
            int bit = (bytes[b] >> k) & 1;
            if (!bit) cur = cur == J ? K : J;
            PUTL(cur);
            if (b == 0) continue;                // the SYNC byte is not stuffed
            ones = bit ? ones + 1 : 0;
            if (ones == 6) { cur = cur == J ? K : J; PUTL(cur); ones = 0; }
        }
    PUTL(SE0); PUTL(SE0); PUTL(J);
    txi = 0; tx_active = 1;
    soc_schedule();
    if (dbg > 0) { fprintf(stderr, "usbls tx pid %02x n=%d bits=%d at %.1fus\n", pid, n, txn, (double)(eop_end + (uint64_t)TURNAROUND_BITS * BIT_TICKS3 / 3) / 160.0); }
    tx_t0 = eop_end + (uint64_t)TURNAROUND_BITS * BIT_TICKS3 / 3;
}
static void tx_hs(uint8_t pid, uint64_t t) { tx_packet(pid, NULL, 0, 0, t); }
static void tx_data(uint8_t pid, const uint8_t *p, int n, uint64_t t) { tx_packet(pid, p, n, 1, t); }

uint64_t soc_usb_ls_due(void)
{
    if (!cfg.enabled || !tx_active) return UINT64_MAX;
    return tx_t0 + (uint64_t)txi * BIT_TICKS3 / 3;
}
void soc_usb_ls_event(uint64_t now)
{
    if (!cfg.enabled || !tx_active) return;
    while (tx_active && now >= tx_t0 + (uint64_t)txi * BIT_TICKS3 / 3) {
        if (txi >= txn) { tx_active = 0; release(); cur_state = J; cur_since = now; gpio_eval(); break; }
        int st = txl[txi++];
        ext_level[cfg.dp_pin] = (st == K) ? 1 : 0;
        ext_level[cfg.dm_pin] = (st == J) ? 1 : 0;
        gpio_eval();
    }
}

// ---- control requests
static const uint8_t dev_desc[18] = { 18, 1, 0x10, 0x01, 0, 0, 0, 8, 0x6D, 0x04, 0x34, 0xC5, 0x00, 0x01, 1, 2, 0, 1 };
static int cfg_desc(uint8_t *d)
{
    static const uint8_t kb[] = { 9, 4, 0, 0, 1, 3, 1, 1, 0,  9, 0x21, 0x11, 0x01, 0, 1, 0x22, 63, 0,  7, 5, 0x81, 3, 8, 0, 10 };
    static const uint8_t ms[] = { 9, 4, 1, 0, 1, 3, 1, 2, 0,  9, 0x21, 0x11, 0x01, 0, 1, 0x22, 52, 0,  7, 5, 0x82, 3, 4, 0, 10 };
    int n = 0;
    uint8_t h[9] = { 9, 2, 0, 0, (uint8_t)(cfg.mouse ? 2 : 1), 1, 0, 0xA0, 50 };
    memcpy(d + n, h, 9); n += 9;
    memcpy(d + n, kb, sizeof kb); n += sizeof kb;
    if (cfg.mouse) { memcpy(d + n, ms, sizeof ms); n += sizeof ms; }
    d[2] = (uint8_t)n; d[3] = 0;
    return n;
}
static void bus_reset(void)
{
    addr = pending_addr = configured = 0; ctrl_toggle = 1; in_status = have_setup = 0;
    memset(ep_toggle, 0, sizeof ep_toggle); memset(awaiting_ack, 0, sizeof awaiting_ack);
    resp_len = resp_pos = 0; n_reset++;
}
static void setup_received(void)
{
    uint16_t wValue = (uint16_t)(setup[2] | setup[3] << 8), wLength = (uint16_t)(setup[6] | setup[7] << 8);
    resp_len = resp_pos = 0; ctrl_toggle = 1; in_status = 0; have_setup = 1;
    if (setup[0] == 0x80 && setup[1] == 6) {
        uint8_t t[64];
        if ((wValue >> 8) == 1) { memcpy(t, dev_desc, 18); resp_len = 18; }
        else if ((wValue >> 8) == 2) resp_len = cfg_desc(t);
        if (resp_len > wLength) resp_len = wLength;
        memcpy(resp, t, resp_len);
    }
    if (setup[0] == 0x21 && setup[1] == 0x0B) proto_requests++;
    if (setup[0] == 0x21 && setup[1] == 0x0A) idle_requests++;
}

// ---- a decoded packet from the host
static void packet(const uint8_t *b, int n, uint64_t t_end)
{
    if (dbg < 0) dbg = getenv("USBLS_DEBUG") != NULL;
    if (dbg) { fprintf(stderr, "usbls @%.1fus rx n=%d:", (double)t_end / 160.0, n); for (int i = 0; i < n; i++) fprintf(stderr, " %02x", b[i]); fprintf(stderr, "\n"); }
    if (n < 1 || ((b[0] ^ (b[0] >> 4)) & 0x0F) != 0x0F) { n_bad++; return; }
    uint8_t pid = b[0];
    if (pid == PID_SETUP || pid == PID_OUT || pid == PID_IN || pid == PID_SOF) {
        if (n != 3) { n_bad++; return; }
        uint16_t v = (uint16_t)(b[1] | (b[2] & 7) << 8);
        if ((b[2] >> 3) != crc5(v)) { n_bad++; tok_ok = 0; return; }
        tok_pid = pid; tok_addr = v & 0x7F; tok_ep = (v >> 7) & 0xF; tok_ok = (pid != PID_SOF);
        if (pid == PID_SOF) return;
        if (tok_addr != addr) { tok_ok = 0; return; }
        if (pid == PID_IN) {
            n_in++;
            if (tok_ep == 0) {
                if (!have_setup) { tx_hs(PID_STALL, t_end); return; }
                if (setup[0] & 0x80) {                                   // device-to-host: data stage (or zero-length status)
                    int c = resp_len - resp_pos; if (c > 8) c = 8;
                    tx_data(ctrl_toggle ? PID_DATA1 : PID_DATA0, resp + resp_pos, c, t_end);
                    resp_pos += c; ctrl_toggle ^= 1; n_data++;
                } else {                                                 // status stage of a no-data request
                    if (setup[1] == 5) pending_addr = setup[2];
                    if (setup[1] == 9) configured = setup[2];
                    tx_data(PID_DATA1, NULL, 0, t_end); in_status = 1;
                }
            } else if (tok_ep <= 2 && configured && !(tok_ep == 2 && !cfg.mouse)) {
                int e = tok_ep;
                if (awaiting_ack[e]) { tx_data(ep_toggle[e] ? PID_DATA1 : PID_DATA0, last_data[e], last_len[e], t_end); n_data++; return; }
                if (e == 1 && kq_n) { memcpy(last_data[1], kq[0], 8); last_len[1] = 8; }
                else if (e == 2 && mq_n) { memcpy(last_data[2], mq[0], 4); last_len[2] = 4; }
                else { tx_hs(PID_NAK, t_end); n_nak++; return; }
                awaiting_ack[e] = 1;
                tx_data(ep_toggle[e] ? PID_DATA1 : PID_DATA0, last_data[e], last_len[e], t_end); n_data++;
            } else tx_hs(PID_STALL, t_end);
        } else if (pid == PID_SETUP) n_setup++; else n_out++;
        return;
    }
    if (pid == PID_DATA0 || pid == PID_DATA1) {
        if (n < 3 || !tok_ok) return;
        uint16_t c = crc16(b + 1, n - 3);
        if ((uint16_t)(b[n - 2] | b[n - 1] << 8) != c) { n_bad++; return; }   // bad CRC: stay silent, the host retries
        if (tok_pid == PID_SETUP && tok_ep == 0 && n - 3 == 8) { memcpy(setup, b + 1, 8); setup_received(); tx_hs(PID_ACK, t_end); }
        else if (tok_pid == PID_OUT && tok_ep == 0) tx_hs(PID_ACK, t_end);
        else tx_hs(PID_ACK, t_end);
        tok_ok = 0;
        return;
    }
    if (pid == PID_ACK) {
        n_ack++;
        if (in_status) { in_status = 0; if (setup[1] == 5 && !(setup[0] & 0x80)) addr = pending_addr; }
        if (tok_pid == PID_IN && tok_ep >= 1 && tok_ep <= 2 && awaiting_ack[tok_ep]) {
            int e = tok_ep; awaiting_ack[e] = 0; ep_toggle[e] ^= 1;
            if (e == 1 && kq_n) { memmove(kq[0], kq[1], 8 * 7); kq_n--; }
            if (e == 2 && mq_n) { memmove(mq[0], mq[1], 4 * 7); mq_n--; }
        }
    }
}

static void decode_runs(uint64_t t_end)
{
    // runs[]: the host's line states from the first K after idle up to (not including) the EOP's SE0.
    uint8_t bytes[16]; int nb = 0, bitn = 0, ones = 0, cur = 0, prev = J, first = 1, drop = 0;
    uint16_t acc = 0; int sync_bits = 0;
    for (int r = 0; r < nruns; r++) {
        int st = runs[r].st;
        if (st == SE0) break;
        int nbits = (int)((runs[r].ticks * 3u + BIT_TICKS3 / 2) / BIT_TICKS3);
        if (nbits < 1) nbits = 1;
        if (nbits > 8) { n_bad++; if (dbg > 0) fprintf(stderr, "usbls bad run %d bits\n", nbits); return; }
        for (int i = 0; i < nbits; i++) {
            int bit = (i == 0) ? (st == prev ? 1 : 0) : 1;
            prev = st;
            if (first) { sync_bits++; if (sync_bits == 8) { first = 0; ones = 0; } continue; }   // 7 zeros + 1: the SYNC
            if (drop) { drop = 0; if (bit) { n_bad++; return; } ones = 0; continue; }          // stuffed zero
            ones = bit ? ones + 1 : 0;
            if (ones == 6) drop = 1;
            acc |= (uint16_t)(bit << bitn); bitn++;
            if (bitn == 8) { if (nb < 16) bytes[nb++] = (uint8_t)acc; acc = 0; bitn = 0; }
        }
    }
    (void)cur;
    if (first || bitn) { n_bad++; if (dbg > 0) fprintf(stderr, "usbls bad framing first=%d bitn=%d runs=%d\n", first, bitn, nruns); return; }
    packet(bytes, nb, t_end);
}

void soc_usb_ls_pins(uint64_t tick)
{
    if (!cfg.enabled || tx_active) return;
    int dp = (level_now >> cfg.dp_pin) & 1, dm = (level_now >> cfg.dm_pin) & 1;
    int st = dp ? (dm ? 3 : K) : (dm ? J : SE0);
    if (st == cur_state) return;
    uint32_t dur = (uint32_t)(tick - cur_since);
    int prev = cur_state; cur_state = st; cur_since = tick;
    if (prev == SE0 && dur > 160u * 100u) bus_reset();                 // SE0 for over 100 us: bus reset
    if (!rec) {
        if (prev == J && st == K) { rec = 1; nruns = 0; }              // SYNC starts
        else if (prev == SE0 && st == J) n_keep++;                     // a keep-alive EOP
        return;
    }
    if (nruns < MAXRUNS) { runs[nruns].st = (uint8_t)prev; runs[nruns].ticks = dur; nruns++; }
    if (prev == SE0 && st == J) {                                       // EOP finished: the packet is complete
        rec = 0;
        nruns--;                                                        // drop the SE0 run itself
        // the first SE0 run ends the data; keep only runs before it
        decode_runs(tick);
    }
}

void soc_usb_ls_config(const usb_ls_cfg_t *c)
{
    cfg = *c;
    soc_usb_ls_reset();
}
void soc_usb_ls_reset(void)
{
    tx_active = 0; rec = 0; nruns = 0; cur_state = J; cur_since = E.tick; kq_n = mq_n = 0;
    bus_reset(); n_reset = 0; n_setup = n_in = n_out = n_ack = n_nak = n_data = n_bad = n_keep = 0; proto_requests = idle_requests = 0;
    if (cfg.enabled) { release(); }
}
void soc_usb_ls_key(uint8_t mods, const uint8_t *keys, int n)
{
    if (kq_n >= 8) return;
    uint8_t *r = kq[kq_n++]; memset(r, 0, 8); r[0] = mods;
    for (int i = 0; i < n && i < 6; i++) r[2 + i] = keys[i];
}
void soc_usb_ls_mouse(uint8_t b, int8_t dx, int8_t dy)
{
    if (mq_n >= 8) return;
    uint8_t *r = mq[mq_n++]; r[0] = b; r[1] = (uint8_t)dx; r[2] = (uint8_t)dy; r[3] = 0;
}
const char *soc_usb_ls_status(void)
{
    static char s[256];
    snprintf(s, sizeof s, "usb: addr %u cfg %u setup %u in %u out %u ack %u nak %u data %u bad %u reset %u keepalive %u setproto %u setidle %u",
             addr, configured, n_setup, n_in, n_out, n_ack, n_nak, n_data, n_bad, n_reset, n_keep, proto_requests, idle_requests);
    return s;
}
