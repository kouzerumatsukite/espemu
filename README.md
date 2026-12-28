## Extended Edition: Displays, Audio, Logic Analyzer, Native SDL2 GUI & Web UI Parity

### Thank You

A heartfelt thank you to **[digitake](https://github.com/digitake)** for creating `esp8266-emulator`. Having an accurate, fast, scriptable ESP8266 emulator has massively accelerated firmware development and debugging—making it possible to iterate on graphics, input, audio, and GPIO timing right from the desktop without having to constantly wire, flash, or touch the physical board.

---

### Feature Showcase

#### Second example: ILI9341 parallax scroller

[`examples/tft_scroller/`](examples/tft_scroller/README.md) boots [tft_multi_layer_scroller](https://github.com/Kouzerumatsukite/tft_multi_layer_scroller) on a virtual ILI9341 320x240 (`--tft-controller ili9341`).

![ILI9341 scroller in the SDL2 GUI](docs/images/showcase/tft-scroller-ili9341.png)

#### Displays (Featuring [Minespclone](https://github.com/Kouzerumatsukite/Minespclone))

| ST7735 128×128 TFT (Real `nonos8266` Capture) | SSD1306 128×64 OLED (Real `nonos8266` 4-Bit Greyscale Capture) |
| :---: | :---: |
| ![ST7735 128x128 TFT running Minespclone](docs/images/st7735-tft.png) | ![SSD1306 128x64 OLED running Minespclone 4-bit greyscale](docs/images/ssd1306-oled.png) |

#### 80 MHz Logic Analyzer / Signals

![80 MHz Logic Analyzer](docs/images/showcase/signals-record.png)

#### Native SDL2 GUI & 9-Tab Debugger

![Native SDL2 GUI and 9-Tab Debugger](docs/images/showcase/sdl-debugger.png)

#### Upgraded Local Web UI

![Local Web UI with Displays, Audio, Controls, and Logic Analyzer](docs/images/showcase/web-ui-v64p.png)

---

### Screenshot Showcase

Captured from this fork while building and checking each change (full history in [`CHANGELOG.md`](CHANGELOG.md)).

| Web UI (Minespclone V64p) | Native SDL2 GUI (Minespclone V64p) |
| :---: | :---: |
| ![Web UI](docs/images/showcase/web-ui-v64p.png) | ![SDL2 GUI](docs/images/showcase/sdl-gui-menu.png) |

| Web UI: Profilers (CPU + iCache + `.map` Symbols) & Breakpoints | Web UI: Live 5-Tab Debugger (Disasm & Registers) |
| :---: | :---: |
| ![Web UI Profilers and Breakpoints](docs/images/showcase/web-profilers-debugger.png) | ![Web UI Live Debugger Disasm](docs/images/showcase/web-debugger-disasm.png) |

| Signals: Live | Signals: Record |
| :---: | :---: |
| ![Signals Live](docs/images/showcase/signals-live.png) | ![Signals Record](docs/images/showcase/signals-record.png) |

| WASM build in the browser | SDL2 debugger (Dis tab) |
| :---: | :---: |
| ![WASM Minespclone](docs/images/showcase/wasm-minespclone.png) | ![SDL2 debugger](docs/images/showcase/sdl-debugger.png) |

| ST7735 colours before (RGB) | ST7735 colours after (BGR default) |
| :---: | :---: |
| ![Before](docs/images/showcase/before-patch-tft-colors.png) | ![After](docs/images/showcase/esp32-patch-tft-fixed.png) |

Minespclone still boots to the same menu after each peripheral model landed:

| HSPI master | I2S + SLC DMA | UART |
| :---: | :---: | :---: |
| ![HSPI](docs/images/showcase/hspi-minespclone.png) | ![I2S/SLC](docs/images/showcase/i2s-slc-minespclone.png) | ![UART](docs/images/showcase/uart-minespclone.png) |

---

### What's Added on Top of Upstream

- **More displays**
  - TFT controllers `ST7735`, `ST7789`, `ILI9341`, `ILI9488`, `GC9A01` and `ST7796` (pick with `--tft-controller`, up to 480×480) with each controller's full frame memory: `MADCTL` MV/MX/MY across the whole GRAM, `--tft-offset X,Y` for the glass position, vertical scroll, RAMWRC, 12-bit colour, sleep / idle / partial modes, `--tft-flip` for mirrored glass, `--tft-bl` for a backlight pin and per-unit power-on noise (`--tft-gram-init`, `--tft-gram-seed`); OLED controllers `SSD1306`, `SH1106` and `SSD1309` (`--ssd1306-controller`).
- **Optional SPI-accurate cache refills**
  - `--icache-spi` routes 32-byte iCache and PROGMEM refills through the SPI0 flash chip model (live mode, lanes and dummy clocks, so strict QE and deep power-down apply). With GPIO6-11 monitored, SPI0 CLK/IO0-3/CS# waveforms appear in `--vcd` / `--gpio-csv` / `--gpio-raw` (large files). On by default; `--no-icache-spi` falls back to the fixed miss stall.
- **Hardware-measured accuracy**
  - Bare-metal test firmware in `examples/hwtest` (GPIO, UART, HSPI, sigma-delta, I2S, timers, iCache) was run on a real board and the emulator tuned to match: HSPI timing, unsigned sigma-delta target at the 52 MHz clock, FIFO-style iCache replacement, a CPU/APB clock tree with the real 52 MHz reset clock (`--reset-clock 80` for images that expect it preset), and `--flash-mhz` to override the image header's flash clock.
  - `--strict-non32` behaviour is the default: 8/16-bit IRAM/flash access raises `LoadStoreError` (`--lax-non32` opts out), and iCache refills use the SPI0 flash model by default (`--no-icache-spi` opts out).
- **VKZ waveform compression and Logic Analyzer page**
  - `--gpio-vkz` exports compressed VKZ1/VKZ2 captures (chunked, with VKZ to VCD conversion, Saleae CSV import and a web converter). The Web UI has a separate logic analyzer page (VKZ/VCD/CSV/RAW, zoom, cursors, UART/SPI/I2C decoders) reachable from Signals.
- **Web flasher**
  - Compressed flashing, baud picker and a selectable serial-monitor baud (including 74880). The default **xz** mode loads a small LZMA stub (`tools/xzstub`) instead of esptool's zlib stub: the page compresses with `gui/lzma_enc.js`, the chip decodes into flash, skips sectors that already hold the data, uses 64 KB block erases and returns a CRC-32 that the page checks. zlib (esptool stub, also the ESP32 ROM path) and uncompressed modes remain in the Compression menu. **Skip bad sectors** keeps flashing past sectors that time out or fail read-back, **Avoid** leaves chosen sectors alone, and the experimental **Relocate avoided data** (also `node tools/relocate.mjs`) moves const data from those sectors to free ones and re-points the 32-bit pointers to it; code in a bad sector is attempted too (function moves with PC-relative fix-ups, `--elf` gives exact function bounds) but is all-or-nothing and usually falls back to the data-only move, because L32R only reaches backwards. **Shift image around avoided sectors** (ESP8266, experimental) boots the image in the built-in WASM emulator (`gui/shift_trace.js`, `wasm_trace_*` exports) to learn which bytes are code and which pointers the firmware loads, then leaves the avoided sectors empty and moves everything behind them up in 16 KiB steps (`FlashRelocate.shift`, also `node tools/relocate.mjs IN OUT --bad 0x14000 --shift --auto`); pointers and PC-relative instructions are fixed. Needs the emulator files next to the page.
- **Virtual GPIO expanders**
  - 74HC595 shift registers (1–4 chained, bit-bang or HSPI, optional OE) and PCF8574/PCF8574A I²C expanders, with CLI flags, a Web UI card and an SDL menu / `Board` tab view. See [`docs/USER-MANUAL.md`](docs/USER-MANUAL.md).
- **CLI GPIO export, profiling, and live debugging**
  - `--vcd FILE`, `--gpio-csv`, `--gpio-raw` (bit-packed, single file; includes 74HC595/PCF8574 channels when enabled), `--gpio-rate` and `--gpio-pins` stream pin activity for PulseView/GTKWave. CPU (`prof cpu 1`) and Flash iCache call-stack (`prof icache 1`) profilers fill both the SDL `Prf` tab and the Web UI **Profilers** card; `dbg ...` and `symmap`/`symbatch` drive live breakpoints, stepping, and symbol resolution over stdin/HTTP/WASM, and `watch pins|serial|buzz|net|dbg` keeps telemetry off unless a view needs it. See [`docs/USER-MANUAL.md`](docs/USER-MANUAL.md).
- **Experimental WASM JIT**
  - An optional Xtensa to WebAssembly JIT for the browser build (Off, Safe, Fast Flash, Superblock modes in the Web UI); measurements in [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md).
- **Display Emulation (`ST7735` & `SSD1306`)**
  - **ST7735 160×128 RGB565 TFT** supporting hardware HSPI, `SPI_FWRITE_DUAL`, and bit-banged SPI, with live rendering and PNG screenshot export.
  - **SSD1306 128×64 Monochrome / Yellow-Blue OLED** supporting I2C, hardware HSPI, and bit-banged SPI, with live rendering and PNG screenshot export.
- **Audio & Physical Controls**
  - **Active & Passive Buzzers** (up to 4 channels) driven by GPIO/PWM frequencies with real-time audio synthesis in both the native SDL2 GUI and the Local Web UI (Web Audio API).
  - **Virtual Pushbuttons** (up to 8 momentary/toggle buttons) wired to configurable GPIOs.
- **Serial Keyboard & Mouse Capture**
  - Direct keyboard forwarding and pointer-lock mouse capture (`$K`, `$L`, `$A`, `$B` serial protocol used by Minespclone) in both the SDL2 GUI and Local Web UI.
- **80 MHz Logic Analyzer (Signals view)**
  - **Channels**: the recorder captures all GPIO0..16 edges, so the web **Signals** view is not limited to 8 channels. The native SDL2 `LA` tab and its VCD/CSV/RAW exports still map 8 labelled channels (`LA_CHANNELS`).
  - **Capture Rate**: `80 MHz` base clock with 14 power-of-2 dividers (`/1` down to `/8192`).
  - **Interactive Navigation**: Toolbar and mouse-wheel zoom (`2 µs`–`500 ms` window), click-and-drag mouse panning, and hover pulse-width measurement.
  - **Flexible Triggering**: Select any GPIO channel with Rising or Falling edge trigger, and slide the trigger alignment freely from **0% to 100%** across the viewport.
  - **Channel Customization**: 12-color per-channel palette picker, hide/show toggles (with `Ch` restore menu), and VCD-safe custom channel labels.
  - **Web UI**: the recorder is the **Record** mode of the single **Signals** card (next to **Live**, the scrolling edge view). Pins are shown or hidden only with the GPIO chips above the canvas, so a hidden pin takes no row; right-click a chip to rename or recolor it. Web exports cover the shown pins (RAW 8-bit: the first 8 shown).
  - **Live Rolling Capture**: One-click `Clr` buffer reset and configurable `Cap` eviction by rolling duration or edge count so live monitoring never fills memory.
  - **Exports**: Save captures as **VCD**, **CSV (with timestamps)**, **CSV (no timestamps)**, or **RAW 8-bit** binary.
- **Native SDL2 GUI & 9-Tab Debugger (`src/gui_sdl.c`)**
  - Live dual-display viewport alongside a 9-tab debugger: `Dis` (Disassembly), `Stk` (Stack), `Mem` (Memory), `Reg` (Registers), `Map` (Memory Map), `Prf` (Profiler), `LA` (Logic Analyzer), `Board` (interactive ESP-12F GPIO0..16 drive grid, 6-stage boot timeline, virtual Wi-Fi/Network stats), and `Ser` (128-line scrollable UART0 console with TX line input).
- **Local & WASM Web UI Parity (`gui/server.py`, `gui/index.html`, `gui/wasm_worker.js`)**
  - Full browser-based access to live ST7735 & SSD1306 canvases (hash-deduplicated RGB565 frames over SSE + Save PNG), Web Audio buzzers, pushbuttons, Serial KB & Pointer-Lock Mouse capture, Signals (Live edges or 80 MHz Record mode), **Profilers** (CPU Hotspots + Flash iCache Call-Stack miss histograms with 24-bucket timeline and `.map`/`nm`/`.elf` symbol importer), and a **5-Tab Debugger** (`Disasm`, `Regs`, `Stack`, `Memory` click-to-poke editor, `Breakpoints`, plus `Pause`/`Step`/`+10`/`+100` — gated behind `watch dbg` with zero overhead when collapsed).
- **Deterministic flash power-cut tests (ESP8266)**
  - Arm a one-shot cut from the web Board card or CLI `--power-cut N:BYTES`. Freeze a partial NOR program/erase, discard RAM and RTC, and reboot with the same flash. Use `--power-cut-stop --flash-out cut.flash` to preserve the exact image before recovery. See the [power-cut guide](docs/USER-MANUAL.md#deterministic-power-cut-tests-esp8266). This is a byte-prefix fault model, not analog brownout timing.
  - The native CLI and the web/WASM runner time ROM flash calls from the HWTEST18-21 measurements by default (erase time follows the programmed data left in the flash). Switch it off with `--flash-latency off`. See the [profile scope](docs/USER-MANUAL.md#measured-rom-flash-latency-esp8266).
- **Flash Instruction Cache**
  - Cache misses stall the CPU for one SPI line read at the image's flash mode and speed, `Cache_Read_Disable` really unmaps flash (code that should be `IRAM_ATTR` crashes like on the chip), and the IRAM blocks given to the cache hold its lines. Details in [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md#peripherals-and-time); `--icache off` restores ideal flash timing.
  - RTC block: a real ~150 kHz RTC counter with `SLP_VAL` match interrupt, and deep sleep that survives only RTC memory/registers and wakes on the RTC timer (`--gpio16-rst off` for boards without the GPIO16-RST wire). `make test` covers it in `tests/rtc.c`.
- **Peripheral models**
  - **HSPI** full master (MISO, duplex, addr/dummy phases, dual/quad, clock timing); **SPI0 flash chip** (QIO/QOUT/DIO/DOUT, status/QE/WEL, USR path); **sigma-delta** modulator; **I2S + SLC DMA** (`--i2s-out` / `--i2s-in`); **UART** with TX/RX FIFOs, frame timing, errors, loopback, flow control and autobaud; ROM `_UserExceptionVector` for bare-metal interrupts.
- **Web flasher (`gui/flasher.html`)**
  - Browser flasher page (also needs `lzma_enc.js` and `xz_stub.js` next to it) with "Load ROM from emulator", which offers the currently booted image (from the local server, or from IndexedDB in the static WASM/Pages build).
- **Code layout**
  - `src/soc.c` keeps only the memory map, dispatch, scheduler and reset; each peripheral lives in `src/components/`. Run `make test` for the unit tests and `make check` for the full suite.
- **New command-line options**
  - `--icache`, `--flash-qe`, `--gpio16-rst`, `--i2s-out` / `--i2s-in`, `--ssd1306-*` and `--st7735-*` (pins, size, rotation, PNG/PPM output); run the emulator with `--help` for the full list.
- **WASM, ESP32 and virtual modules**
  - Browser build deployed to GitHub Pages, ESP32 support through `esp-emu`, modular SPI TFT code, and a BGR default for ST7735. See [`CHANGELOG.md`](CHANGELOG.md).
- **Contributor & Agent Guide (`AGENTS.md`)**
  - Added [`AGENTS.md`](AGENTS.md) documenting architecture, build/test commands, threading/synchronization invariants, and coding conventions for future contributors and AI coding agents.

---

### Building for Different Platforms

#### Linux (Debian / Ubuntu)

```bash
# 1. Core CLI & Local Web UI backend (no SDL2 required)
make

# 2. Native SDL2 GUI (requires libsdl2-dev)
sudo apt-get install libsdl2-dev
make gui
```

#### macOS (Homebrew)

```bash
# 1. Core CLI & Local Web UI backend
make

# 2. Native SDL2 GUI
brew install sdl2
make gui
```

#### Windows (MSYS2 MinGW64)

Install [MSYS2](https://www.msys2.org/) and open the **MSYS2 MinGW 64-bit** shell:

```bash
pacman -S --needed mingw-w64-x86_64-gcc mingw-w64-x86_64-make mingw-w64-x86_64-SDL2
```

Then build from Command Prompt / PowerShell using the included helper script:

```bat
build-win.bat
```

Or directly inside MSYS2 MinGW64:

```bash
make        # produces build/esp8266emu.exe
make gui    # produces build/esp8266emu-gui.exe
```

---

### Using the New Features

#### 1. Native SDL2 GUI

Launch the native desktop window directly with **no arguments** (double-click `build\esp8266emu-gui.exe` on Windows or run `./build/esp8266emu-gui`), then load a `.bin` / `.elf` via **Browse Firmware...**, **Enter Flash Path...** (`Ctrl+V` paste supported), `File > Open` (`Ctrl+O`), or drag-and-drop — or pass a firmware on the command line:

```bash
./build/esp8266emu-gui --flash firmware.bin --gui
```

- **Debugger Tabs**: Switch between `Dis`, `Stk`, `Mem`, `Reg`, `Map`, `Prf`, `LA`, `Board`, and `Ser` from the side panel.
- **Logic Analyzer (`LA` tab, 8 mapped channels)**:
  - Pick the capture clock divider (`80MHz` `/1` .. `/8192`) and optional rolling `Cap` (duration or edge limit).
  - Click **Rec** to start capturing, **Trig** to arm a Rise/Fall edge trigger on a chosen GPIO, and drag the **0%–100%** alignment slider to position the trigger line anywhere in the window.
  - Scroll the mouse wheel over the waveform to zoom (`2 µs`–`500 ms`), drag horizontally to pan, and click a channel badge to change its color, relabel it, or hide it.
  - Use **Export** to save `VCD`, `CSV (+ts)`, `CSV (no-ts)`, or `RAW 8-bit` files.
- **Board & Serial (`Board` / `Ser` tabs)**: Toggle external GPIO0..16 input states directly on the ESP-12F pinout, monitor the 6-stage boot timeline and Wi-Fi status, or send UART0 RX lines from the `Ser` tab.
- **KB & Mouse Capture**: Toggle Serial KB / Mouse capture to forward keystrokes and relative mouse motion directly to UART0 for interactive firmware such as Minespclone.

#### Native ESP32 profiling (headless)

The browser uses Espressif's `esp-emu` WASM backend for ESP32-family chips. On
desktop, install the matching [esp-emu v1.6.0 native binary](https://github.com/espressif/esp-emulator/releases/tag/v1.6.0)
and run the same firmware without QEMU:

```bash
python3 scripts/profile_esp32.py firmware.merged.bin --chip esp32 --seconds 15 --out build/profile32
# With a matching app ELF, capture a task/PC trace for Perfetto:
python3 scripts/profile_esp32.py firmware.merged.bin --elf app.elf --out build/profile32-trace
# Independent firmware variants, tested in parallel:
python3 scripts/profile_esp32.py a.bin b.bin --jobs 2 --out build/profile32-sweep
```

Pass `--emu /path/to/esp-emu` if it is not on PATH. Each run saves its
UART log, optional I²S WAV (`--no-audio` disables it), report JSON, and
`trace.json` when a matching ELF is supplied. A CSV summarizes all runs.
The optional DSP percentages are firmware-reported ESP32Synth telemetry,
not calibrated hardware utilization. The duration is host wall time; the
captured audio duration can be shorter. This is an independent native
backend, not a new LX6 interpreter or a change to the ESP8266 timing model.
No firmware is flashed to a physical board.

#### Classic ESP32 cycle profiling (`build/esp32emu`)

For cycle counts, `make esp32` builds this repository's own classic ESP32
(LX6) interpreter with a cycle cost model and a cycle profiler. It runs
bare-metal firmware such as Minespclone `nosdk32` (not ESP-IDF/FreeRTOS apps
yet) and reports cycles per function, per address and per call stack:

```bash
build/esp32emu --ms 3000 --cpenable --prof prof.txt --prof-folded stacks.txt firmware.elf
```

The cost table is inferred until the HWTEST23 timing image
(`examples/esp32/hwtest_cycles`) has run on a board. See `docs/ESP32.md`.

#### 2. Local Web UI

Start the local web dashboard on Linux, macOS, or Windows (auto-detects `build/esp8266emu` or `build\esp8266emu.exe`, using Python 3 standard library):

```bash
python3 gui/server.py --bin firmware.bin
# or launch empty and drag-and-drop a .bin onto the browser page:
python3 gui/server.py
```

Open the printed `http://127.0.0.1:<port>` URL in your browser to use the live ST7735/SSD1306 screens (with PNG snapshot download), Web Audio buzzers, pushbuttons, pointer-lock mouse & keyboard capture, the Signals view (Live, or Record at 80 MHz with browser exports), and UART0 serial console.

---
# Original README.md section below
---

# ESP8266 Emulator

[![Build and test](https://github.com/digitake/esp8266-emulator/actions/workflows/ci.yml/badge.svg)](https://github.com/digitake/esp8266-emulator/actions/workflows/ci.yml)

Run ESP8266 firmware on your PC without a board. The emulator boots an unmodified
`firmware.bin`, shows its serial output, and lets you press its buttons and watch
its pins change. It can also record repeatable test reports.

![The emulator GUI running examples/hello](docs/images/gui.png)

*The GUI running [examples/hello](examples/hello): a live drawing of the module
with every pin, a faceplate for the button, relay and LED, and the serial console.*

## Is it for you?

Use it to:

- find out why firmware crashes or keeps resetting, without flashing a board;
- test buttons, relays and LEDs with exact, repeatable timing;
- check that firmware still behaves the same after a change;
- rehearse Arduino OTA updates.

Know its limits:

- **ESP8266 only**, not ESP32. Developed around Arduino core 3.1.2 and the
  NONOS SDK. Other firmware may call ROM functions that are not implemented yet.
- **No radio.** Wi-Fi scans find nothing. Instead, an experimental
  [virtual network](docs/NETWORKING.md) gives Arduino 3.1.2 firmware Wi-Fi that
  reaches only your own computer, so you can test MQTT and OTA against local
  services.
- **Idealized timing.** It counts one instruction per cycle and treats flash
  writes as instant. It is a functional debugger, not a cycle-accurate or
  electrical model.
- **Bring your own firmware.** No firmware, SDK or ROM dump is included. A small
  example sketch is.

## Quick start

### 1. Install the tools

You need Linux, macOS, or Windows 10/11 with WSL running Ubuntu. No Python
packages, Node.js or frontend build are needed.

- **Windows:** first run `wsl --install -d Ubuntu` in an administrator
  PowerShell, then open the Ubuntu app and continue as on Linux.
- **Linux or Ubuntu:**

  ```sh
  sudo apt update
  sudo apt install -y build-essential python3 git libslirp-dev libglib2.0-dev pkg-config
  ```

- **macOS:** install Apple's command line tools, which bring clang, make, git and
  Python 3. For the network, also install [Homebrew](https://brew.sh)'s libslirp:

  ```sh
  xcode-select --install
  brew install libslirp pkg-config
  ```

The libslirp packages are optional; they give dropped firmware its virtual
network.

### 2. Get the code

```sh
git clone https://github.com/digitake/esp8266-emulator.git
```

### 3. Start it

- **Windows:** double-click `emulator.cmd` in the cloned folder.
- **macOS:** double-click `emulator.command` in the cloned folder.
- **Linux or the Ubuntu shell:** run `bash run-gui.sh` in the cloned folder.

The first start builds the emulator, which takes a minute. Then the GUI is at
**http://127.0.0.1:8266/**, and on Windows and macOS your browser opens it.
Ctrl+C or closing the window stops it.

On Windows, to start it from any folder by typing `esp8266emu`, run
`.\emulator.cmd -Install` once in PowerShell.

### 4. Drop your firmware on the page

Drag `firmware.bin` and `firmware.elf` onto the page; PlatformIO writes both to
`.pio/build/<env>/`. The chip boots at once. The `.elf` lets the GUI show when
`setup()` and `loop()` start, and for an Arduino 3.1.2 image it switches on the
network. Every host name the firmware looks up then leads to your own computer.
Firmware that keeps its Wi-Fi or broker settings in flash boots already set up
when you drop a saved `.flash` file with the other two
([boot with saved settings](docs/USER-MANUAL.md#boot-with-saved-settings)).

No firmware yet? Build the example with
[PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/index.html)
and drop the two files from `examples/hello/.pio/build/esp12e/`:

```sh
pio run -d examples/hello
```

Things to try with it:

- Click the **GPIO0** pad. The console prints `button pressed`, and GPIO5 goes HIGH.
- Type `hi` into the box under the console. The firmware answers `you typed: hi`.
- Press **Reset**, then **Power cycle**, and watch the Boot card's reset history.

Start with `.\emulator.cmd -ProfileFile examples\gpio-profile.json` (or
`./emulator.command --profile-file examples/gpio-profile.json` on macOS, or
`bash run-gui.sh --profile-file examples/gpio-profile.json`) to also see the
example's button, relay and LED on a faceplate.

## What the GUI shows

| Part | What it gives you |
| --- | --- |
| Header | Image name and hash, emulated time, speed (1×, ¼× or max), MIPS, boot count, current stage |
| Board | ESP-12F drawing with each pin's live level and mode. Click a pad to drive it LOW, HIGH or release it. |
| Boot | ROM → eboot → app → SDK → `setup()` → `loop()` timeline, and the reason for every reset |
| Signals | Logic-analyzer trace of recent pin changes |
| Network | Soft AP and station state, as reported by the firmware; on the virtual network, its IP, packet counts and a link to its web server |
| Serial console | UART output with credentials masked; send text to the firmware |

The **Reset**, **Power cycle** and **Erase flash** buttons act like the real
thing. Flash contents the firmware saves, such as settings, survive restarts;
**Download flash** keeps them in a `.flash` file to drop again later.
See [Use the GUI](docs/USER-MANUAL.md#6-use-the-gui) for every control.

## Beyond the GUI

| I want to… | Start with | Read more |
| --- | --- | --- |
| Run in a terminal or CI | `build/esp8266emu --flash fw.bin --speed 0 --max-seconds 10 --no-stdin --quiet` | [Run headless](docs/USER-MANUAL.md#9-run-headless) |
| Press buttons at exact times | A scenario file: `1000 in 0 0` drives GPIO0 LOW at 1 s | [Scenario scripts](docs/USER-MANUAL.md#10-scenario-scripts) |
| Find why a boot fails | The Boot card, the **emulator log** toggle, `--strict` | [Debug a boot](docs/USER-MANUAL.md#11-debug-firmware-that-does-not-boot) |
| Prove nothing changed | `scripts/evidence.py`, then `scripts/regression.py` | [Reports and regression](docs/USER-MANUAL.md#12-reports-regression-and-ota-tests) |
| Test an OTA update | `scripts/ota_rehearsal.py` with your own images, offline | [OTA tests](docs/USER-MANUAL.md#12-reports-regression-and-ota-tests) |
| Give firmware a network | Install libslirp and drop the `.bin` with its `.elf`; headless: `build/esp8266emu-net --net-profile …` | [The network in the GUI](docs/USER-MANUAL.md#the-network-in-the-gui) |
| Emulate an ESP8285 or a given flash size | `--chip esp8285` or `--flash-size 0x200000` | [Chip and flash](docs/USER-MANUAL.md#chip-and-flash-options) |

## How it works

```mermaid
flowchart LR
    image["firmware.bin + .elf"] --> emu
    subgraph emu ["build/esp8266emu"]
        cpu["LX106 CPU interpreter"] --> rom["ROM services written in C"]
        cpu --> io["GPIO, UART, timers, flash, watchdog"]
    end
    emu -->|"JSON events (stdout)"| server["gui/server.py"]
    server -->|"commands (stdin)"| emu
    server -->|"live events, 127.0.0.1 only"| page["browser: gui/index.html"]
    page -->|"clicks and uploads"| server
```

The firmware runs instruction by instruction, exactly as it was built. The
emulator stands in for the chip's mask ROM and its peripherals; it never patches
the image. The GUI server only listens on 127.0.0.1 and refuses other host names.
[Architecture](docs/ARCHITECTURE.md) has the details.

## Repository layout

| Folder | Contents |
| --- | --- |
| `emulator.cmd`, `emulator.command`, `run-gui.sh` | One-command launchers for Windows, macOS and Linux |
| `src/` | The emulator in C: CPU, ROM services, SoC core (`soc.c`), networking adapter |
| `src/components/` | One file per peripheral (UART, GPIO, RTC, timers, watchdog, SPI0 flash, HSPI, I2S/SLC, icache, TFT, SSD1306, buzzer, logic analyzer, DPORT/MAC) |
| `gui/` | Local web server (Python standard library) and the single-page GUI |
| `scripts/` | Reports, regression, OTA, profiling and symbol tools |
| `tests/` | C and Python tests run by `make check` |
| `examples/` | The hello sketch, a GPIO profile and a regression manifest |
| `scenarios/` | A sample timed-input script |
| `docs/` | Manual, scope, architecture, testing and networking notes |

## Documentation

1. [User manual](docs/USER-MANUAL.md): start here. Install, GUI, headless runs,
   debugging, troubleshooting and a glossary.
2. [Current scope](docs/STATUS.md): what is implemented and what is not.
3. [Testing](docs/TESTING.md): regression fixtures, OTA tests and performance.
4. [Virtual networking](docs/NETWORKING.md): the experimental network adapter.
5. [Architecture](docs/ARCHITECTURE.md): how the emulator works inside, and its event protocol.
6. [Board comparison](docs/BOARD-COMPARISON.md): comparing against a physical board.
7. [Fleet plan](docs/FLEET-PLAN.md): proposal for ten devices at once with a 3D view.

## Contributing

Bug reports and fixes are welcome. Run `make check` before you send a change,
and see [CONTRIBUTING.md](CONTRIBUTING.md) for what a good report includes.
Keep firmware, flash files and credentials out of issues and commits.

## License

[MIT](LICENSE). Firmware, SDKs and toolchains you use with the emulator keep
their own licenses. See [NOTICE.md](NOTICE.md) for reference material.

