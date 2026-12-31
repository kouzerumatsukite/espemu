// Bit-banged / I2C / SPI SSD1306 OLED model and the bus decoders feeding it.
#pragma once
#include <stdint.h>

void soc_i2c_feed(int sda, int scl);
void soc_i2c_step(void);
void soc_bitbang_spi_step(void);
void ssd1306_spi_byte(uint8_t b, int dc);
int  soc_fdual_ssd_map(void);
extern void (*ssd1306_ack_hook)(int low);   // optional: replaces the ESP8266 ext_level[] ACK drive
