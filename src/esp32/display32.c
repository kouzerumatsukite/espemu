// SPI TFT on the ESP32 runner: the ESP8266 emulator's tft_spi component fed from SPI2/SPI3 bytes.
// tft_spi.c wants the ESP8266 global E (only E.tick for the backlight) and pin_level(); both are provided here.
#include "esp32.h"
#include "x32_internal.h"
#include "emu.h"
#include "components/esp32_spi.h"
#include "components/tft_spi.h"
#include <stdlib.h>
#include <string.h>

emu_t E;                                             // only E.tick is used by tft_spi.c
#include "components/esp32_periph.h"
static int gpio_level(int pin) { return pin < 0 ? 1 : esp32_gpio_pin_level(pin, XE.cycles); }
int pin_level(int pin) { return gpio_level(pin); }

static int dc_pin = 2, cs_pin = -1;
static const char *out_path;

static uint32_t tft_slave(void *ctx, int phase, uint32_t out, int width, uint64_t tick)
{
    (void)ctx; (void)width;
    // Command and address phases are not used by displays; data bytes only, gated by CS and split into command / data by DC.
    if (phase == 2 && (cs_pin < 0 || gpio_level(cs_pin) == 0)) {
        E.tick = tick / 3;                           // 480 MHz ticks -> 160 MHz
        tft_spi_feed_byte((uint8_t)out, gpio_level(dc_pin));
    }
    return 0xFF;
}

int x32_display_option(const char *name, const char *val, st7735_cfg_t *cfg, int *bus)
{
    if (!strcmp(name, "--tft-spi")) { *bus = !strcmp(val, "hspi") ? 2 : 3; cfg->enabled = true; return 1; }
    if (!strcmp(name, "--tft-controller")) {
        cfg->controller = !strcmp(val, "st7796") ? TFT_CTRL_ST7796 : !strcmp(val, "gc9a01") ? TFT_CTRL_GC9A01 : !strcmp(val, "ili9488") ? TFT_CTRL_ILI9488 :
                          !strcmp(val, "ili9341") ? TFT_CTRL_ILI9341 : !strcmp(val, "st7789") ? TFT_CTRL_ST7789 : TFT_CTRL_ST7735;
        return 1;
    }
    if (!strcmp(name, "--tft-size")) { sscanf(val, "%dx%d", &cfg->w, &cfg->h); return 1; }
    if (!strcmp(name, "--tft-dc")) { cfg->dc_pin = dc_pin = atoi(val); return 1; }
    if (!strcmp(name, "--tft-cs")) { cfg->cs_pin = cs_pin = atoi(val); return 1; }
    if (!strcmp(name, "--tft-offset")) { sscanf(val, "%d,%d", &cfg->x_off, &cfg->y_off); cfg->window_fixed = true; return 1; }
    if (!strcmp(name, "--tft-out")) { out_path = val; return 1; }
    return 0;
}

void x32_display_attach(st7735_cfg_t *cfg, int bus)
{
    if (!cfg->enabled) return;
    cfg->bus_mode = ST_BUS_HSPI; cfg->bl_pin = -1;
    soc_st7735_config_ex(cfg);
    soc_st7735_clear();
    esp32_spi_set_slave(x32_spi_model(bus), tft_slave, NULL);
}

void x32_display_finish(void)
{
    if (out_path && soc_st7735_is_enabled() && !soc_st7735_save_png(out_path)) fprintf(stderr, "esp32emu: cannot write %s\n", out_path);
}
