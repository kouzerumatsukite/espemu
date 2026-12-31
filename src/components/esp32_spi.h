// ESP32 general-purpose SPI master (SPI2 = HSPI @ 0x3FF64000, SPI3 = VSPI @ 0x3FF65000) with DMA.
// Register layout follows ESP-IDF soc/spi_reg.h / TRM ch. 7. SPI0/SPI1 (flash) belong to the cache model.
// Timing: every SPI clock = (CLKDIV_PRE+1)*(CLKCNT_N+1) APB cycles (1 with CLK_EQU_SYSCLK); a transfer is
// CS setup + command + address + dummy + data phases + CS hold, plus ESP32_SPI_START_APB of fixed latency.
#pragma once
#include <stdint.h>
#include "esp32_dma.h"
#include "dev32.h"

#define ESP32_SPI_HSPI_BASE 0x3FF64000u
#define ESP32_SPI_VSPI_BASE 0x3FF65000u
#define ESP32_SPI_HSPI_IRQ  22   // ETS_SPI2_DMA_INTR_SOURCE (DMA enabled); plain SPI2 is 20
#define ESP32_SPI_VSPI_IRQ  23
void     esp32_spi_register(void);                    // dev32.c: registers SPI2 and SPI3 as x32 devices
struct esp32_spi *x32_spi_model(int bus);
uint64_t x32_spi_bytes(int n);                        // MOSI bytes of VSPI (n = 1) or HSPI (n = 0) since reset
// Tunable, not yet verified on a chip: APB cycles from SPI_USR write to the first clock edge, and DMA start latency.
#define ESP32_SPI_START_APB     6
#define ESP32_SPI_DMA_START_APB 24

// Per-byte slave sink. phase: 0 command, 1 address, 2 data out (MOSI), 3 data in (MISO, return value). tick = bit-0 start.
typedef uint32_t (*esp32_spi_slave_fn)(void *ctx, int phase, uint32_t out, int width, uint64_t tick);

struct esp32_spi {
    int bus;                      // 2 = HSPI, 3 = VSPI
    uint32_t base;
    uint32_t r[0x200 / 4];        // register file (word index = offset/4)
    uint64_t busy_until;          // 0: idle
    uint64_t t_start, bit_ticks, cs_from, cs_to, data_from;
    uint32_t nbits_total;
    uint64_t tx_bytes_total;      // MOSI bytes shifted out since reset
    uint8_t  txlog[1024]; uint32_t txlog_n;   // MOSI bytes of the running/last transfer (waveform queries)
    struct esp32_dma_ch out, in;
    uint32_t out_total_eof_pending;
    esp32_spi_slave_fn slave; void *slave_ctx;
};

void     esp32_spi_init(struct esp32_spi *s, int bus);
void     esp32_spi_reset(struct esp32_spi *s);
uint32_t esp32_spi_read(struct esp32_spi *s, uint32_t off);
void     esp32_spi_write(struct esp32_spi *s, uint32_t off, uint32_t v);
uint64_t esp32_spi_due(const struct esp32_spi *s);     // tick of the next event, UINT64_MAX when idle
void     esp32_spi_event(struct esp32_spi *s, uint64_t now);
void     esp32_spi_set_slave(struct esp32_spi *s, esp32_spi_slave_fn fn, void *ctx);
// Level of CLK / CS0 / MOSI at `tick` for the logic analyzer; -1 when not known (MOSI beyond the 1 KiB log).
int      esp32_spi_line_level(const struct esp32_spi *s, int line /* 0 clk, 1 cs0, 2 mosi */, uint64_t tick);
// Duration in APB cycles of a transfer with the current registers (for tests and profiling).
uint64_t esp32_spi_transfer_apb(const struct esp32_spi *s);
