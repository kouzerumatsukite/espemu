// ESP32 (original dual-core LX6) basic peripheral models: bus dispatcher, clock tree, interrupt matrix, UART, GPIO + matrix +
// IO_MUX, timer groups + watchdogs, DPORT, RTC_CNTL, eFuse, I2C and LEDC.
//
// Nothing here touches the ESP8266 state (`E`, `soc.c`). Time is a 64-bit CPU cycle counter (CCOUNT-like, at the current CPU
// clock) supplied by the caller. Every access returns a stall cost in CPU cycles, which the CPU model adds to the instruction
// (cycle-accurate profiling needs register access cost, and it depends on the bus: APB vs DPORT vs RTC).
//
// Other ESP32 threads (SPI/I2S/DMA, cache) claim their register windows with esp32_bus_register().
#pragma once
#include <stdint.h>
#include <stddef.h>

#define ESP32_NUM_IRQ_SOURCES 69

// ---- bus ---------------------------------------------------------------------------------------------------------------
enum esp32_bus {              // decides the access cost
    ESP32_BUS_APB = 0,        // 0x3FF4xxxx..0x3FF7xxxx peripherals on the APB bridge
    ESP32_BUS_DPORT,          // 0x3FF0xxxx (DPORT, its own faster path)
    ESP32_BUS_RTC,            // RTC_CNTL / RTCIO / SENS / RTC I2C (APB + RTC bridge)
};

struct esp32_bus_ops {
    uint32_t (*read)(void *ctx, uint32_t off, uint64_t cyc);
    void     (*write)(void *ctx, uint32_t off, uint32_t v, uint64_t cyc);
    uint64_t (*due)(void *ctx);                       // optional: next cycle needing event(); UINT64_MAX = none
    void     (*event)(void *ctx, uint64_t cyc);       // optional
    void     (*reset)(void *ctx, int cold);           // optional; cold = power on, else system reset
};

// Registers a window. Windows must not overlap. Returns 0, or -1 when full/overlapping.
int  esp32_bus_count(void);
int  esp32_bus_info(int i, const char **name, uint32_t *base, uint32_t *size, enum esp32_bus *bus);
int  esp32_bus_register(const char *name, uint32_t base, uint32_t size, enum esp32_bus bus,
                        const struct esp32_bus_ops *ops, void *ctx);

// Register access. *cost_cyc (may be NULL) gets the CPU stall in cycles. Unmapped reads return 0.
uint32_t esp32_periph_read(uint32_t addr, uint64_t cyc, uint32_t *cost_cyc);
uint32_t esp32_periph_cost(uint32_t addr, int write);           // stall cycles of an access at the present clocks
void     esp32_periph_write(uint32_t addr, uint32_t v, uint64_t cyc, uint32_t *cost_cyc);
int      esp32_periph_mapped(uint32_t addr);

uint64_t esp32_periph_due(void);               // next cycle at which esp32_periph_event must run
void     esp32_periph_event(uint64_t cyc);
void     esp32_periph_reset(int cold);         // cold = power on (RTC domain cleared), else system reset
void     esp32_periph_init(void);              // registers the windows below; also resets cold

// ---- access cost (CPU cycles = ceil(apb_clocks * cpu_hz / apb_hz)); defaults are assumptions pending a hardware test ------
struct esp32_cost { uint32_t apb_rd, apb_wr, dport_rd, dport_wr, rtc_rd, rtc_wr; };   // in APB clocks
extern struct esp32_cost esp32_cost;

// ---- clocks ------------------------------------------------------------------------------------------------------------
struct esp32_clk { uint32_t cpu_hz, apb_hz, xtal_hz, rtc_hz; };
const struct esp32_clk *esp32_clk_get(void);
void     esp32_clk_set_rc8m(uint32_t hz);      // RC fast clock (default 8.5 MHz, +-5% between chips); CPU and APB run from it when SOC_CLK_SEL = 2
void     esp32_clk_set_xtal(uint32_t hz);      // 40 MHz (default) or 26 MHz
void     esp32_clk_set_rtc_slow(uint32_t hz);  // RC slow clock, default 150000
uint64_t esp32_apb_now(uint64_t cyc);          // APB clocks elapsed since reset
uint64_t esp32_rtc_now(uint64_t cyc);          // RTC slow clock ticks since power on

