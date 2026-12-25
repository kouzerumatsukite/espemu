#include "soc_internal.h"
#include "components/gpio.h"
#include "components/uart.h"
#include "components/rtc.h"
#include "components/ssd1306.h"
#include "components/buzzer.h"
#include "components/logic_analyzer.h"
#include "components/gpio_expander.h"
#include "components/i2s_slc.h"
#include "components/usb_ls.h"
#include "components/hspi.h"
#include "components/spi_flash_chip.h"

// ---------------------------------------------------------------- GPIO
uint32_t gpio_out, gpio_en, gpio_status, gpio_pin[16];
static uint32_t gp16_out, gp16_en, gp16_conf, gp16_func;
int ext_level[17];          // -1 = not driven (pull-up), 0/1 = driven by the outside world
uint32_t level_now;         // current pin levels 0..16
static uint32_t gpio_in;    // what GPIO_IN shows of them
int pins_dirty;
uint64_t gpio_last_eval_tick;

static const uint8_t iomux_off[16] = { 0x34, 0x18, 0x38, 0x14, 0x3C, 0x40, 0x1C, 0x20, 0x24, 0x28, 0x2C, 0x30, 0x04, 0x08, 0x0C, 0x10 };

int pin_func(int pin)
{
    uint32_t v = peri[(0x800 + iomux_off[pin]) / 4];
    return (int)(((v >> 4) & 3) | ((v >> 6) & 4));
}
int gpio_func_of(int pin) { return (pin == 0 || pin == 2 || pin == 4 || pin == 5) ? 0 : 3; }

// Pin mode as the outside world sees it: 'o' GPIO output, 'p' GPIO input with the internal pull-up, 'z' GPIO input
// floating (no pull-up: what the board's own resistors make of it is hardware-dependent), 'u' UART/other function.
static char mode_now[17];

// Sigma-delta modulator (GPIO_SIGMA_DELTA 0x60000368: bit 16 enable, 15:8 prescaler, 7:0 target). It clocks at
// APB clock / (prescaler + 1): measured 52 MHz/(prescaler+1) when the CPU ran at the 52 MHz reset clock (hwtest9, 4.92 us/bit at 255)
// and feeds every pin whose GPIO_PINx bit 0 (SOURCE) is set. Density is target / 256 with the target
// read as UNSIGNED 0..255, produced by an 8-bit accumulator whose carry is the output bit. Measured on a real chip (hwtest4,
// 6 MS/s capture): targets -128, -64, 0, 64, 127, -1, 32, -100 gave 50, 75, 0, 25, 49.6, 99.6, 12.5, 61 %; the TRM's
// signed (target + 128) / 256 does not match what the hardware does.
#define SD_REG (peri[(0x300 + 0x68) / 4])
static uint64_t sd_ref;            // tick the accumulator was last cleared at

static int sd_enabled(void) { return (SD_REG >> 16) & 1; }
static int sd_density(void) { return (int)(SD_REG & 0xFF); }                          // 0..255 of 256
static int pin_on_sd(int pin) { return pin < 16 && sd_enabled() && (gpio_pin[pin] & 1); }

// Exact output bit at an emulated tick: one modulator clock = (prescaler + 1) APB clocks (hwtest9/13/14: 52, 80, 115.5, 160 MHz APB all measured).
int soc_sd_bit_at(uint64_t tick)
{
    uint64_t period = 160000ull * (((SD_REG >> 8) & 0xFF) + 1);
    uint64_t n = tick > sd_ref ? (tick - sd_ref) * E.apb_khz / period : 0;
    uint64_t d = (uint64_t)sd_density();
    return (int)(((n * d) >> 8) - (n ? (((n - 1) * d) >> 8) : 0));
}

// Duty in percent when the pin is driven by the modulator, else -1.
int soc_sd_duty(int pin)
{
    if (pin < 0 || pin > 15 || !pin_on_sd(pin)) return -1;
    return (sd_density() * 100 + 128) / 256;
}

static char pin_mode(int pin)
{
    if (pin == 16) return (gp16_en & 1) ? 'o' : 'z';
    if (pin_func(pin) != gpio_func_of(pin)) return 'u';
    if (gpio_en >> pin & 1) return pin_on_sd(pin) ? 's' : 'o';
    return (peri[(0x800 + iomux_off[pin]) / 4] & 0x80) ? 'p' : 'z';
}

