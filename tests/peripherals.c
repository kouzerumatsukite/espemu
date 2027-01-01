// Register-level scenarios; no firmware image or private peripheral state needed.
#include "components/clock.h"
#include "emu.h"
#include "components/gpio.h"
#include <stdio.h>
#include <string.h>

static int failures;
static uint8_t flash[4096];
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } } while (0)

static uint32_t test_reset_khz = 80000;   // most tests were written for 80 MHz; clock_model() uses the real 52 MHz
static void reset(void)
{
    clock_set_reset_khz(test_reset_khz);
    memset(&E, 0, sizeof E);
    E.flash = flash; E.flash_size = sizeof flash;
    memset(flash, 0xff, sizeof flash);
    E.tpc = 2; E.tpc_fp = 2u<<16; E.cpu_khz = E.apb_khz = 80000; E.cpu_mhz = 80;
    E.slice_end = E.ccomp_tick = UINT64_MAX;
    cpu_reset();
    soc_power_on();
    soc_schedule();
}

#define U0 0x60000000u
static void uart_adv(uint64_t us) { E.tick += us * 160; soc_events(); }

static void uart_rx(void)
{
    reset();
    uint8_t data[] = {0x41, 0x42, 0x43};
    mem_st32(U0 + 0x14, 80); // 1 Mbaud: 10 us per 8N1 frame; timeout threshold 2 -> 16 us
    mem_st32(U0 + 0x24, 0x82000002); // FULL when count > 2
    mem_st32(U0 + 0x0c, 0x101);
    soc_uart_rx(0, data, 2);
    CHECK((mem_ld32(U0 + 0x1c) & 0xFF) == 0);            // nothing has arrived yet: frames take time
    uart_adv(10);
    CHECK((mem_ld32(U0 + 0x1c) & 0xFF) == 1);
    uart_adv(10);
    CHECK((mem_ld32(U0 + 0x1c) & 0xFF) == 2);
    CHECK(!(mem_ld32(U0 + 0x04) & 0x101));
    CHECK(!(E.irq_lines & (1u << INUM_UART)));
    E.tick += 16 * 160 - 1; soc_events();
    CHECK(!(mem_ld32(U0 + 0x04) & 0x100));
    E.tick++; soc_events();
    CHECK(mem_ld32(U0 + 0x08) & 0x100);
    CHECK(E.irq_lines & (1u << INUM_UART));
    CHECK(mem_ld32(U0) == 0x41);
    CHECK(mem_ld32(U0) == 0x42);
    CHECK(mem_ld32(U0 + 0x04) & 0x100); // latched until W1C
    mem_st32(U0 + 0x10, 0x101);
    CHECK(!(E.irq_lines & (1u << INUM_UART)));
    soc_uart_rx(0, data, 3);
    uart_adv(30);
    CHECK(mem_ld32(U0 + 0x08) & 1);
    mem_ld32(U0); // 2 left; clear now succeeds
    mem_st32(U0 + 0x10, 1);
    CHECK(!(mem_ld32(U0 + 0x04) & 1));
    mem_st32(U0 + 0x20, 1u << 17); // FIFO reset cancels timeout
    uart_adv(100);
    CHECK(!(mem_ld32(U0 + 0x04) & 0x101));

    reset();
    mem_st32(U0 + 0x24, 0); // FULL threshold zero
    mem_st32(U0 + 0x14, 80);
    soc_uart_rx(0, data, 1);
    uart_adv(10);
    CHECK(mem_ld32(U0 + 0x04) & 1);
}

extern uint64_t uart_total[2];   // bytes the guest has sent (main.c)
static uint64_t tx_base;
#define tx_n ((int)(uart_total[0] - tx_base))
#define TXRESET() (tx_base = uart_total[0])

