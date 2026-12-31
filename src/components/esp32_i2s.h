// ESP32 I2S0/I2S1 (0x3FF4F000 / 0x3FF6D000) standard mode with DMA, TX and RX.
// Register layout from ESP-IDF soc/i2s_reg.h (offsets are as in the TRM); interrupt bit order and FIFO_CONF modes are
// taken from i2s_struct.h and not yet checked on a chip. LCD, camera and PDM modes are not modelled.
// Clock: I2S_CLK = PLL_D2 (160 MHz) or the APLL (set with esp32_i2s_set_apll_hz) divided by N + B/A;
// BCK = I2S_CLK / BCK_DIV_NUM; a sample slot is BITS_MOD BCK cycles; WS flips every slot.
#pragma once
#include <stdint.h>
#include "dev32.h"
#include "esp32_dma.h"

#define ESP32_I2S0_BASE 0x3FF4F000u
#define ESP32_I2S1_BASE 0x3FF6D000u
#define ESP32_I2S0_IRQ  25
#define ESP32_I2S1_IRQ  26
#define ESP32_I2S_FIFO_WORDS 64

// Sample sink: one call per channel slot as it starts on the wire. Source: asked for one sample per slot.
typedef void (*esp32_i2s_sink_fn)(void *ctx, int chan /* 0 left, 1 right */, uint32_t sample, int bits, uint64_t tick);
typedef uint32_t (*esp32_i2s_src_fn)(void *ctx, int chan, int bits, uint64_t tick);

struct esp32_i2s {
    int port; uint32_t base;
    uint32_t r[0x100 / 4];
    struct esp32_dma_ch out, in;
    uint32_t txf[ESP32_I2S_FIFO_WORDS]; int tx_n, tx_head;
    uint32_t rxf[ESP32_I2S_FIFO_WORDS]; int rx_n;
    int tx_on, rx_on;
    uint64_t tx_next, rx_next;     // tick the next word leaves / arrives
    uint32_t slot_phase;           // 0..1 within a word for dual 16-bit
    uint64_t apll_hz;
    uint32_t rx_words_done;
    esp32_i2s_sink_fn sink; void *sink_ctx;
    esp32_i2s_src_fn src; void *src_ctx;
    uint64_t words_sent;
    uint64_t t_first;              // tick TX started (for BCK/WS waveform queries)
};

void     esp32_i2s_init(struct esp32_i2s *s, int port);
void     esp32_i2s_register(void);                    // dev32.c: registers I2S0 and I2S1 as x32 devices
struct esp32_i2s *x32_i2s_model(int port);
void     esp32_i2s_reset(struct esp32_i2s *s);
uint32_t esp32_i2s_read(struct esp32_i2s *s, uint32_t off);
void     esp32_i2s_write(struct esp32_i2s *s, uint32_t off, uint32_t v);
uint64_t esp32_i2s_due(const struct esp32_i2s *s);
void     esp32_i2s_event(struct esp32_i2s *s, uint64_t now);
void     esp32_i2s_set_apll_hz(struct esp32_i2s *s, uint64_t hz);
void     esp32_i2s_set_sink(struct esp32_i2s *s, esp32_i2s_sink_fn fn, void *ctx);
void     esp32_i2s_set_source(struct esp32_i2s *s, esp32_i2s_src_fn fn, void *ctx);
// Ticks per BCK (fixed point 16.16 would lose nothing here: result is exact to 1/65536 tick) and per word for the current registers.
uint64_t esp32_i2s_bck_ticks_fp(const struct esp32_i2s *s, int tx);   // ticks << 16
uint64_t esp32_i2s_word_ticks_fp(const struct esp32_i2s *s, int tx);
int      esp32_i2s_line_level(const struct esp32_i2s *s, int line /* 0 bck, 1 ws */, uint64_t tick);
