// SSD1306 OLED on ordinary ESP32 GPIO pins (bit-banged I2C or SPI, as ESP32fun's i2c_oled / spi_oled drive it).
// The panel model is the ESP8266 emulator's src/components/ssd1306.c; this file only feeds it pin levels from the GPIO
// out hook and gives it the few ESP8266 globals it links against. Reads of the bus use the chip's own drive
// (esp32_gpio_chip_level), so a slave ACK pulled low on SDA never looks like the master driving the bus.
#include "esp32.h"
#include "x32_internal.h"
#include "emu.h"
#include "components/esp32_periph.h"
#include "components/ssd1306.h"
#include "components/gpio.h"
#include "components/hspi.h"
#include <stdlib.h>
#include <string.h>

// ---- what ssd1306.c expects from the ESP8266 side (only the ACK drive and the clock are used here)
uint32_t gpio_out, gpio_en, level_now;
int ext_level[17];
uint64_t hspi_tx_bytes;
int pin_func(int pin) { (void)pin; return 0; }
int gpio_func_of(int pin) { (void)pin; return 0; }
uint64_t now_us(void) { return XE.tick / 480; }

static ssd1306_cfg_t cfg;
static const char *out_path;
static int sda_ext = 1;                                // what the slave drives on SDA (1 = released, external pull-up)

static void set_ext(int pin, int v) { esp32_gpio_set_input(pin, v, XE.cycles); }

static void ack(int low) { sda_ext = !low; set_ext(cfg.sda_pin, sda_ext); }

static void on_pin(int pin, int level, uint64_t cyc)
{
    (void)level;
    if (cfg.bus_mode == SSD_BUS_I2C) {
        if (pin != cfg.sda_pin && pin != cfg.scl_pin) return;
        soc_i2c_feed(esp32_gpio_chip_level(cfg.sda_pin, cyc), esp32_gpio_chip_level(cfg.scl_pin, cyc));
    } else if (pin == cfg.sck_pin || pin == cfg.mosi_pin || pin == cfg.cs_pin || pin == cfg.dc_pin) {
        soc_bitbang_spi_step();
    }
}

int x32_oled_option(const char *name, const char *val)
{
    int a, b, c, d;
    if (!strcmp(name, "--oled-i2c")) {                  // SDA,SCL[,ADDR]
        a = b = -1; c = 0x3C;
        if (sscanf(val, "%d,%d,%i", &a, &b, &c) < 2) return 0;
        cfg.enabled = true; cfg.bus_mode = SSD_BUS_I2C; cfg.sda_pin = a; cfg.scl_pin = b; cfg.addr = (uint8_t)c;
        return 1;
    }
    if (!strcmp(name, "--oled-spi")) {                  // MOSI,SCK,DC[,CS]
        a = b = c = -1; d = -1;
        if (sscanf(val, "%d,%d,%d,%d", &a, &b, &c, &d) < 3) return 0;
        cfg.enabled = true; cfg.bus_mode = SSD_BUS_BITBANG_SPI; cfg.mosi_pin = a; cfg.sck_pin = b; cfg.dc_pin = c; cfg.cs_pin = d;
        return 1;
    }
    if (!strcmp(name, "--oled-size")) { sscanf(val, "%dx%d", &cfg.w, &cfg.h); return 1; }
    if (!strcmp(name, "--oled-controller")) {
        cfg.controller = !strcmp(val, "sh1106") ? SSD_CTRL_SH1106 : !strcmp(val, "ssd1309") ? SSD_CTRL_SSD1309 : SSD_CTRL_SSD1306;
        return 1;
    }
    if (!strcmp(name, "--oled-out")) { out_path = val; return 1; }
    return 0;
}

void x32_oled_attach(void)
{
    if (!cfg.enabled) return;
    if (!cfg.w) cfg.w = 128;
    if (!cfg.h) cfg.h = 64;
    cfg.color_mode = SSD_COLOR_WHITE;
    soc_ssd1306_config_ex(&cfg);
    soc_ssd1306_clear();
    sda_ext = 1;
    if (cfg.bus_mode == SSD_BUS_I2C) { set_ext(cfg.sda_pin, 1); set_ext(cfg.scl_pin, 1); }   // external pull-ups
    ssd1306_ack_hook = ack;
    esp32_gpio_set_out_hook(on_pin);
}

void x32_oled_finish(void)
{
    if (!cfg.enabled) return;
    if (out_path && !soc_ssd1306_save_png(out_path)) fprintf(stderr, "esp32emu: cannot write %s\n", out_path);
}