static void uart_tx(void)
{
    reset(); TXRESET();
    mem_st32(U0 + 0x14, 80);                       // 10 us per frame
    mem_st32(U0 + 0x24, 0);                        // TX empty threshold 0
    for (int i = 0; i < 5; i++) mem_st32(U0, 0x30 + i);
    CHECK(((mem_ld32(U0 + 0x1c) >> 16) & 0xFF) == 4);   // first byte moved to the shifter
    CHECK(tx_n == 0);
    mem_st32(U0 + 0x0c, 2);
    mem_st32(U0 + 0x10, 2);                             // the idle FIFO had latched EMPTY
    CHECK(!(mem_ld32(U0 + 0x04) & 2));                  // not empty yet
    uart_adv(10);
    CHECK(tx_n == 1);
    CHECK(((mem_ld32(U0 + 0x1c) >> 16) & 0xFF) == 3);
    uart_adv(39);
    CHECK(tx_n == 4);
    uart_adv(1);
    CHECK(tx_n == 5 && !((mem_ld32(U0 + 0x1c) >> 16) & 0xFF));
    CHECK(mem_ld32(U0 + 0x08) & 2); CHECK(E.irq_lines & (1u << INUM_UART));
    // FIFO holds 128 bytes; one more is lost
    reset(); TXRESET(); mem_st32(U0 + 0x14, 80);
    for (int i = 0; i < 140; i++) mem_st32(U0, i);
    CHECK(((mem_ld32(U0 + 0x1c) >> 16) & 0xFF) == 128);
    uart_adv(2000);
    CHECK(tx_n == 129);
    // 8E2: 1+8+1+2 = 12 bits
    reset(); TXRESET(); mem_st32(U0 + 0x14, 80); mem_st32(U0 + 0x20, 0x1C | 2 | (3 << 4));
    mem_st32(U0, 0x55);
    uart_adv(11); CHECK(tx_n == 0);
    uart_adv(1); CHECK(tx_n == 1);
    // TX flow control waits for CTS (low = clear to send)
    reset(); TXRESET(); mem_st32(U0 + 0x14, 80);
    mem_st32(U0 + 0x20, 0x1C | (1u << 15));
    mem_st32(U0, 0x11);
    uart_adv(100); CHECK(tx_n == 0);
    soc_uart_set_cts(0, 0);
    uart_adv(10); CHECK(tx_n == 1);
}

static void uart_loopback(void)
{
    reset(); TXRESET();
    mem_st32(U0 + 0x14, 80);
    mem_st32(U0 + 0x20, 0x1C | (1u << 14) | 2 | 1);     // loopback, odd parity: 11-bit frames
    mem_st32(U0, 0xA5); mem_st32(U0, 0x5A);
    uart_adv(10); CHECK((mem_ld32(U0 + 0x1c) & 0xFF) == 0);
    uart_adv(1);  CHECK((mem_ld32(U0 + 0x1c) & 0xFF) == 1);
    uart_adv(11); CHECK((mem_ld32(U0 + 0x1c) & 0xFF) == 2);
    CHECK(mem_ld32(U0) == 0xA5); CHECK(mem_ld32(U0) == 0x5A);
    CHECK(!(mem_ld32(U0 + 0x04) & 0x1C));
    // RTS->CTS and DTR->DSR loop internally
    mem_st32(U0 + 0x20, 0x1C | (1u << 14) | (1u << 6) | (1u << 7));
    CHECK(!((mem_ld32(U0 + 0x1c) >> 14) & 1) && !((mem_ld32(U0 + 0x1c) >> 13) & 1));
    CHECK(mem_ld32(U0 + 0x04) & 0x60);                  // CTS_CHG and DSR_CHG
    // unequal inversion: the receiver sees a low line
    mem_st32(U0 + 0x10, 0x1FF);
    mem_st32(U0 + 0x20, 0x1C | (1u << 14) | (1u << 22));
    mem_st32(U0, 0x41); uart_adv(12);
    CHECK(mem_ld32(U0 + 0x04) & 0x88);                  // BRK_DET + FRM_ERR
    // equal inversion cancels
    mem_st32(U0 + 0x10, 0x1FF); mem_st32(U0 + 0x20, 0x1C | (1u << 14) | (1u << 22) | (1u << 19) | (1u << 17));
    mem_st32(U0, 0x41); uart_adv(12);
    CHECK(!(mem_ld32(U0 + 0x04) & 0x8C)); CHECK(mem_ld32(U0) == 0x41);
}

