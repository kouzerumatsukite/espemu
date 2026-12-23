// Streaming LZMA1 decoder for the ESP8266 xz flasher stub.
//
// Decodes a raw LZMA stream (the payload of a `.lzma` file, after the 13 byte header) symbol by
// symbol into a circular dictionary.  Every symbol is decoded atomically: the caller guarantees
// LZMA_NEED_IN readable bytes before calling lzma_step(), so input can arrive in small packets
// without an explicit resumable state machine.  Written for this project, MIT (see repository LICENSE).
#pragma once
#include <stdint.h>

#define LZMA_NEED_IN  32          // worst case input bytes one symbol can consume (spec bound is < 24)
#define LZMA_LC_MAX   3
#define LZMA_LP_MAX   0           // lp=0 keeps the literal table at 0x300<<lc entries
#define LZMA_PB_MAX   2
#define LZMA_NUM_PROBS (1846 + (0x300 << (LZMA_LC_MAX + LZMA_LP_MAX)))

typedef struct {
    uint32_t range, code;
    uint32_t state, rep0, rep1, rep2, rep3;
    uint32_t pos;                 // total bytes produced
    uint32_t dict_size;           // window size, power of two (the circular buffer length)
    uint32_t lc, pb;
    uint8_t *dict;
    uint16_t *probs;
    int error;
} lzma_t;

// props = (pb*5+lp)*9+lc as in the .lzma header.  Returns 0 on success, -1 if unsupported.
int lzma_init(lzma_t *d, uint8_t props, uint8_t *dict, uint32_t dict_size, uint16_t *probs);
// Starts the range coder from the first 5 stream bytes (first must be 0).  Returns 0 or -1.
int lzma_start(lzma_t *d, const uint8_t *in);
// Decodes one symbol from *in (at least LZMA_NEED_IN bytes valid).  Returns the new input pointer, or
// NULL on corrupt data (d->error set).  Output goes to d->dict and d->pos advances.
// `limit` caps how many bytes this call may produce (a match is cut at it and the remainder is dropped).
const uint8_t *lzma_step(lzma_t *d, const uint8_t *in, uint32_t limit);
