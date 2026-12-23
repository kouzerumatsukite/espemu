
#include "lzma_dec.h"

#define BITS 11
#define TOP  (1u << 24)
#define MOVE 5

// Probability array layout (offsets into probs[]).
#define P_IS_MATCH   0                      // [12][16]
#define P_IS_REP     (P_IS_MATCH + 192)     // [12]
#define P_IS_REP0    (P_IS_REP + 12)
#define P_IS_REP1    (P_IS_REP0 + 12)
#define P_IS_REP2    (P_IS_REP1 + 12)
#define P_REP0_LONG  (P_IS_REP2 + 12)       // [12][16]
#define P_POS_SLOT   (P_REP0_LONG + 192)    // [4][64]
#define P_SPECIAL    (P_POS_SLOT + 256)     // 114 (128 - 14)
#define P_ALIGN      (P_SPECIAL + 114)      // [16]
#define P_LEN        (P_ALIGN + 16)         // len coder: choice, choice2, low[16][8], mid[16][8], high[256]
#define P_LEN_SIZE   (2 + 128 + 128 + 256)
#define P_REPLEN     (P_LEN + P_LEN_SIZE)
#define P_LIT        (P_REPLEN + P_LEN_SIZE)
// P_LIT == 1846

typedef struct { uint32_t range, code; const uint8_t *in; } rc_t;

static inline int rc_bit(rc_t *r, uint16_t *p)
{
    if (r->range < TOP) { r->range <<= 8; r->code = (r->code << 8) | *r->in++; }
    uint32_t bound = (r->range >> BITS) * *p;
    if (r->code < bound) { r->range = bound; *p += (2048 - *p) >> MOVE; return 0; }
    r->range -= bound; r->code -= bound; *p -= *p >> MOVE; return 1;
}

static inline uint32_t rc_direct(rc_t *r, int n)
{
    uint32_t res = 0;
    do {
        if (r->range < TOP) { r->range <<= 8; r->code = (r->code << 8) | *r->in++; }
        r->range >>= 1;
        r->code -= r->range;
        uint32_t t = 0u - (r->code >> 31);
        r->code += r->range & t;
        res = (res << 1) + t + 1;
    } while (--n);
    return res;
}

static inline uint32_t tree(rc_t *r, uint16_t *p, int bits)
{
    uint32_t m = 1;
    for (int i = 0; i < bits; ++i) m = (m << 1) + rc_bit(r, p + m);
    return m - (1u << bits);
}

static inline uint32_t tree_rev(rc_t *r, uint16_t *p, int bits)
{
    uint32_t m = 1, v = 0;
    for (int i = 0; i < bits; ++i) { uint32_t b = rc_bit(r, p + m); m = (m << 1) + b; v |= b << i; }
    return v;
}

static uint32_t len_decode(rc_t *r, uint16_t *p, uint32_t pos_state)
{
    if (!rc_bit(r, p)) return tree(r, p + 2 + pos_state * 8, 3);
    if (!rc_bit(r, p + 1)) return 8 + tree(r, p + 2 + 128 + pos_state * 8, 3);
    return 16 + tree(r, p + 2 + 256, 8);
}

int lzma_init(lzma_t *d, uint8_t props, uint8_t *dict, uint32_t dict_size, uint16_t *probs)
{
    if (props >= 9 * 5 * 5) return -1;
    uint32_t lc = props % 9, rest = props / 9, lp = rest % 5, pb = rest / 5;
    if (lc > LZMA_LC_MAX || lp != 0 || pb > LZMA_PB_MAX) return -1;
    if (dict_size < 4096 || (dict_size & (dict_size - 1))) return -1;
    d->lc = lc; d->pb = pb; d->dict = dict; d->dict_size = dict_size; d->probs = probs;
    d->state = 0; d->rep0 = d->rep1 = d->rep2 = d->rep3 = 0; d->pos = 0; d->error = 0;
    uint32_t n = 1846 + (0x300u << lc);
    for (uint32_t i = 0; i < n; ++i) probs[i] = 1024;
    return 0;
}