static void uart_errors(void)
{
    uint8_t d[2] = {0x31, 0x32};
    reset();
    mem_st32(U0 + 0x14, 80);
    mem_st32(U0 + 0x20, 0x1C | 2);                      // even parity
    soc_uart_rx_flags(0, d, 1, UART_F_PARITY);
    uart_adv(12);
    CHECK(mem_ld32(U0 + 0x04) & 4); CHECK(!(mem_ld32(U0 + 0x04) & 8));
    CHECK((mem_ld32(U0 + 0x1c) & 0xFF) == 1);
    mem_st32(U0 + 0x20, 0x1C);                          // no parity: flag is irrelevant
    mem_st32(U0 + 0x10, 0x1FF);
    soc_uart_rx_flags(0, d, 1, UART_F_PARITY);
    uart_adv(12);
    CHECK(!(mem_ld32(U0 + 0x04) & 4));
    soc_uart_rx_flags(0, d, 1, UART_F_FRAME);
    uart_adv(12);
    CHECK(mem_ld32(U0 + 0x04) & 8);
    mem_st32(U0 + 0x10, 0x1FF);
    soc_uart_break(0);
    uart_adv(30);
    CHECK((mem_ld32(U0 + 0x04) & 0x88) == 0x88);
    // baud mismatch -> frame error
    mem_st32(U0 + 0x10, 0x1FF);
    soc_uart_host_line(0, 115200, 0); mem_st32(U0 + 0x14, 80000000 / 9600);
    soc_uart_rx_flags(0, d, 1, 0); uart_adv(2000);
    CHECK(mem_ld32(U0 + 0x04) & 8);
    mem_st32(U0 + 0x10, 0x1FF);
    soc_uart_host_line(0, 0, 0);
    // RX FIFO overflow
    reset(); mem_st32(U0 + 0x14, 80);
    for (int i = 0; i < 130; i++) soc_uart_rx(0, d, 1);
    uart_adv(2000);
    CHECK(mem_ld32(U0 + 0x04) & 0x10); CHECK((mem_ld32(U0 + 0x1c) & 0xFF) == 128);
    // RXD_INV with a normal-polarity sender looks like a break
    reset(); mem_st32(U0 + 0x14, 80); mem_st32(U0 + 0x20, 0x1C | (1u << 19));
    soc_uart_rx(0, d, 1); uart_adv(12);
    CHECK(mem_ld32(U0 + 0x04) & 0x80);
    reset(); mem_st32(U0 + 0x14, 80); mem_st32(U0 + 0x20, 0x1C | (1u << 19)); soc_uart_host_line(0, 0, 1);
    soc_uart_rx(0, d, 1); uart_adv(12);
    CHECK(!(mem_ld32(U0 + 0x04) & 0x88)); CHECK(mem_ld32(U0) == 0x31);
}

static void uart_break_flow_autobaud(void)
{
    // TXD_BRK held for two frames, looped back, reads as a break
    reset(); mem_st32(U0 + 0x14, 80);
    mem_st32(U0 + 0x20, 0x1C | (1u << 14) | (1u << 8));
    CHECK(!(mem_ld32(U0 + 0x1c) >> 31));
    uart_adv(10); CHECK(!(mem_ld32(U0 + 0x04) & 0x80));
    uart_adv(15); CHECK(mem_ld32(U0 + 0x04) & 0x80);
    // RX flow control: RTS deasserts at the threshold
    reset(); mem_st32(U0 + 0x14, 80);
    mem_st32(U0 + 0x24, (1u << 23) | (2u << 16) | 0x7F);
    uint8_t d[3] = {1, 2, 3};
    CHECK(!((mem_ld32(U0 + 0x1c) >> 30) & 1));
    soc_uart_rx(0, d, 3); uart_adv(15);
    CHECK(!((mem_ld32(U0 + 0x1c) >> 30) & 1) && soc_uart_rts(0) == 0);
    uart_adv(20);
    CHECK((mem_ld32(U0 + 0x1c) >> 30) & 1);
    mem_ld32(U0);
    CHECK((mem_ld32(U0 + 0x1c) >> 30) & 1);             // 2 left: still at the threshold
    mem_ld32(U0);
    CHECK(!((mem_ld32(U0 + 0x1c) >> 30) & 1));
    // autobaud on 0x55 sent at 115200: min pulses are one bit wide (694 clocks of 80 MHz)
    reset(); mem_st32(U0 + 0x14, 80000000 / 9600);
    soc_uart_host_line(0, 115200, 0);
    mem_st32(U0 + 0x18, 1);
    uint8_t u = 0x55; soc_uart_rx(0, &u, 1); uart_adv(1000);
    uint32_t bit = 80000000 / 115200;
    uint32_t est = (((mem_ld32(U0 + 0x28) & 0xFFFFF) + (mem_ld32(U0 + 0x2c) & 0xFFFFF)) >> 1) + 12;
    CHECK(est == bit);
    CHECK(mem_ld32(U0 + 0x30) >= 8);
}

