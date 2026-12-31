# ESP32fun firmware used as emulator input

`uartdemo.elf` is `examples/uartdemo` of [ot0tot/ESP32fun](https://github.com/ot0tot/ESP32fun)
(commit d21b6e5, built with `python tools/esp32fun.py build --chip esp32 --project examples/uartdemo`,
Espressif GCC 16.2.0). ESP32fun is MIT licensed, Copyright (c) 2026 ESP32fun contributors.
The MIT license text is in `LICENSE-ESP32fun`. It uses ROM `uart_tx_one_char` and `uart_rx_one_char`, so `tests/test_esp32.py` runs it with
`--serial-in` to check the UART0 RX ROM path.