// ---- interrupts ---------------------------------------------------------------------------------------------------------
// Bit n of the result = CPU interrupt line n asserted by the interrupt matrix (level). core 0 = PRO, 1 = APP.
uint32_t esp32_irq_pending(int core);
void     esp32_irq_set(int source, int level);                 // both cores
void     esp32_irq_set_core(int core, int source, int level);
int      esp32_irq_level(int core, int source);
typedef void (*esp32_irq_set_fn)(int core, int source, int level);  // a core's source level changed
typedef void (*esp32_irq_route_fn)(int core, int source, int line); // map register write of that core: line 0..31, -1 = disconnected
void     esp32_irq_set_sinks(esp32_irq_set_fn set, esp32_irq_route_fn route);   // optional: forward both cores to an external matrix
uint32_t esp32_irq_generation(void);           // increments whenever esp32_irq_pending may have changed

// ---- resets requested by watchdogs / RTC_CNTL (poll after esp32_periph_event or a write) ---------------------------------
enum esp32_reset_scope { ESP32_RESET_NONE = 0, ESP32_RESET_CPU, ESP32_RESET_SYSTEM, ESP32_RESET_RTC };
int      esp32_reset_pending(int *cause);      // returns scope; cause = RTC_CNTL reset-reason code. Clears the request.
int      esp32_appcpu_running(void);           // DPORT APPCPU_CTRL: clock gated on, not stalled, not in reset
uint32_t esp32_appcpu_boot_addr(void);

// ---- host side ---------------------------------------------------------------------------------------------------------
typedef void (*esp32_uart_tx_fn)(int port, uint8_t byte, uint64_t cyc);
void     esp32_uart_set_tx_hook(esp32_uart_tx_fn fn);
void     esp32_uart1_inject(const uint8_t *p, size_t n, uint64_t at_apb);   // host bytes on UART1 RX, line-paced from APB clock at_apb
void     esp32_uart_rx(int port, uint8_t byte, uint64_t cyc);   // byte arrives from the line now (queued in the FIFO)
int      esp32_uart_tx_busy(int port, uint64_t cyc);
uint64_t esp32_uart_tx_wait(int port, uint64_t cyc);               // CPU cycles until the TX FIFO has room for one more byte

typedef void (*esp32_gpio_out_fn)(int pin, int level, uint64_t cyc);
void     esp32_gpio_set_out_hook(esp32_gpio_out_fn fn);          // called when a pin's driven level changes
int      esp32_gpio_chip_level(int pin, uint64_t cyc);            // level the chip drives on the pad, 1 when it releases it
void     esp32_gpio_set_input(int pin, int level, uint64_t cyc); // external drive; ignored while the pin drives itself
int      esp32_gpio_pin_level(int pin, uint64_t cyc);
int      esp32_gpio_routes(int out_signal, int in_signal);       // pad loopback: the input signal reads a pad that drives the output signal
uint32_t esp32_gpio_periph_in(int signal, uint64_t cyc);         // level of a peripheral input signal (matrix, IO_MUX)
void     esp32_gpio_periph_out(int signal, int level, int oen, uint64_t cyc);

// I2C bus device: a write transaction hands bytes to the device, a read pulls them. Returns ack (1) or nack (0).
struct esp32_i2c_dev {
    int  (*addr)(void *ctx, uint8_t addr7, int read);        // address phase
    int  (*write)(void *ctx, uint8_t byte);
    int  (*read)(void *ctx, uint8_t *byte, int last);
    void (*stop)(void *ctx);
    void *ctx;
};
void     esp32_i2c_attach(int port, const struct esp32_i2c_dev *dev);

void     esp32_efuse_set_mac(const uint8_t mac[6]);

// DPORT registers this model does not interpret (cache control, MMU/cache owners) are plain backing store; the owner of
// those registers sees every write here and can seed values with esp32_dport_poke().
typedef void (*esp32_dport_write_fn)(uint32_t off, uint32_t v, uint64_t cyc);
void     esp32_dport_set_write_hook(esp32_dport_write_fn fn);
void     esp32_dport_poke(uint32_t off, uint32_t v);

// State the ESP-IDF second-stage bootloader leaves: PLL, CPU 80 MHz (call after esp32_periph_reset when images start at the app).
void     esp32_periph_post_bootloader(void);
void     esp32_periph_rom_boot(void);          // clock state when the ROM starts the app itself (CPU = APB = XTAL)
