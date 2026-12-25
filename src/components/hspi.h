// HSPI master (SPI1, window 0x60000100) driving the SPI TFT / OLED components.
#pragma once
#include <stdint.h>

#define SPI1 (0x100 / 4)                     // word index of SPI1 in peri[]

extern uint64_t hspi_tx_bytes;               // bytes shifted out by HSPI and the bit-bang SPI step

void     hspi_reset(void);
uint32_t hspi_clock_write(uint32_t v);   // value kept for a write to HSPI CLOCK (first write after reset is lost, inferred)
uint32_t hspi_read_cmd(uint32_t backing);    // SPI1 CMD as read: SPI_USR while the transfer is clocking
// Four-line writes (USER bit 13) on the pins: level of a pin that is on its HSPI function, -1 if HSPI says nothing about it.
int      hspi_pin_level(int pin);
void     hspi_pin_released(int pin);          // IO_MUX just took this pin away from HSPI
int      hspi_held_level(int pin);            // charge left on a pin that was just let go, -1 if none
uint64_t hspi_due(void);                     // end of the running transfer (UINT64_MAX: idle)
void     hspi_event(uint64_t now);
