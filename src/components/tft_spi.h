#ifndef TFT_SPI_H
#define TFT_SPI_H

#include <stdbool.h>
#include <stdint.h>

// Dedicated MIPI DBI Type C SPI TFT component: ST7735 / ST7789 / ILI9341 / ILI9488 / GC9A01 / ST7796
#define TFT_MAX_W 480
#define TFT_MAX_H 480

enum {
    TFT_CTRL_ST7735  = 0,
    TFT_CTRL_ST7789  = 1,
    TFT_CTRL_ILI9341 = 2,
    TFT_CTRL_ILI9488 = 3,
    TFT_CTRL_GC9A01  = 4,
    TFT_CTRL_ST7796  = 5,
};

enum {
    TFT_FLIP_NONE = 0,
    TFT_FLIP_X    = 1,   // glass mirrored left/right
    TFT_FLIP_Y    = 2,   // glass mirrored top/bottom
    TFT_FLIP_XY   = 3,
};

#define TFT_BL_HOLD_MS 20
#define TFT_GRAM_SEED_DEFAULT 0x7F7135u  // power-on noise of the default "unit" (--tft-gram-seed)   // backlight counts as lit if driven active within this window (PWM)

// Bus integration hooks called from soc.c (HSPI and bit-banged SPI)
bool     tft_spi_hspi_active(uint32_t gpio_out, int *dc_out);
void     tft_spi_feed_byte(uint8_t b, int dc);
void     tft_spi_bitbang_step(int (*pin_level_fn)(int), uint64_t *tx_bytes);
uint64_t tft_spi_pixel_count(void);

// Full-GRAM model helpers (tests, GUI)
void     tft_spi_native_gram(int ctrl, int *gw, int *gh);   // controller frame-memory size
void     tft_spi_gram_size(int *gw, int *gh);               // effective size (covers the glass)
uint16_t tft_spi_gram_read(int col, int row);               // RGB565 as stored (after MADCTL BGR)
void     tft_spi_map_address(int x, int y, int *pc, int *pr);
int      tft_spi_scroll_line(int line);
bool     tft_spi_backlight_lit(void);
uint16_t tft_spi_power_on_pixel(uint32_t seed, int col, int row);

#endif // TFT_SPI_H
