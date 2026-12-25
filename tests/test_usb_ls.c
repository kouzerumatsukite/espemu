// Unit test for the simulated USB low-speed device (src/components/usb_ls.c): a host-side transmitter drives D+/D-
// with NRZI-coded, bit-stuffed packets the way Minespclone's bit-banged host does, the device model answers on
// ext_level[], and the test decodes the answer from the recorded line states.
#include "soc_internal.h"
#include "components/gpio.h"
#include "components/usb_ls.h"
#include <stdio.h>
#include <string.h>

emu_t E;
uint32_t level_now;
int ext_level[17];
void soc_schedule(void) {}

enum { SE0 = 0, J = 1, K = 2 };
#define DP 15
#define DM 0
#define BIT_T(n) ((uint64_t)(n) * 320 / 3)          // ticks for n bit times

static int host_driving, host_state = J;
static struct { uint64_t t; int st; } rec[512]; static int nrec, recording;

static int state_of(uint32_t lv) { int dp = (lv >> DP) & 1, dm = (lv >> DM) & 1; return dp ? K : dm ? J : SE0; }
void gpio_eval(void)                                 // what soc gpio_eval does for these two pins, then the device hook
{
    uint32_t nl = 0;
    if (host_driving) { if (host_state == K) nl |= 1u << DP; if (host_state == J) nl |= 1u << DM; }
    else { if (ext_level[DP] > 0) nl |= 1u << DP; if (ext_level[DM] > 0) nl |= 1u << DM; }
    int changed = state_of(nl) != state_of(level_now);
    level_now = nl;
    if (recording && !host_driving && changed && nrec < 512) { rec[nrec].t = E.tick; rec[nrec].st = state_of(nl); nrec++; }
    soc_usb_ls_pins(E.tick);
}

static void run_to(uint64_t t)                       // device events up to t, then the clock stands at t
{
    for (;;) {
        uint64_t d = soc_usb_ls_due();
        if (d == UINT64_MAX || d > t) break;
        E.tick = d; soc_usb_ls_event(d);
    }
    E.tick = t;
}
static void host_set(int st) { host_state = st; gpio_eval(); }

static uint16_t crc16(const uint8_t *p, int n)
{
    uint16_t c = 0xFFFF;
    for (int i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = (c & 1) ? (uint16_t)((c >> 1) ^ 0xA001) : (uint16_t)(c >> 1); }
    return (uint16_t)~c;
}
static uint8_t crc5(uint16_t v)
{
    uint8_t c = 0x1F;
    for (int i = 0; i < 11; i++) { uint8_t fb = (uint8_t)((c ^ (v >> i)) & 1); c >>= 1; if (fb) c ^= 0x14; }
    return (uint8_t)(~c & 0x1F);
}

// Send one packet from the host: SYNC, bytes (stuffed, NRZI), EOP, one J bit, then let go of the lines.
static void host_packet(const uint8_t *b, int n)
{
    host_driving = 1;
    int cur = J, ones = 0;
    uint64_t t = E.tick;
    host_set(J);
    for (int i = 0; i < 8 + n * 8; i++) {
        int bit = i < 8 ? (i == 7) : (b[(i - 8) / 8] >> ((i - 8) % 8)) & 1;
        if (!bit) cur = cur == J ? K : J;
        run_to(t); host_set(cur); t += BIT_T(1);
        if (i >= 8) { ones = bit ? ones + 1 : 0; if (ones == 6) { cur = cur == J ? K : J; run_to(t); host_set(cur); t += BIT_T(1); ones = 0; } }
    }
    run_to(t); host_set(SE0); t += BIT_T(2);
    run_to(t); host_set(J); t += BIT_T(1);
    run_to(t); host_driving = 0; gpio_eval();        // released: the device's pull-up holds J
}
static void token(uint8_t pid, int addr, int ep)
{
    uint16_t v = (uint16_t)(addr | ep << 7);
    uint8_t b[3] = { pid, (uint8_t)v, (uint8_t)((v >> 8) | crc5(v) << 3) };
    host_packet(b, 3);
}
static void data(uint8_t pid, const uint8_t *p, int n)
{
    uint8_t b[16]; b[0] = pid; memcpy(b + 1, p, n);
    uint16_t c = crc16(p, n); b[1 + n] = (uint8_t)c; b[2 + n] = (uint8_t)(c >> 8);
    host_packet(b, n + 3);
}
static void ack(void) { uint8_t b[1] = { 0xD2 }; host_packet(b, 1); }

// Let the device run, then decode what it sent (as a host would) into bytes[]; returns the byte count (-1: nothing).
static int device_reply(uint8_t *bytes)
{
    nrec = 0; recording = 1;
    run_to(E.tick + BIT_T(150));
    recording = 0;
    if (!nrec) return -1;
    int nb = 0, bitn = 0, ones = 0, drop = 0, prev = J, first = 1, sync = 0; unsigned acc = 0;
    for (int r = 0; r < nrec; r++) {
        if (rec[r].st == SE0) break;
        uint64_t end = rec[r + 1 < nrec ? r + 1 : r].t;
        int nbits = r + 1 < nrec ? (int)((end - rec[r].t) * 3 / 320 + 0) : 1;
        uint64_t dur = r + 1 < nrec ? end - rec[r].t : 0;
        nbits = (int)((dur * 3 + 160) / 320); if (nbits < 1) nbits = 1;
        for (int i = 0; i < nbits; i++) {
            int bit = i == 0 ? (rec[r].st == prev ? 1 : 0) : 1; prev = rec[r].st;
            if (first) { if (++sync == 8) { first = 0; ones = 0; } continue; }
            if (drop) { drop = 0; ones = 0; continue; }
            ones = bit ? ones + 1 : 0; if (ones == 6) drop = 1;
            acc |= (unsigned)bit << bitn; if (++bitn == 8) { bytes[nb++] = (uint8_t)acc; acc = 0; bitn = 0; }
        }
    }
    return nb;
}

