// A simulated USB low-speed device (boot keyboard, optionally + boot mouse) wired to two GPIO pins the way
// Minespclone's bit-banged host expects it: D+ on GPIO15, D- on GPIO0, 1.5 kOhm pull-up on D- (idle = J).
#pragma once
#include <stdint.h>

typedef struct { int enabled, dp_pin, dm_pin, mouse; } usb_ls_cfg_t;

void     soc_usb_ls_config(const usb_ls_cfg_t *c);
void     soc_usb_ls_reset(void);                 // power cycle / hardware reset: the device forgets its address
void     soc_usb_ls_pins(uint64_t tick);         // called by gpio_eval after the pin levels changed
uint64_t soc_usb_ls_due(void);                   // next tick the device drives a level (UINT64_MAX: idle)
void     soc_usb_ls_event(uint64_t now);
// Test input: a HID boot keyboard report (modifier byte + up to 6 usage codes) / mouse report (buttons, dx, dy).
void     soc_usb_ls_key(uint8_t mods, const uint8_t *keys, int n);
void     soc_usb_ls_mouse(uint8_t buttons, int8_t dx, int8_t dy);
const char *soc_usb_ls_status(void);             // one line: address, configuration, counters
