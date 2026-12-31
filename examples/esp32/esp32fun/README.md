# ESP32fun firmware used as emulator input

`uartdemo.elf`, `i2c_oled.elf` and `spi_oled.elf` are `examples/uartdemo`, `examples/i2c_oled` and `examples/spi_oled` of [ot0tot/ESP32fun](https://github.com/ot0tot/ESP32fun)
(commit d21b6e5, built with `python tools/esp32fun.py build --chip esp32 --project examples/NAME`,
Espressif GCC 16.2.0). ESP32fun is MIT licensed, Copyright (c) 2026 ESP32fun contributors.
The MIT license text is in `LICENSE-ESP32fun`. It uses ROM `uart_tx_one_char` and `uart_rx_one_char`, so `tests/test_esp32.py` runs it with
`--serial-in` to check the UART0 RX ROM path.
The two OLED images need `--oled-i2c 21,22` and `--oled-spi 23,18,26,5` (SCK 18, DC 26, CS 5).


`uart_dma_tx.elf`, `uart_dma_echo.elf` and `uart_dma_rx_ring.elf` (UART1 + UHCI0 DMA) run with `--uart1-in TEXT --uart1-in-ms N` (bytes on the RX pin)
and `--uart1-out FILE` (what UART1 sends).

`hello_flash0x0.bin` is ESP32fun's `examples/hello` as a whole-flash image for `esptool write_flash 0x0` (the app image sits at 0x1000,
padded with 0xFF below it; no second-stage bootloader, no partition table). The ROM loads it itself, so the CPU stays on the 40 MHz
crystal. Serial log from the user's real ESP32 board running this exact file (115200 baud):

    ets Jun  8 2016 00:22:57
    rst:0x1 (POWERON_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)
    configsip: 0, SPIWP:0xee
    clk_drv:0x00,q_drv:0x00,d_drv:0x00,cs0_drv:0x00,hd_drv:0x00,wp_drv:0x00
    mode:DIO, clock div:2
    load:0x3fff0000,len:76
    ho 0 tail 12 room 4
    load:0x40080400,len:680
    entry 0x40080408
    ESP32fun esp32: startup PASS
    hello 0, cycles=000a73a2   hello 1, cycles=026eaddf   hello 2, cycles=04d19d7a   hello 3, cycles=07348d15
    hello 4, cycles=09977cb0   hello 5, cycles=0bfa6c5b   hello 6, cycles=0e5d5c06