int lzma_start(lzma_t *d, const uint8_t *in)
{
    if (in[0] != 0) return -1;
    d->code = ((uint32_t)in[1] << 24) | ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 8) | in[4];
    d->range = 0xFFFFFFFFu;
    return 0;
}

static inline void put(lzma_t *d, uint8_t b) { d->dict[d->pos & (d->dict_size - 1)] = b; d->pos++; }

const uint8_t *lzma_step(lzma_t *d, const uint8_t *in, uint32_t limit)
{
    rc_t r = { d->range, d->code, in };
    uint16_t *P = d->probs;
    uint32_t mask = d->dict_size - 1;
    uint32_t pos_state = d->pos & ((1u << d->pb) - 1);
    uint32_t st = d->state;
    uint32_t len;
    (void)limit;

    if (!rc_bit(&r, P + P_IS_MATCH + st * 16 + pos_state)) {
        // literal
        uint32_t prev = d->pos ? d->dict[(d->pos - 1) & mask] : 0;
        uint16_t *lp = P + P_LIT + 0x300u * (prev >> (8 - d->lc));
        uint32_t sym = 1;
        if (st >= 7) {
            uint32_t match = d->dict[(d->pos - d->rep0 - 1) & mask];
            uint32_t off = 0x100;
            do {
                match <<= 1;
                uint32_t mb = match & off;
                uint32_t bit = rc_bit(&r, lp + off + mb + sym);
                sym = (sym << 1) | bit;
                off &= bit ? mb : ~mb;
            } while (sym < 0x100);
        } else {
            do { sym = (sym << 1) | rc_bit(&r, lp + sym); } while (sym < 0x100);
        }
        put(d, (uint8_t)sym);
        st = st < 4 ? 0 : st < 10 ? st - 3 : st - 6;
        goto done;
    }
    if (!rc_bit(&r, P + P_IS_REP + st)) {
        d->rep3 = d->rep2; d->rep2 = d->rep1; d->rep1 = d->rep0;
        len = len_decode(&r, P + P_LEN, pos_state);
        st = st < 7 ? 7 : 10;
        uint32_t slot = tree(&r, P + P_POS_SLOT + (len < 4 ? len : 3) * 64, 6);
        if (slot < 4) d->rep0 = slot;
        else {
            uint32_t nb = (slot >> 1) - 1;
            uint32_t dist = (2 | (slot & 1)) << nb;
            if (slot < 14) dist += tree_rev(&r, P + P_SPECIAL + dist - slot - 1, nb);
            else {
                dist += rc_direct(&r, nb - 4) << 4;
                dist += tree_rev(&r, P + P_ALIGN, 4);
            }
            d->rep0 = dist;
            if (dist == 0xFFFFFFFFu) { d->error = 2; return 0; }   // end marker: not used by our streams
        }
    } else {
        if (d->pos == 0) { d->error = 1; return 0; }
        if (!rc_bit(&r, P + P_IS_REP0 + st)) {
            if (!rc_bit(&r, P + P_REP0_LONG + st * 16 + pos_state)) {
                st = st < 7 ? 9 : 11;
                put(d, d->dict[(d->pos - d->rep0 - 1) & mask]);
                goto done;
            }
        } else {
            uint32_t dist;
            if (!rc_bit(&r, P + P_IS_REP1 + st)) dist = d->rep1;
            else {
                if (!rc_bit(&r, P + P_IS_REP2 + st)) dist = d->rep2;
                else { dist = d->rep3; d->rep3 = d->rep2; }
                d->rep2 = d->rep1;
            }
            d->rep1 = d->rep0; d->rep0 = dist;
        }
        len = len_decode(&r, P + P_REPLEN, pos_state);
        st = st < 7 ? 8 : 11;
    }
    len += 2;
    if (d->rep0 >= d->dict_size || d->rep0 >= d->pos) { d->error = 3; return 0; }
    for (uint32_t i = 0; i < len; ++i) put(d, d->dict[(d->pos - d->rep0 - 1) & mask]);
done:
    d->state = st; d->range = r.range; d->code = r.code;
    return r.in;
}
