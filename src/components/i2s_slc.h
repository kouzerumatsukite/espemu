// ESP8266 I2S (0x60000E00) and SLC DMA (0x60000B00) peripherals.
#pragma once
#include <stdint.h>
#include <stdio.h>

#define SLC_OFF  0xB00u     // offsets inside the 0x60000000 peripheral window
#define SLC_END  0xC00u
#define I2S_OFF  0xE00u
#define I2S_END  0xF00u

typedef struct {
    uint64_t tx_words, rx_words;        // words clocked out / in on the I2S bus
    uint64_t tx_underruns, rx_overruns; // TX FIFO empty at a word slot / RX FIFO full on arrival
    uint64_t rxlink_desc, txlink_desc;  // SLC descriptors completed (RX link feeds I2S TX, TX link drains I2S RX)
} i2s_stats_t;

extern i2s_stats_t I2S_STATS;
// Optional taps for tests and hosts. The sink sees every word the I2S transmitter shifts out (a 16-bit stereo word holds
// both channels, left in the low half); the source supplies each word the receiver shifts in (default: 0).
extern void (*i2s_tx_sink)(uint32_t word, uint64_t tick);
extern uint32_t (*i2s_rx_source)(void);

void i2s_slc_reset(void);
int  i2s_slc_read(uint32_t off, uint32_t *v);     // 1 when off belongs to the SLC or I2S block
int  i2s_slc_write(uint32_t off, uint32_t v);
uint64_t i2s_slc_due(void);                        // next tick at which i2s_slc_event must run (UINT64_MAX: idle)
void i2s_slc_event(uint64_t now);
uint32_t i2s_word_ticks(void);                     // CPU ticks per 32-bit word at the current I2SCONF divider settings
int  i2s_pin_level(int pin, int func);             // 0/1 when IOMUX routes I2S TX to pin (15=BCK, 2=WS, 3=DATA), else -1
void i2s_iomux_changed(void);                      // switch between half-BCK pin schedule and word schedule when IOMUX changes

// CLI: raw little-endian 32-bit words, written for every transmitted word / read for every received one (then zeros).
int  i2s_open_out_file(const char *path);
int  i2s_open_in_file(const char *path);
void i2s_close_files(void);
