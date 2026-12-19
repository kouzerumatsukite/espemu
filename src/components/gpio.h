// GPIO block (0x60000300), GPIO16 / RTC GPIO registers, IO_MUX, sigma-delta modulator and the pin level resolver.
#pragma once
#include <stdint.h>

extern uint32_t gpio_out, gpio_en, gpio_status, gpio_pin[16];
extern int      ext_level[17];               // -1 = not driven (pull-up), 0/1 = driven by the outside world
extern uint32_t level_now;                   // current pin levels 0..16
extern int      pins_dirty;
extern uint64_t gpio_last_eval_tick;         // tick of the most recent gpio_eval()

void     gpio_reset(void);                   // after the peri[] backing store was cleared
void     gpio_eval(void);
void     gpio_irq_line(void);
int      pin_func(int pin);
int      gpio_func_of(int pin);              // the IO_MUX function number that selects plain GPIO
int      pin_level(int pin);
uint32_t gpio_read(uint32_t off);            // off relative to 0x300
void     gpio_write(uint32_t off, uint32_t v);
// GPIO16 lives in the RTC window: returns 1 when 'off' (relative to the peripheral base) is one of its registers.
int      gpio16_read(uint32_t off, uint32_t *v);
int      gpio16_write(uint32_t off, uint32_t v);
// IO_MUX window 0x800..0x843: a function / pull-up change re-evaluates the pins.
void     iomux_write(uint32_t off);