static void sigma_delta(void)
{
    reset();
    mem_st32(0x60000310, 1u << 2);                     // GPIO2 output enable
    int lv; char md;
    soc_pin_state(2, &lv, &md);
    CHECK(md == 'o' && soc_sd_duty(2) < 0);
    mem_st32(0x60000330, 1);                           // GPIO_PIN2: source = sigma-delta
    CHECK(soc_sd_duty(2) < 0);                         // modulator still disabled
    mem_st32(0x60000368, (1u << 16) | (0u << 8) | 0xC0);   // target 0xC0 (unsigned, as measured on silicon) -> 192/256 = 75 %
    CHECK(mem_ld32(0x60000368) == ((1u << 16) | 0xC0));
    CHECK(soc_sd_duty(2) == 75);
    soc_pin_state(2, &lv, &md);
    CHECK(md == 's' && lv == 1);
    int ones = 0;
    for (int i = 1; i <= 256; i++) ones += soc_sd_bit_at(E.tick + 2ull * i);
    CHECK(ones == 192);                                // 192 of 256 clocks high
    mem_st32(0x60000368, (1u << 16) | (1u << 8) | 0x80);  // target 0x80 -> 50 %, prescaler 1 -> 40 MHz
    ones = 0;
    for (int i = 1; i <= 256; i++) ones += soc_sd_bit_at(E.tick + 4ull * i);
    CHECK(ones == 128);
    mem_st32(0x60000368, (1u << 16) | 0x00);           // target 0 -> 0 %
    soc_pin_state(2, &lv, &md);
    CHECK(soc_sd_duty(2) == 0 && lv == 0);
    mem_st32(0x60000330, 0);                           // back to the GPIO_OUT source
    soc_pin_state(2, &lv, &md);
    CHECK(md == 'o' && soc_sd_duty(2) < 0);
}

static void timers(void)
{
    reset();
    mem_st32(0x3FF00004, 2 | 4);   // DPORT EDGE_INT_ENABLE: TM1 and TM2 (measured: the timer interrupts need them)
    mem_st32(0x60000608, 0x80);
    mem_st32(0x60000600, 3);
    E.tick = 6; soc_events();
    CHECK(mem_ld32(0x60000604) == 0);
    CHECK(C.intpend & (1u << INUM_FRC1));
    C.intpend = 0; irq_update();
    E.tick += 1000000; soc_events();
    CHECK(mem_ld32(0x60000604) == 0);
    CHECK(!(C.intpend & (1u << INUM_FRC1))); // no wrap/retrigger
    mem_st32(0x60000600, 2);
    E.tick += 4; soc_events();
    CHECK(C.intpend & (1u << INUM_FRC1)); // explicit reload restarts

    reset();
    mem_st32(0x3FF00004, 2 | 4);
    mem_st32(0x60000620, 5);
    mem_st32(0x60000630, 5);
    mem_st32(0x60000628, 0x80);
    CHECK(E.next_event == E.tick);
    soc_events();
    CHECK(C.intpend & (1u << INUM_FRC2));
    C.intpend = 0; irq_update();
    E.tick += 2; soc_events();
    CHECK(!(C.intpend & (1u << INUM_FRC2))); // equal alarm only once
}

static void clock_model(void)
{
    test_reset_khz = 52000; reset();
    CHECK(E.cpu_khz == 52000 && E.apb_khz == 52000);
    test_reset_khz = 80000; reset();
    CHECK(E.cpu_khz == 80000 && E.apb_khz == 80000);
    test_reset_khz = 52000; reset();
    clock_pll_write(1, 0x88); clock_pll_write(2, 0x91); CHECK(E.cpu_khz == 80000 && E.apb_khz == 80000);
    clock_set_x2(1);             CHECK(E.cpu_khz == 160000 && E.apb_khz == 80000);
    clock_set_x2(0);
    clock_pll_write(1, 0xC8); clock_pll_write(2, 0x91); clock_set_x2(1);
    CHECK(E.cpu_khz == 320000 && E.apb_khz == 160000);
    clock_set_x2(0);
    clock_pll_write(1, 0x88); clock_pll_write(2, 0xA1); CHECK(E.apb_khz > 173000 && E.apb_khz < 173500);
    // FRC2 (/1) counts APB: 1 ms of CPU time = apb_khz counts
    reset(); test_reset_khz = 52000; reset();
    mem_st32(0x60000628, 0x80); // enable, divide 1
    uint32_t t0 = mem_ld32(0x60000624);
    E.tick += 160000; // 1 ms
    uint32_t d = mem_ld32(0x60000624) - t0;
    CHECK(d > 51900 && d < 52100);
    test_reset_khz = 80000; reset();
}

static void timer_int_enables(void)
{
    reset();                                    // EDGE_INT_ENABLE = 0: neither timer reaches the core (hwtest17 on the real chip)
    mem_st32(0x60000608, 0x80); mem_st32(0x60000600, 3);
    mem_st32(0x60000630, 5); mem_st32(0x60000620, 5); mem_st32(0x60000628, 0x80);
    E.tick = 100000; soc_events();
    CHECK(!(C.intpend & ((1u << INUM_FRC1) | (1u << INUM_FRC2))));
    reset();
    mem_st32(0x3FF00004, 2);                    // bit 1 = FRC1 only
    mem_st32(0x60000630, 5); mem_st32(0x60000620, 5); mem_st32(0x60000628, 0x80);
    mem_st32(0x60000608, 0x80); mem_st32(0x60000600, 3);
    E.tick = 100000; soc_events();
    CHECK(C.intpend & (1u << INUM_FRC1));
    CHECK(!(C.intpend & (1u << INUM_FRC2)));
    reset();
    mem_st32(0x3FF00004, 4);                    // bit 2 = FRC2 only
    mem_st32(0x60000630, 5); mem_st32(0x60000620, 5); mem_st32(0x60000628, 0x80);
    mem_st32(0x60000608, 0x80); mem_st32(0x60000600, 3);
    E.tick = 100000; soc_events();
    CHECK(!(C.intpend & (1u << INUM_FRC1)));
    CHECK(C.intpend & (1u << INUM_FRC2));
}