static int fails;
#define CHECK(c) do { if (!(c)) { ++fails; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static void setup_pkt(int addr, const uint8_t s[8])
{
    uint8_t r[16];
    token(0x2D, addr, 0); data(0xC3, s, 8);
    int n = device_reply(r); CHECK(n == 1 && r[0] == 0xD2);          // ACK
}
static int in_ep(int addr, int ep, uint8_t *r) { token(0x69, addr, ep); return device_reply(r); }

int main(void)
{
    for (int i = 0; i <= 16; i++) ext_level[i] = -1;
    usb_ls_cfg_t c = { 1, DP, DM, 1 };
    soc_usb_ls_config(&c);
    level_now = 1u << DM; E.tick = 1000;

    // bus reset: SE0 for 20 ms
    host_driving = 1; host_set(SE0); run_to(E.tick + 160000ull * 20000 / 1000 * 1); host_set(J); host_driving = 0; gpio_eval();

    uint8_t r[16]; int n;
    static const uint8_t get_dev[8] = { 0x80, 6, 0, 1, 0, 0, 0x12, 0 };
    setup_pkt(0, get_dev);
    n = in_ep(0, 0, r);                                              // first 8 bytes of the device descriptor, DATA1
    CHECK(n == 11 && r[0] == 0x4B && r[1] == 18 && r[2] == 1);
    if (n > 0) { printf("dev desc chunk:"); for (int i = 0; i < n; i++) printf(" %02x", r[i]); printf("\n"); }
    CHECK(n == 11 && (uint16_t)(r[9] | r[10] << 8) == crc16(r + 1, 8));
    ack();
    n = in_ep(0, 0, r); CHECK(n == 11 && r[0] == 0xC3);               // next chunk, DATA0 (toggle flipped)
    ack();

    // set address 5: SETUP, status IN is a zero-length DATA1, the address takes effect after the host's ACK
    static const uint8_t set_addr[8] = { 0, 5, 5, 0, 0, 0, 0, 0 };
    setup_pkt(0, set_addr);
    n = in_ep(0, 0, r); CHECK(n == 3 && r[0] == 0x4B);
    ack();
    token(0x69, 0, 0); n = device_reply(r); CHECK(n == -1);          // old address: silence
    static const uint8_t get_cfg[8] = { 0x80, 6, 0, 2, 0, 0, 9, 0 };
    setup_pkt(5, get_cfg);
    n = in_ep(5, 0, r); CHECK(n == 11 && r[0] == 0x4B && r[1] == 9 && r[2] == 2 && r[5] == 2);   // 2 interfaces
    ack();

    // set configuration 1, then the interrupt endpoints
    static const uint8_t set_cfg[8] = { 0, 9, 1, 0, 0, 0, 0, 0 };
    setup_pkt(5, set_cfg);
    n = in_ep(5, 0, r); CHECK(n == 3 && r[0] == 0x4B);
    ack();
    n = in_ep(5, 1, r); CHECK(n == 1 && r[0] == 0x5A);               // NAK: nothing to report
    uint8_t keys[1] = { 0x51 };
    soc_usb_ls_key(0, keys, 1); soc_usb_ls_key(0, keys, 0);
    n = in_ep(5, 1, r); CHECK(n == 11 && r[0] == 0xC3 && r[3] == 0x51);   // DATA0, key down
    n = in_ep(5, 1, r); CHECK(n == 11 && r[0] == 0xC3 && r[3] == 0x51);   // not ACKed: the same report again
    ack();
    n = in_ep(5, 1, r); CHECK(n == 11 && r[0] == 0x4B && r[3] == 0x00);   // DATA1, all keys released
    ack();
    n = in_ep(5, 1, r); CHECK(n == 1 && r[0] == 0x5A);
    soc_usb_ls_mouse(1, 10, -5);
    n = in_ep(5, 2, r); CHECK(n == 7 && r[0] == 0xC3 && r[1] == 1 && r[2] == 10 && r[3] == 0xFB);
    ack();
    token(0x69, 5, 3); n = device_reply(r); CHECK(n == 1 && r[0] == 0x1E);   // no endpoint 3: STALL

    // bad token CRC: ignored
    { uint8_t b[3] = { 0x69, 5 | 0x80, 0x00 }; host_packet(b, 3); n = device_reply(r); CHECK(n == -1); }

    // a bus reset forgets the address
    host_driving = 1; host_set(SE0); run_to(E.tick + 160ull * 3000); host_set(J); host_driving = 0; gpio_eval();
    token(0x69, 5, 1); n = device_reply(r); CHECK(n == -1);
    setup_pkt(0, get_dev);

    printf("%s\n", soc_usb_ls_status());
    if (fails) { printf("usb_ls: %d failures\n", fails); return 1; }
    puts("usb_ls: ok");
    return 0;
}
