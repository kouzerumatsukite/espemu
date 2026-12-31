// Host interface for the ESP32 peripheral models (DMA, SPI, I2S). The models never touch the CPU core,
// soc.c or E directly: the ESP32 integration layer fills in this struct once and passes it at init.
// Time is the emulator tick (host.tick_hz per second). Peripheral clocks come from apb_to_ticks().
#pragma once
#include <stdint.h>

// Pin-level signals the peripherals drive or sample. The integration layer maps them through the GPIO matrix.
enum esp32_line {
    ESP32_LINE_HSPI_CLK, ESP32_LINE_HSPI_MOSI, ESP32_LINE_HSPI_MISO, ESP32_LINE_HSPI_CS0, ESP32_LINE_HSPI_CS1, ESP32_LINE_HSPI_CS2,
    ESP32_LINE_VSPI_CLK, ESP32_LINE_VSPI_MOSI, ESP32_LINE_VSPI_MISO, ESP32_LINE_VSPI_CS0, ESP32_LINE_VSPI_CS1, ESP32_LINE_VSPI_CS2,
    ESP32_LINE_I2S0_BCK, ESP32_LINE_I2S0_WS, ESP32_LINE_I2S0_DOUT, ESP32_LINE_I2S0_DIN,
    ESP32_LINE_I2S1_BCK, ESP32_LINE_I2S1_WS, ESP32_LINE_I2S1_DOUT, ESP32_LINE_I2S1_DIN,
    ESP32_LINE_COUNT
};

struct esp32_host {
    void *ctx;
    uint64_t tick_hz;                                         // ticks per second (160 MHz in the ESP8266 core, 480 MHz in esp32emu)
    uint32_t (*rd32)(void *ctx, uint32_t addr);               // word read of DRAM/IRAM visible to DMA (addr 4-aligned)
    void     (*wr32)(void *ctx, uint32_t addr, uint32_t v);
    uint64_t (*now)(void *ctx);                               // current tick
    uint64_t (*apb_to_ticks)(void *ctx, uint64_t apb_cycles); // APB cycles -> ticks (follows the clock tree)
    void     (*irq)(void *ctx, int source, int level);        // ETS interrupt source number, level of the (OR-ed) line
    void     (*pin)(void *ctx, int line, int level, uint64_t tick);   // optional: edge on an output line
    int      (*pin_in)(void *ctx, int line);                  // optional: level seen on an input line (-1 unknown)
    int      (*gpio)(void *ctx, int gpio);                    // optional: level of a plain GPIO (display DC/CS)
};

static inline uint64_t esp32_host_ticks(const struct esp32_host *h, uint64_t apb)
{
    return h->apb_to_ticks ? h->apb_to_ticks(h->ctx, apb) : apb * h->tick_hz / 80000000u;   // default 80 MHz APB
}