static void uart_rx_needs_u0rxd(void)
{
    reset();
    uint8_t d[] = { 0x41 };
    mem_st32(U0 + 0x14, 80);
    mem_st32(0x60000814u, 0x30);                              // GPIO3 IO_MUX function 3 = GPIO (Arduino pinMode(3)): host input must not arrive
    soc_uart_rx(0, d, 1); uart_adv(20);
    CHECK((mem_ld32(U0 + 0x1c) & 0xFF) == 0);
    mem_st32(0x60000814u, 0);                                 // back on U0RXD
    soc_uart_rx(0, d, 1); uart_adv(20);
    CHECK((mem_ld32(U0 + 0x1c) & 0xFF) == 1);
}

static void gpio(void)
{
    reset();
    mem_st32(0x600007a0, 1u << 3); // Arduino INPUT_PULLDOWN_16
    CHECK(mem_ld32(0x6000078c) == 0);
    soc_set_input(16, 1); CHECK(mem_ld32(0x6000078c) == 1);
    soc_set_input(16, -1); CHECK(mem_ld32(0x6000078c) == 0);
    mem_st32(0x60000774, 1); mem_st32(0x60000768, 1);
    CHECK(mem_ld32(0x6000078c) == 0);                                       // pad function not GPIO (measured on a real board): the pin reads 0
    mem_st32(0x600007a0, 1);                                                // Arduino pinMode(16): GPF16 = GPIO
    CHECK(mem_ld32(0x6000078c) == 1);
    mem_st32(0x60000768, 0); CHECK(mem_ld32(0x6000078c) == 0);

    mem_st32(0x60000338, 4u << 7); // GPIO4 low-level interrupt
    soc_set_input(4, 0);
    CHECK(mem_ld32(0x6000031c) & 16);
    mem_st32(0x60000324, 16);
    CHECK(mem_ld32(0x6000031c) & 16); // level reasserts while held
    soc_set_input(4, 1); mem_st32(0x60000324, 16);
    CHECK(!(mem_ld32(0x6000031c) & 16));
    mem_st32(0x60000338, 2u << 7); // falling edge
    soc_set_input(4, 0); CHECK(mem_ld32(0x6000031c) & 16);
    mem_st32(0x60000324, 16);
    CHECK(!(mem_ld32(0x6000031c) & 16)); // no repeated edge while held
}

static void flash_bounds(void)
{
    reset();
    uint8_t bytes[] = {0x00, 0x12}, out[] = {0x5a, 0xa5};
    CHECK(spi_flash_write(UINT32_MAX, bytes, 2) != 0);
    CHECK(flash[0] == 0xff);
    CHECK(guest_ptr(DRAM_BASE + 1, UINT32_MAX) == NULL);
    CHECK(guest_ptr(IRAM_BASE + 1, UINT32_MAX) == NULL);
    CHECK(guest_ptr(RTCMEM_BASE + 1, UINT32_MAX) == NULL);
    CHECK(spi_flash_read(UINT32_MAX, out, 2) != 0);
    CHECK(out[0] == 0x5a && out[1] == 0xa5);
    CHECK(spi_flash_erase(1, UINT32_MAX) != 0);
    CHECK(spi_flash_write(sizeof flash - 1, bytes, 2) != 0);
    CHECK(spi_flash_write(0, bytes, 2) == 0);
    CHECK(flash[0] == 0 && flash[1] == 0x12);
    CHECK(spi_flash_erase(0, sizeof flash) == 0);
    CHECK(flash[0] == 0xff);
}

static void chip_identity(void)
{
    reset();
    E.chip_profile = chip_profile_find("esp8266");
    E.flash_size = 1u << 20;
    soc_reset(true);
    CHECK(!(mem_ld32(DPORT_BASE + 0x50) & 0x10));
    E.chip_profile = chip_profile_find("esp8285");
    soc_reset(true);
    CHECK(mem_ld32(DPORT_BASE + 0x50) & 0x10);
    E.chip_profile = chip_profile_find("esp8285h16");
    E.flash_size = 2u << 20;
    soc_reset(true);
    CHECK(mem_ld32(DPORT_BASE + 0x50) & 0x10);
}


