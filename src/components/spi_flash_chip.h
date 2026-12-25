// SPI NOR flash chip model behind SPI0 (Winbond/GigaDevice style command set).
// Reference for the ESP8266 side: pvvx/esp8266web info/libs/bios/SpiFlash.c and include/hw/spi_register.h.
#ifndef SPI_FLASH_CHIP_H
#define SPI_FLASH_CHIP_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t sr1;            // BUSY (bit 0) is derived from busy_until; BP0..2 (bits 2..4), SRP0 (bit 7)
    uint8_t sr2;            // QE = bit 1
    bool wel;               // write enable latch
    bool dpd;               // deep power-down
    uint64_t busy_until;    // tick when the running program/erase/status write ends (SR1 bit 0 = WIP until then)
    bool strict_qe;         // quad opcodes fail (bus reads 0xFF) unless QE is set
} flash_chip_t;

#define FLASH_SR2_QE 0x02u

extern bool flash_hold_low;     // level of the HOLD input (IO3, GPIO9), kept up to date by the GPIO block

void flash_chip_reset(flash_chip_t *c, bool qe);

// One chip-select cycle. addr_bits/addr_lanes/dummy are what the SPI master drove between the opcode and the data,
// so a driver that configures the wrong lane count or dummy clocks gets 0xFF back, as on a real board.
// mosi/nmosi = bytes sent after the address; miso/nmiso = bytes to fill.
void flash_chip_xfer(flash_chip_t *c, uint8_t op, uint32_t addr, int addr_bits, int addr_lanes, int dummy,
                     int data_lanes, const uint8_t *mosi, uint32_t nmosi, uint8_t *miso, uint32_t nmiso);

// Fault injection for flasher tests (--flash-bad-sector ADDR[:ignore|:stuck]): the 4 KiB sector holding ADDR
// ignores erase and program commands (`ignore`), or additionally keeps the chip busy (WIP set) for 1 s of
// emulated time after any erase/program that touches it (`stuck`), as a worn-out sector can.
int flash_chip_add_bad_sector(uint32_t addr, bool stuck);
#endif
