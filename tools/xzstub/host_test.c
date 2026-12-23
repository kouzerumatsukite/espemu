// Host test for lzma_dec.c: decodes a `.lzma` file (known uncompressed size in the header) in small packets,
// the way the stub receives it, and writes the result.   host_test IN.lzma OUT [packet_size]
#include "lzma_dec.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s IN.lzma OUT [packet]\n", argv[0]); return 1; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 1;
    static uint8_t buf[1 << 24];
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    size_t pkt = argc > 3 ? (size_t)atoi(argv[3]) : 1024;
    uint64_t usize = 0;
    for (int i = 7; i >= 0; --i) usize = usize << 8 | buf[5 + i];

    static uint8_t dict[32768];
    static uint16_t probs[LZMA_NUM_PROBS];
    lzma_t d;
    if (lzma_init(&d, buf[0], dict, 32768, probs)) { fprintf(stderr, "unsupported props\n"); return 1; }
    const uint8_t *in = buf + 13;
    size_t inlen = n - 13, fed = 0, have = 0, outp = 0;
    static uint8_t q[8192];
    int started = 0;
    FILE *o = fopen(argv[2], "wb");
    for (;;) {
        if (fed < inlen) {
            size_t c = inlen - fed < pkt ? inlen - fed : pkt;
            memcpy(q + have, in + fed, c);
            have += c; fed += c;
        }
        int last = fed >= inlen;
        if (last) memset(q + have, 0, LZMA_NEED_IN);
        size_t p = 0;
        if (!started) {
            if (have < 5) continue;
            if (lzma_start(&d, q)) { fprintf(stderr, "bad stream start\n"); return 2; }
            p = 5; started = 1;
        }
        while (d.pos < usize && (last || have - p >= LZMA_NEED_IN)) {
            const uint8_t *np = lzma_step(&d, q + p, 0);
            if (!np) { fprintf(stderr, "decode error %d at %u\n", d.error, d.pos); return 3; }
            p = (size_t)(np - q);
            while (d.pos - outp >= 4096 || (d.pos >= usize && outp < usize)) {
                size_t c = d.pos - outp > 4096 ? 4096 : d.pos - outp;
                if (outp + c > usize) c = usize - outp;
                for (size_t i = 0; i < c; ++i) fputc(d.dict[(outp + i) & 32767], o);
                outp += c;
            }
        }
        memmove(q, q + p, have - p);
        have -= p;
        if (d.pos >= usize) break;
    }
    fclose(o);
    return 0;
}
