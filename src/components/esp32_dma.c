#include "esp32_dma.h"

static void load(struct esp32_dma_ch *c, const struct esp32_host *h, uint32_t addr)
{
    c->cur = addr;
    c->w0 = h->rd32(h->ctx, addr);
    c->buf = h->rd32(h->ctx, addr + 4);
    c->next = h->rd32(h->ctx, addr + 8);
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
static void finish(struct esp32_dma_ch *c, const struct esp32_host *h, uint32_t new_len, int rx, int *ev)
{
    uint32_t w0 = c->w0;
    if (rx) w0 = (w0 & ~(0xFFFu << 12)) | (new_len << 12);
    w0 &= ~LLDESC_OWNER;
    h->wr32(h->ctx, c->cur, w0);
    *ev |= DMA_EV_DESC_DONE;
    if (c->w0 & LLDESC_EOF) { *ev |= DMA_EV_EOF; c->last_eof_desc = c->cur; }
    if (!c->next) { *ev |= DMA_EV_TOTAL_EOF; c->running = 0; c->cur = 0; return; }
    c->cur = 0;
    c->start = c->next;
}

static int ensure(struct esp32_dma_ch *c, const struct esp32_host *h, int *ev)
{
    if (!c->running) return 0;
    if (!c->cur) {
        load(c, h, c->start);
        if (!(c->w0 & LLDESC_OWNER)) { *ev |= DMA_EV_DSCR_ERR; c->running = 0; c->cur = 0; return 0; }
    }
    return 1;
}

size_t esp32_dma_pull(struct esp32_dma_ch *c, const struct esp32_host *h, uint8_t *dst, size_t n, int *ev)
{
    size_t got = 0;
    int e = 0;
    while (got < n && ensure(c, h, &e)) {
        uint32_t len = LLDESC_LEN(c->w0);
        while (c->pos < len && got < n) {
            uint32_t a = c->buf + c->pos;
            dst[got++] = (uint8_t)(h->rd32(h->ctx, a & ~3u) >> (8 * (a & 3)));
            c->pos++;
        }
        if (c->pos >= len) finish(c, h, len, 0, &e);
    }
    if (ev) *ev |= e;
    return got;
}

size_t esp32_dma_push(struct esp32_dma_ch *c, const struct esp32_host *h, const uint8_t *src, size_t n, int eof_after, int *ev)
{
    size_t put = 0;
    int e = 0;
    while (put < n && ensure(c, h, &e)) {
        uint32_t size = LLDESC_SIZE(c->w0);
        while (c->pos < size && put < n) {
            uint32_t a = c->buf + c->pos, sh = 8 * (a & 3);
            uint32_t w = h->rd32(h->ctx, a & ~3u);
            h->wr32(h->ctx, a & ~3u, (w & ~(0xFFu << sh)) | ((uint32_t)src[put++] << sh));
            c->pos++;
        }
        int last = put >= n && eof_after;
        if (c->pos >= size || last) {
            if (last) c->w0 |= LLDESC_EOF;
            finish(c, h, c->pos, 1, &e);
            if (last) { e |= DMA_EV_EOF; }
        }
    }
    if (ev) *ev |= e;
    return put;
}