// ---- HSPI master ----
static uint8_t slave_log[64]; static int slave_n; static int slave_widths[64];
// Flash-like slave: records command/address/dummy beats, answers data beats from a counter (0x10, 0x11, ...)
static uint32_t hspi_slave(void *ctx, int phase, uint32_t out, int width)
{
    (void)ctx;
    if (phase == HSPI_PH_DATA && width == 1 && slave_n < 64) { slave_log[slave_n] = (uint8_t)out; slave_widths[slave_n++] = width; }
    static uint32_t cnt;
    if (phase == HSPI_PH_READ || (phase == HSPI_PH_DATA && ctx)) { cnt++; return (cnt & 1) ? ((1u << width) - 1) : 0; }
    return (phase == HSPI_PH_CMD || phase == HSPI_PH_ADDR) ? out : 0;
}

#define H(o) (0x60000100u + (o))
static void hspi_read_and_timing(void)
{
    reset();
    soc_hspi_set_slave(hspi_slave, NULL);
    CHECK(mem_ld32(0x60000800u) & (1u << 9));                               // reset value 0x205 (read on a real board): HSPI sysclk bit set
    mem_st32(0x60000800u, mem_ld32(0x60000800u) & ~(1u << 9));              // firmware that wants a divider clears it (Arduino setClockDivider)
    CHECK(mem_ld32(H(0x18)) == 0x80003043u);                                // boot ROM value, measured on a real board
    mem_st32(H(0x18), 0x1001u);                                             // CTRL still holds the ROM value: the write is lost (inferred from the board)
    CHECK(mem_ld32(H(0x18)) == 0);
    mem_st32(H(0x08), 0);                                                   // Arduino / hspiClean order: CTRL first
    mem_st32(H(0x18), 0x1001u);
    CHECK(mem_ld32(H(0x18)) == 0x1001u);
    // 8-bit command + 24-bit address + 8 dummy + 32-bit MISO read, 20 MHz (pre=1,N=1 -> div 4)
    mem_st32(H(0x18), (1u << 18) | (1u << 12) | (0u << 6) | 0u);          // CLKDIV_PRE=1, N=1(cnt 2): div (1+1)*(1+1)=4
    mem_st32(H(0x24), (7u << 28) | 0x9F);
    mem_st32(H(0x04), 0x123456u << 8);
    mem_st32(H(0x1C), (1u << 31) | (1u << 30) | (1u << 29) | (1u << 28));
    mem_st32(H(0x20), (23u << 26) | (31u << 8) | 7u);                      // addr 24 bits, miso 32 bits, dummy 8 cycles
    uint64_t t0 = E.tick;
    mem_st32(H(0x00), 1u << 18);
    CHECK(mem_ld32(H(0x00)) & (1u << 18));                                  // still clocking
    // beats: 8 + 24 + 8 + 32 = 72, 8 ticks each (div 4), plus 6.5 trailing clocks (13 half beats, measured on silicon)
    E.tick = t0 + 72 * 8 + 13 * 4 - 1; CHECK(mem_ld32(H(0x00)) & (1u << 18));
    E.tick = t0 + 72 * 8 + 13 * 4;     CHECK(!(mem_ld32(H(0x00)) & (1u << 18)));
    soc_events();
    CHECK(mem_ld32(H(0x30)) & (1u << 4));                                   // SPI_TRANS_DONE
    // Slave answers 1,0,1,0,... on MISO, MSB first -> 0xAAAAAAAA
    CHECK(mem_ld32(H(0x40)) == 0xAAAAAAAAu);
    // byte order + bit order on read: RD_BYTE_ORDER big endian within word, RD_BIT_ORDER LSB first
    mem_st32(H(0x1C), (1u << 28) | (1u << 10));
    mem_st32(H(0x20), (7u << 8));
    mem_st32(H(0x08), 1u << 25);
    mem_st32(H(0x00), 1u << 18);
    E.tick += 1000; soc_events();
    CHECK((mem_ld32(H(0x40)) >> 24) == 0x55u);                               // 0xAA bit-reversed, byte 0 in the top byte
}