void soc_pin_state(int pin, int *level, char *mode)
{
    *level = (level_now >> pin) & 1;
    *mode = mode_now[pin] ? mode_now[pin] : pin_mode(pin);
}

int pin_level(int pin)
{
    if (pin == 16) {
        // Measured (Minespclone TFT probe v1, real board): with the pad function left at 0 (XPD_DCDC, the deep-sleep wake output; GPF16 = 1
        // is GPIO, as Arduino pinMode(16) sets it) the pin read 0 whether driven high or low. --lax-gpio16 drives it regardless.
        if (gp16_en & 1) return (E.lax_gpio16 || (gp16_func & 3) == 1) ? (gp16_out & 1) : 0;
        return ext_level[16] >= 0 ? ext_level[16] : (gp16_func & (1u << 3)) ? 0 : 1;
    }
    int is_gpio = pin_func(pin) == gpio_func_of(pin);
    if (is_gpio && (gpio_en >> pin & 1)) {
        int out = pin_on_sd(pin) ? sd_density() >= 128 : (gpio_out >> pin) & 1;   // averaged level; exact bits: soc_sd_bit_at
        if (out && (gpio_pin[pin] & (1u << 2))) return ext_level[pin] >= 0 ? ext_level[pin] : 1;
        return out;
    }
    if (!is_gpio) {
        int lv = i2s_pin_level(pin, pin_func(pin));
        if (lv >= 0) return lv;
        lv = hspi_pin_level(pin);
        if (lv >= 0) return lv;
        // Function 2 of GPIO4 and GPIO5 ("QSPI?" in pvvx's table): a steady 0 against the pull-up, also during four-line transfers
        // of HSPI and of the flash's SPI (issue #89).
        if ((pin == 4 || pin == 5) && pin_func(pin) == 2) return 0;
    } else {
        int lv = hspi_held_level(pin);
        if (lv >= 0) return lv;
    }
    if (pin == 1 && !is_gpio) return 1;                         // U0TXD idles high
    if (ext_level[pin] >= 0) return ext_level[pin];
    if (pin == 15) return 0;                                    // boot strap pull-down on modules
    return 1;                                                   // pulled up (or floating, read as high)
}

void gpio_irq_line(void)
{
    if (gpio_status) E.irq_lines |= 1u << INUM_GPIO; else E.irq_lines &= ~(1u << INUM_GPIO);
    irq_update();
}

void pin_edge(int pin, int level, char mode);   // main.c: timestamped transition record

void gpio_eval(void)
{
    gpio_last_eval_tick = E.tick;
    uint32_t nl = 0;
    for (int p = 0; p <= 16; p++) nl |= (uint32_t)pin_level(p) << p;
    uint32_t changed = nl ^ level_now;
    for (int p = 0; p < 16; p++) {
        uint32_t type = (gpio_pin[p] >> 7) & 7, lv = (nl >> p) & 1, ch = (changed >> p) & 1;
        int hit = (type == 1 && ch && lv) || (type == 2 && ch && !lv) || (type == 3 && ch) ||
                  (type == 4 && !lv) || (type == 5 && lv);
        if (hit) gpio_status |= 1u << p;
        if (E.trace && ch) ev_log("gpio%d -> %u type %u hit %d status %04x", p, lv, type, hit, gpio_status);
    }
    level_now = nl;
    // Measured (NodeMCU v3, issue #89): a pin that is not on its GPIO function reads 0, whatever its level. --lax-gpio-in shows it.
    gpio_in = nl & 0xFFFF;
    if (!E.lax_gpio_in) for (int p = 0; p < 16; p++) if (pin_func(p) != gpio_func_of(p)) gpio_in &= ~(1u << p);
    flash_hold_low = !(nl >> 9 & 1);
    for (int p = 0; p <= 16; p++) {
        char m = pin_mode(p);
        if (m != mode_now[p] || (changed >> p & 1)) {
            mode_now[p] = m;
            pin_edge(p, (int)((nl >> p) & 1), m);
            pins_dirty = 1;
        }
    }
    gpio_irq_line();
    soc_i2c_step();
    soc_bitbang_spi_step();
    soc_buzzer_step(level_now);
    soc_la_step(level_now, changed);
    soc_gpio_expander_step();
    soc_usb_ls_pins(E.tick);
}

int soc_get_input(int pin)
{
    if (pin < 0 || pin > 16) return -1;
    return ext_level[pin];
}

