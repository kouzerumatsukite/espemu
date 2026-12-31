#include "esp32_dma.h"
#include <string.h>

static void load(struct esp32_dma_ch *c, uint32_t addr)
{
    uint32_t d[3] = { 0, 0, 0 };
    x32_dma_read(addr, d, 12);
    c->cur = addr;
    c->w0 = d[0]; c->buf = d[1]; c->next = d[2];
    c->pos = 0;
}

void esp32_dma_start(struct esp32_dma_ch *c, uint32_t first)
{
    c->start = first;
    c->cur = 0;
    c->running = 1;
    c->last_eof_desc = 0;
}

void esp32_dma_stop(struct esp32_dma_ch *c) { c->running = 0; }

// Close the current descriptor (hardware gives it back to the CPU), then move to the next one.
static void finish(struct esp32_dma_ch *c, uint32_t new_len, int rx, int *ev)
{
    uint32_t w0 = c->w0;
    if (rx) w0 = (w0 & ~(0xFFFu << 12)) | (new_len << 12);
    w0 &= ~LLDESC_OWNER;
    x32_dma_write(c->cur, &w0, 4);
    *ev |= DMA_EV_DESC_DONE;
    if (c->w0 & LLDESC_EOF) { *ev |= DMA_EV_EOF; c->last_eof_desc = c->cur; }
    if (!c->next) { *ev |= DMA_EV_TOTAL_EOF; c->running = 0; c->cur = 0; return; }
    c->cur = 0;
    c->start = c->next;
}

static int ensure(struct esp32_dma_ch *c, int *ev)
{
    if (!c->running) return 0;
    if (!c->cur) {
        load(c, c->start);
        if (!(c->w0 & LLDESC_OWNER)) { *ev |= DMA_EV_DSCR_ERR; c->running = 0; c->cur = 0; return 0; }
    }
    return 1;
}

size_t esp32_dma_pull(struct esp32_dma_ch *c, uint8_t *dst, size_t n, int *ev)
{
    size_t got = 0;
    int e = 0;
    while (got < n && ensure(c, &e)) {
        uint32_t len = LLDESC_LEN(c->w0);
        uint32_t chunk = len - c->pos;
        if (chunk > n - got) chunk = (uint32_t)(n - got);
        if (chunk && !x32_dma_read(c->buf + c->pos, dst + got, chunk)) memset(dst + got, 0, chunk);
        got += chunk; c->pos += chunk;
        if (c->pos >= len) finish(c, len, 0, &e);
    }
    if (ev) *ev |= e;
    return got;
}

size_t esp32_dma_push(struct esp32_dma_ch *c, const uint8_t *src, size_t n, int eof_after, int *ev)
{
    size_t put = 0;
    int e = 0;
    while (put < n && ensure(c, &e)) {
        uint32_t size = LLDESC_SIZE(c->w0);
        uint32_t chunk = size - c->pos;
        if (chunk > n - put) chunk = (uint32_t)(n - put);
        if (chunk) x32_dma_write(c->buf + c->pos, src + put, chunk);
        put += chunk; c->pos += chunk;
        int last = put >= n && eof_after;
        if (c->pos >= size || last) {
            if (last) c->w0 |= LLDESC_EOF;
            finish(c, c->pos, 1, &e);
            if (last) { e |= DMA_EV_EOF; }
        }
    }
    if (ev) *ev |= e;
    return put;
}
