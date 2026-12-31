// ESP32 linked-list DMA (lldesc_t) shared by SPI2/SPI3 and I2S0/I2S1.
// Descriptor: word0 size[11:0] length[23:12] offset[27:24] sosf[28] eof[30] owner[31], word1 buffer, word2 next.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "esp32_host.h"

#define LLDESC_SIZE(w)   ((w) & 0xFFFu)
#define LLDESC_LEN(w)    (((w) >> 12) & 0xFFFu)
#define LLDESC_EOF       (1u << 30)
#define LLDESC_OWNER     (1u << 31)

enum { DMA_EV_NONE = 0, DMA_EV_DESC_DONE = 1, DMA_EV_EOF = 2, DMA_EV_TOTAL_EOF = 4, DMA_EV_DSCR_ERR = 8 };

struct esp32_dma_ch {
    uint32_t start;        // first descriptor address (low 20 bits are used by the link registers, full address kept here)
    uint32_t cur;          // current descriptor address, 0 when idle
    uint32_t w0, buf, next;
    uint32_t pos;          // byte position inside the current descriptor
    int      running;
    uint32_t last_eof_desc;
};

void esp32_dma_start(struct esp32_dma_ch *c, uint32_t first_desc);
void esp32_dma_stop(struct esp32_dma_ch *c);
// Transmit side: copy up to n bytes out of memory. *ev collects DMA_EV_* flags. Returns bytes produced.
size_t esp32_dma_pull(struct esp32_dma_ch *c, const struct esp32_host *h, uint8_t *dst, size_t n, int *ev);
// Receive side: store n bytes into the list (descriptor length is written back, owner cleared, eof set when eof_after is true
// on the last byte). Returns bytes stored.
size_t esp32_dma_push(struct esp32_dma_ch *c, const struct esp32_host *h, const uint8_t *src, size_t n, int eof_after, int *ev);