static void hspi_duplex_quad(void)
{
    reset();
    soc_hspi_set_slave(hspi_slave, (void *)1);                              // ctx != NULL: answer data beats too
    // full duplex 16 bits, sent buffer is overwritten by what was received (hspi_cmd_write semantics)
    mem_st32(H(0x1C), (1u << 27) | 1u);
    mem_st32(H(0x20), 15u << 17);
    mem_st32(H(0x40), 0xFFFFu);
    mem_st32(H(0x18), 1u << 31);                                            // CLK_EQU_SYSCLK: 2 ticks/beat
    uint64_t t0 = E.tick;
    mem_st32(H(0x00), 1u << 18);
    E.tick = t0 + 32 + 13; soc_events();
    CHECK(!(mem_ld32(H(0x00)) & (1u << 18)));
    CHECK((mem_ld32(H(0x40)) & 0xFFFFu) == 0xAAAAu);
    // MOSI + MISO + DOUTDIN, 16 bits each: real silicon clocks 32 beats (MOSI phase, then MISO phase), not 16
    reset();
    soc_hspi_set_slave(hspi_slave, (void *)1);
    mem_st32(H(0x18), 1u << 31);
    mem_st32(H(0x1C), (1u << 27) | (1u << 28) | 1u);
    mem_st32(H(0x20), (15u << 17) | (15u << 8));
    t0 = E.tick;
    mem_st32(H(0x00), 1u << 18);
    E.tick = t0 + 32 * 2 + 13 - 1; CHECK(mem_ld32(H(0x00)) & (1u << 18));
    E.tick = t0 + 32 * 2 + 13;     CHECK(!(mem_ld32(H(0x00)) & (1u << 18)));
    // QUAD write: 32 bits = 8 beats of 4 bits; DIO/QIO flags widen the address too. Timing only, data goes to slave.
    reset();
    soc_hspi_set_slave(hspi_slave, NULL);
    mem_st32(H(0x18), 1u << 31);
    mem_st32(H(0x1C), (1u << 27) | (1u << 13));                             // MOSI + FWRITE_QUAD
    mem_st32(H(0x20), 31u << 17);
    mem_st32(H(0x40), 0xDEADBEEFu);
    t0 = E.tick;
    mem_st32(H(0x00), 1u << 18);
    // 1.5 clocks and 24 APB clocks after a four-line write (NodeMCU v3, issue #89), not 6.5 clocks
    E.tick = t0 + 8 * 2 + 3 + 48 - 1; CHECK(mem_ld32(H(0x00)) & (1u << 18));
    E.tick = t0 + 8 * 2 + 3 + 48;     CHECK(!(mem_ld32(H(0x00)) & (1u << 18)));
    soc_hspi_set_slave(NULL, NULL);
}

// LovyanGFX writes SPI_CMD (SPI_USR) first and the bit count in SPI_USER1 right after (`SPI1CMD = SPIBUSY; SPI1U1 = u1;`) and works on real
// boards, so the length written just after the start applies to that transfer; one written after the latch window belongs to the next one.
static void hspi_length_after_start(void)
{
    reset();
    soc_hspi_set_slave(hspi_slave, NULL);
    mem_st32(H(0x18), 1u << 31);
    mem_st32(H(0x1C), 1u << 27);                                            // MOSI only
    mem_st32(H(0x20), 7u << 17);                                            // 8 bits ...
    mem_st32(H(0x40), 0xA5A5A5A5u);
    slave_n = 0;
    mem_st32(H(0x00), 1u << 18);
    mem_st32(H(0x20), 31u << 17);                                           // ... changed to 32 right after the start
    CHECK(mem_ld32(H(0x00)) & (1u << 18));
    E.tick += 1000; soc_events();
    CHECK(slave_n == 32);
    CHECK(slave_log[0] == 1 && slave_log[1] == 0 && slave_log[7] == 1);     // 0xA5 first
    // written well after the start: too late for this transfer
    mem_st32(H(0x20), 7u << 17);
    slave_n = 0;
    mem_st32(H(0x00), 1u << 18);
    E.tick += 1000; soc_events();
    mem_st32(H(0x20), 31u << 17);
    CHECK(slave_n == 8);
    soc_hspi_set_slave(NULL, NULL);
}