void soc_set_input(int pin, int level)
{
    if (pin < 0 || pin > 16) return;
    ext_level[pin] = level;
    gpio_eval();
    if (pin == 13 && pin_func(13) == 4) soc_uart_set_cts(0, level < 0 ? 1 : level);   // U0CTS on MTCK
}


uint32_t gpio_read(uint32_t off)
{
    switch (off) {
    case 0x00: return gpio_out;
    case 0x0C: return gpio_en;
    case 0x18: return gpio_in | (3u << 16);       // strapping: boot from flash
    case 0x1C: return gpio_status;
    case 0x70: return (1u << 31) | RTC_CAL_Q12;                 // RTC_CALIB_VALUE: ready, RTC clock period in us * 4096
    default:
        if (off >= 0x28 && off < 0x68) return gpio_pin[(off - 0x28) / 4];
        return peri[(0x300 + off) / 4];
    }
}

void gpio_write(uint32_t off, uint32_t v)
{
    switch (off) {
    case 0x00: gpio_out = v & 0xFFFF; break;
    case 0x04: gpio_out |= v & 0xFFFF; break;
    case 0x08: gpio_out &= ~v; break;
    case 0x0C: gpio_en = v & 0xFFFF; pins_dirty = 1; break;
    case 0x10: gpio_en |= v & 0xFFFF; pins_dirty = 1; break;
    case 0x14: gpio_en &= ~v; pins_dirty = 1; break;
    case 0x1C: gpio_status = v & 0xFFFF; break;
    case 0x20: gpio_status |= v & 0xFFFF; break;
    case 0x24: gpio_status &= ~v; break;
    default:
        if (off >= 0x28 && off < 0x68) { gpio_pin[(off - 0x28) / 4] = v; break; }
        peri[(0x300 + off) / 4] = v;
        if (off == 0x68) { sd_ref = E.tick; pins_dirty = 1; break; }
        return;
    }
    gpio_eval();
}

// Register reset, called once the peri[] backing store was cleared (and last, so the first evaluation sees the other
// blocks in their reset state).
void gpio_reset(void)
{
    soc_gpio_expander_reset();
    gpio_out = gpio_en = gpio_status = 0;
    memset(gpio_pin, 0, sizeof gpio_pin);
    sd_ref = 0;
    gp16_out = gp16_en = gp16_conf = gp16_func = 0;
    // IO_MUX reset: GPIO1/GPIO3 are U0TXD/U0RXD (function 0), pull-ups on
    for (int p = 0; p < 16; p++) peri[(0x800 + iomux_off[p]) / 4] = (p == 1 || p == 3) ? 0x80 : (gpio_func_of(p) == 0 ? 0x80 : 0x80);
    level_now = 0;
    gpio_last_eval_tick = 0;
    memset(mode_now, 0, sizeof mode_now);
    gpio_eval();
    gpio_status = 0;
    gpio_irq_line();
    pins_dirty = 1;
}

// GPIO16 (RTC GPIO) registers inside the RTC window.
int gpio16_read(uint32_t off, uint32_t *v)
{
    switch (off) {
    case 0x768: *v = gp16_out; return 1;
    case 0x774: *v = gp16_en; return 1;
    case 0x78C: *v = (level_now >> 16) & 1; return 1;
    case 0x790: *v = gp16_conf; return 1;
    case 0x7A0: *v = gp16_func; return 1;
    }
    return 0;
}

// Called after peri[off] was stored.
int gpio16_write(uint32_t off, uint32_t v)
{
    switch (off) {
    case 0x768: gp16_out = v; gpio_eval(); return 1;
    case 0x774: gp16_en = v; pins_dirty = 1; gpio_eval(); return 1;
    case 0x790: gp16_conf = v; return 1;
    case 0x7A0: gp16_func = v; gpio_eval(); return 1;
    }
    return 0;
}

void iomux_write(uint32_t off)
{
    static int func_before[16];
    for (int p = 9; p <= 13; p++) {                            // from HSPI to a GPIO input without pull-up: the level stays for a moment
        if (iomux_off[p] != off - 0x800) continue;
        if (func_before[p] == (p >= 12 ? 2 : 4) && pin_mode(p) == 'z') hspi_pin_released(p);
        func_before[p] = pin_func(p);
    }
    if (off >= 0x800 && off < 0x844) { pins_dirty = 1; gpio_eval(); i2s_iomux_changed(); }   // IO_MUX: function/pull-up change
}
