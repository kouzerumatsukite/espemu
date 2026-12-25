# Minespclone Example Firmware (`nonos8266`)

Prebuilt [Minespclone](https://github.com/Kouzerumatsukite/Minespclone) V64ae firmware (Minespclone commit a6dcb37, `MAIN_MHZ=160 FLASH_MHZ=40`) (`nonos8266` SDK target) ready to boot in `esp8266-emulator` with zero extra setup.

## Default Wiring & Controls
- **ST7735 128×128 TFT**: HSPI (`DC=GPIO5`, `CS=GPIO4`, `MOSI=GPIO13`, `SCK=GPIO14`)
- **SSD1306 128×64 OLED**: I2C (`SDA=GPIO2`, `SCL=GPIO12`, `0x3C`)
- **Serial Remote**: Minespclone `$K` / `$L` / `$A` / `$B` keyboard & pointer-lock mouse protocol

## Launch
- **Local Web UI**: Click **Load Example: Minespclone** in the header or Board drop area (`python3 gui/server.py`).
- **Native SDL2 GUI**:
  ```bash
  ./build/esp8266emu-gui --flash examples/minespclone/minespclone_nonos.bin --flash-size 4194304 --st7735-size 128x128 --st7735-dc 5 --st7735-cs 4 --tft-offset 2,31 --st7735-rot 2 --ssd1306-sda 2 --ssd1306-scl 12 --gui --speed 1 --quiet
  ```


> Boots with the default strict non-32-bit checks (no `--lax-non32` needed). The earlier V64p build of this example halted ~100 ms into boot with `unhandled exception cause 3 at epc1 40214099, excvaddr 4026aaaa`: a newlib `memcpy` tail (`l8ui`) reading a flash address, which real silicon also faults on without a handler. That build was replaced; Minespclone's Arduino build (which installs the core's handler) also boots strict.