// Four-line write on the pins, as captured on a NodeMCU v3 (issue #89).
#define MUX(o) (0x60000800u + (o))
#define GPIO_IN_REG 0x60000318u
static int line_level(int line) { static const int pin[4] = {13, 12, 10, 9}; gpio_eval(); return (int)(level_now >> pin[line] & 1); }
static int all_lines(void) { return line_level(0) | line_level(1) << 1 | line_level(2) << 2 | line_level(3) << 3; }
static void hspi_quad_pins(void)
{
    static const uint32_t mux[4] = {0x08, 0x04, 0x2C, 0x28}, gpio_bit[4] = {1u << 13, 1u << 12, 1u << 10, 1u << 9};
    for (int wp = 0; wp < 2; wp++) {
        reset();
        mem_st32(MUX(0x08), 2u << 4); mem_st32(MUX(0x04), 2u << 4);         // GPIO13, GPIO12: HSPID, HSPIQ
        mem_st32(MUX(0x2C), 1u << 8); mem_st32(MUX(0x28), 1u << 8);         // GPIO10, GPIO9: HSPIWP, HSPIHD
        mem_st32(MUX(0x0C), 2u << 4);                                       // GPIO14: HSPICLK
        mem_st32(H(0x08), 0);
        mem_st32(H(0x18), (63u << 12) | (31u << 6) | 63u);                  // 80 MHz / 64: 128 ticks per clock
        mem_st32(H(0x08), (uint32_t)wp << 21);                              // SPI_WP_REG
        mem_st32(H(0x1C), (1u << 27) | (1u << 13) | (1u << 11));            // MOSI, FWRITE_QUAD, top byte first
        mem_st32(H(0x20), 63u << 17);
        mem_st32(H(0x40), 0x84218421u); mem_st32(H(0x44), 0x95309530u);
        uint64_t t0 = E.tick;
        mem_st32(H(0x00), 1u << 18);
        for (int k = 0; k < 16; k++) {
            E.tick = t0 + (uint64_t)k * 128 + 32;
            CHECK(all_lines() == (int)((k < 8 ? 0x84218421u : 0x95309530u) >> (28 - 4 * (k & 7)) & 15));
            CHECK(!(level_now >> 14 & 1));                                  // clock low in the first half of a bit
            E.tick += 64; gpio_eval();
            CHECK(level_now >> 14 & 1);
            CHECK(!(mem_ld32(GPIO_IN_REG) & 0x7600));                       // and the chip itself sees nothing of all this
        }
        E.tick = t0 + 16 * 128 + 16;                                        // rest: IO0 0, IO1 0, IO2 = WP, IO3 1
        CHECK(all_lines() == (wp ? 12 : 8));
        E.tick = t0 + 16 * 128 + 5 * 160;                                   // IO1 has been let go: up
        CHECK(all_lines() == (wp ? 14 : 10));
        // A pin that is taken away from HSPI keeps its level for a moment: that is how the board looked at IO2
        for (int line = 0; line < 4; line++) {
            soc_events();
            mem_st32(H(0x00), 1u << 18);
            t0 = E.tick; E.tick = t0 + 16 * 128 + 16;
            uint32_t before = mem_ld32(MUX(mux[line]));
            mem_st32(MUX(mux[line]), 3u << 4);                              // GPIO input, no pull-up
            CHECK(!!(mem_ld32(GPIO_IN_REG) & gpio_bit[line]) == (line == 2 ? wp : line == 3));
            E.tick += 10 * 160; gpio_eval();                                // long enough for that to be over
            uint32_t floating = mem_ld32(GPIO_IN_REG) & gpio_bit[line];
            mem_st32(MUX(mux[line]), 1u << 4);                              // from another function there is no HSPI level to keep
            mem_st32(MUX(mux[line]), 3u << 4);
            CHECK((mem_ld32(GPIO_IN_REG) & gpio_bit[line]) == floating);
            mem_st32(MUX(mux[line]), before);
            E.tick += 1000 * 160; soc_events();
        }
    }
}

// Pins that are not on their GPIO function read 0 in GPIO_IN; function 2 of GPIO4 and GPIO5 drives 0 (NodeMCU v3 pin scan, issue #89).
static void gpio_in_other_functions(void)
{
    static const struct { int pin; uint32_t mux, gpio; } p[] = {{4, 0x3C, 0}, {5, 0x40, 0}, {0, 0x34, 0}, {2, 0x38, 0}, {3, 0x14, 3}};
    for (int lax = 0; lax < 2; lax++) {
        reset();
        E.lax_gpio_in = lax;
        for (unsigned i = 0; i < sizeof p / sizeof p[0]; i++)
            for (uint32_t f = 0; f < 8; f++) {
                mem_st32(MUX(p[i].mux), (f & 3) << 4 | (f & 4) << 6 | 0x80);
                int in = (int)(mem_ld32(GPIO_IN_REG) >> p[i].pin & 1);
                if (f == p[i].gpio) CHECK(in == 1);
                else if (!lax) CHECK(in == 0);
                if (p[i].pin >= 4 && f == 2) CHECK(!(level_now >> p[i].pin & 1));
            }
    }
}

int main(void)
{
    uart_rx(); uart_rx_needs_u0rxd(); uart_tx(); uart_loopback(); uart_errors(); uart_break_flow_autobaud(); timers(); timer_int_enables(); clock_model(); gpio(); sigma_delta(); flash_bounds(); chip_identity();
    hspi_read_and_timing(); hspi_length_after_start(); hspi_duplex_quad(); hspi_quad_pins(); gpio_in_other_functions();
    printf("peripherals: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
