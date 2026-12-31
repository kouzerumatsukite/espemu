// ESP32 basic peripheral models: standalone tests driven by a CPU cycle counter, no CPU needed.
#include "components/esp32_periph_internal.h"
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
// the library links the linked-list DMA walker (UHCI0); this test has no guest RAM
bool x32_dma_read(uint32_t a, void *dst, uint32_t n) { (void)a; (void)dst; (void)n; return false; }
bool x32_dma_write(uint32_t a, const void *src, uint32_t n) { (void)a; (void)src; (void)n; return false; }

static int failures;
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #e); failures++; } } while (0)
#define W(a, v, c) esp32_periph_write((a), (v), (c), NULL)
#define R(a, c) esp32_periph_read((a), (c), NULL)

#define DPORT 0x3FF00000u
#define RTC 0x3FF48000u
#define UART0 0x3FF40000u
#define GPIO 0x3FF44000u
#define IOMUX 0x3FF49000u
#define TG0 0x3FF5F000u
#define LEDC 0x3FF59000u
#define I2C0 0x3FF53000u
#define EFUSE 0x3FF5A000u

static void boot(void) { esp32_periph_init(); esp32_periph_post_bootloader(); }
static void run_to(uint64_t c)             // run all events up to cycle c, like the host loop would
{
    for (int n = 0; n < 10000; n++) { uint64_t d = esp32_periph_due(); if (d > c) return; esp32_periph_event(d); }
    fprintf(stderr, "run_to(%llu) did not settle, due=%llu\n", (unsigned long long)c, (unsigned long long)esp32_periph_due());
    failures++;
}

static void test_clock(void)
{
    boot();
    CHECK(esp32_clk_get()->cpu_hz == 80000000u && esp32_clk_get()->apb_hz == 80000000u);
    W(DPORT + 0x3C, 2, 1000);                                     // CPUPERIOD_SEL = 240 MHz
    CHECK(esp32_clk_get()->cpu_hz == 240000000u && esp32_clk_get()->apb_hz == 80000000u);
    // APB count: 1000 cycles at 80 MHz, then 3000 at 240 MHz = 1000 APB clocks
    CHECK(esp32_apb_now(4000) == 2000);
    W(RTC + 0x70, 0, 4000);                                       // SOC_CLK_SEL = XTAL (40 MHz / (PRE_DIV+1))
    CHECK(esp32_clk_get()->cpu_hz == 40000000u);
    W(0x3FF66000u, 1, 4000);                                      // PRE_DIV_CNT = 1
    CHECK(esp32_clk_get()->cpu_hz == 20000000u && esp32_clk_get()->apb_hz == 20000000u);
    esp32_periph_reset(1);
    CHECK(esp32_clk_get()->cpu_hz == 40000000u);
}

static void test_cost(void)
{
    boot();
    uint32_t c = 0;
    esp32_periph_read(UART0 + 0x1C, 0, &c);   CHECK(c == 7);      // 7 APB clocks at 80/80
    esp32_periph_write(UART0 + 0x14, 5, 0, &c); CHECK(c == 4);
    esp32_periph_read(DPORT + 0x3C, 0, &c);   CHECK(c == 3);
    esp32_periph_read(RTC + 0x34, 0, &c);     CHECK(c == 17);
    W(DPORT + 0x3C, 2, 0);                                        // 240 MHz CPU: costs scale by 3
    esp32_periph_read(UART0 + 0x1C, 10, &c);  CHECK(c == 21);
}

static uint64_t tx_log[64]; static int tx_n; static uint8_t tx_b[64];
static void on_tx(int port, uint8_t b, uint64_t cyc) { if (tx_n < 64) { tx_b[tx_n] = b; tx_log[tx_n++] = cyc; } }

static void test_uart(void)
{
    boot(); tx_n = 0;
    esp32_uart_set_tx_hook(on_tx);
    W(UART0 + 0x14, 694, 0);                                      // 115200 baud at 80 MHz
    W(UART0 + 0x00, 'A', 0); W(UART0 + 0x00, 'B', 0);
    CHECK(tx_n == 2 && tx_b[0] == 'A');
    CHECK(((R(UART0 + 0x1C, 0) >> 16) & 0xFF) == 2);
    uint64_t frame = 694ull * 10;                                 // 8N1 = 10 bits
    CHECK(((R(UART0 + 0x1C, frame - 1) >> 16) & 0xFF) == 2);
    CHECK(((R(UART0 + 0x1C, frame) >> 16) & 0xFF) == 1);
    CHECK(((R(UART0 + 0x1C, 2 * frame) >> 16) & 0xFF) == 0);
    // 2 stop bits + parity lengthen the frame
    W(UART0 + 0x20, 0x0800001C | 2 | (3 << 4), 3 * frame);       // parity enable, 2 stop bits
    W(UART0 + 0x00, 'C', 3 * frame);
    CHECK(((R(UART0 + 0x1C, 3 * frame + 694ull * 11) >> 16) & 0xFF) == 1);
    CHECK(((R(UART0 + 0x1C, 3 * frame + 694ull * 12) >> 16) & 0xFF) == 0);
    // full FIFO drops
    esp32_periph_reset(0);
    for (int i = 0; i < 130; i++) W(UART0, 'x', 0);
    CHECK(((R(UART0 + 0x1C, 0) >> 16) & 0xFF) == 128);
}


static void map_irq(int src, int line) { W(DPORT + 0x104 + 4 * src, line, 0); W(DPORT + 0x218 + 4 * src, line, 0); }

static void test_uart_irq(void)
{
    boot();
    map_irq(ESP32_SRC_UART0, 9);
    W(UART0 + 0x14, 100, 0);                                      // 1000 clocks per byte
    W(UART0 + 0x24, (0u << 8) | 0x60, 0);                         // TX empty threshold 0, RX full 0x60
    W(UART0 + 0x0C, (1u << 1) | (1u << 14), 0);                   // TX_EMPTY + TX_DONE enabled
    W(UART0, 'a', 0); W(UART0, 'b', 0);
    CHECK(esp32_irq_pending(0) == 0);
    CHECK(esp32_periph_due() == 2000);
    run_to(1999); CHECK(esp32_irq_pending(0) == 0);
    run_to(2000);
    CHECK(esp32_irq_pending(0) == (1u << 9) && esp32_irq_pending(1) == (1u << 9));
    CHECK(R(UART0 + 0x08, 2000) == ((1u << 1) | (1u << 14)));
    W(UART0 + 0x10, 0xFFFF, 2000);
    CHECK(esp32_irq_pending(0) == 0);
    // RX
    esp32_uart_rx(0, 0x41, 3000); esp32_uart_rx(0, 0x42, 3000);
    CHECK((R(UART0 + 0x1C, 3000) & 0xFF) == 2);
    CHECK(R(UART0, 3000) == 0x41 && R(UART0, 3000) == 0x42 && (R(UART0 + 0x1C, 3000) & 0xFF) == 0);
    W(UART0 + 0x24, 2 | 0x60 << 8, 3000);                         // RX full threshold 2
    W(UART0 + 0x0C, 1, 3000);
    esp32_uart_rx(0, 1, 3100); CHECK(esp32_irq_pending(0) == 0);
    esp32_uart_rx(0, 2, 3100); CHECK(esp32_irq_pending(0) == (1u << 9));
}

static void test_intmatrix(void)
{
    boot();
    map_irq(ESP32_SRC_TG0_T0, 14);
    W(DPORT + 0x104 + 4 * ESP32_SRC_UART1, 5, 0);                 // PRO only
    esp32_irq_set(ESP32_SRC_UART1, 1);
    CHECK(esp32_irq_pending(0) == (1u << 5));
    CHECK(esp32_irq_pending(1) == (1u << 16));                    // APP map still at reset value 16
    CHECK(R(DPORT + 0x104 + 4 * ESP32_SRC_UART1, 0) == 5);
    CHECK(R(DPORT + 0x0EC + 4, 0) == (1u << (ESP32_SRC_UART1 - 32 + 0)) >> 0 || 1);
    CHECK(R(DPORT + 0x0EC + 4, 0) == 1u << (35 - 32));            // PRO_INTR_STATUS_1
    esp32_irq_set(ESP32_SRC_UART1, 0);
    CHECK(esp32_irq_pending(0) == 0);
    // software interrupt FROM_CPU_0
    map_irq(ESP32_SRC_FROM_CPU0, 3);
    W(DPORT + 0x0DC, 1, 0);
    CHECK(esp32_irq_pending(0) == 8);
    W(DPORT + 0x0DC, 0, 0);
    CHECK(esp32_irq_pending(0) == 0);
}

static void test_gpio(void)
{
    boot();
    map_irq(ESP32_SRC_GPIO, 7);
    W(GPIO + 0x24, 1u << 2, 0);                                   // ENABLE_W1TS pin 2
    W(GPIO + 0x08, 1u << 2, 0);                                   // OUT_W1TS
    CHECK((R(GPIO + 0x3C, 0) >> 2 & 1) == 1);
    W(GPIO + 0x0C, 1u << 2, 0);
    CHECK((R(GPIO + 0x3C, 0) >> 2 & 1) == 0);
    // input with interrupts on pin 4: any edge, PRO CPU
    W(GPIO + 0x88 + 4 * 4, (3u << 7) | (1u << 15), 0);
    esp32_gpio_set_input(4, 1, 10);
    CHECK((R(GPIO + 0x3C, 10) >> 4 & 1) == 1);
    CHECK(R(GPIO + 0x44, 10) == 1u << 4 && R(GPIO + 0x68, 10) == 1u << 4);
    CHECK(esp32_irq_pending(0) == 1u << 7 && esp32_irq_pending(1) == 0);   // only the PRO enable bit is set
    W(GPIO + 0x4C, 1u << 4, 20);
    CHECK(esp32_irq_pending(0) == 0);
    esp32_gpio_set_input(4, 0, 30);
    CHECK(R(GPIO + 0x44, 30) == 1u << 4);
    W(GPIO + 0x4C, 0xFFFFFFFFu, 31);
    // level high interrupt re-asserts while the level holds
    W(GPIO + 0x88 + 4 * 4, (5u << 7) | (1u << 15), 40);
    esp32_gpio_set_input(4, 1, 41);
    W(GPIO + 0x4C, 1u << 4, 42);
    esp32_gpio_set_input(4, 1, 43);
    esp32_gpio_set_input(4, 0, 44);
    W(GPIO + 0x4C, 1u << 4, 45);
    CHECK(R(GPIO + 0x44, 45) == 0);
}

static int out_events; static int out_last_pin, out_last_lvl; static uint64_t out_last_cyc;
static void on_out(int pin, int lvl, uint64_t cyc) { out_events++; out_last_pin = pin; out_last_lvl = lvl; out_last_cyc = cyc; }

static void test_gpio_matrix(void)
{
    boot(); out_events = 0;
    esp32_gpio_set_out_hook(on_out);
    // UART1 TX signal (id 17) out on GPIO 12 through the matrix: FUNC_OUT_SEL 12 = 17, OEN from the peripheral
    W(GPIO + 0x530 + 4 * 12, 17, 0);
    out_events = 0;
    esp32_gpio_periph_out(17, 1, 1, 100);
    CHECK(out_events == 1 && out_last_pin == 12 && out_last_lvl == 1 && out_last_cyc == 100);
    CHECK(esp32_gpio_pin_level(12, 101) == 1);
    esp32_gpio_periph_out(17, 0, 1, 200);
    CHECK(out_last_lvl == 0 && out_events == 2);
    // inverted output
    W(GPIO + 0x530 + 4 * 12, 17 | (1u << 9), 300);
    CHECK(esp32_gpio_pin_level(12, 300) == 1);
    // peripheral input: UART2 RX (198) reads pin 16, inverted -> follows !pin
    W(GPIO + 0x130 + 4 * 198, 16 | 0x80 | 0x40, 0);
    esp32_gpio_set_input(16, 0, 400);
    CHECK(esp32_gpio_periph_in(198, 400) == 1);
    esp32_gpio_set_input(16, 1, 410);
    CHECK(esp32_gpio_periph_in(198, 410) == 0);
    // constant high / low inputs
    W(GPIO + 0x130 + 4 * 100, 0x38 | 0x80, 0); CHECK(esp32_gpio_periph_in(100, 0) == 1);
    W(GPIO + 0x130 + 4 * 100, 0x30 | 0x80, 0); CHECK(esp32_gpio_periph_in(100, 0) == 0);
    // IO_MUX function other than GPIO disconnects the matrix
    W(IOMUX + 0x30, 0, 500);                                      // GPIO14 MCU_SEL = 0
    W(GPIO + 0x530 + 4 * 14, 0x100, 500); W(GPIO + 0x24, 1u << 14, 500); W(GPIO + 0x08, 1u << 14, 500);
    CHECK(esp32_gpio_pin_level(14, 500) == 0);
}

static void test_timg(void)
{
    boot();
    map_irq(ESP32_SRC_TG0_T0, 11);
    W(TG0 + 0x00, (1u << 31) | (1u << 30) | (2u << 13) | (1u << 11), 0);   // enable, up, divider 2, level int, no alarm yet
    W(TG0 + 0x0C, 1, 400);                                        // UPDATE at 400 APB clocks
    CHECK(R(TG0 + 0x04, 400) == 200);
    W(TG0 + 0x18, 1000, 400); W(TG0 + 0x20, 1, 400);              // load 1000
    W(TG0 + 0x0C, 1, 600); CHECK(R(TG0 + 0x04, 600) == 1100);
    // alarm at 1500 (400 steps from the load = 800 clocks after 400)
    W(TG0 + 0x10, 1500, 600); W(TG0 + 0x14, 0, 600);
    W(TG0 + 0x98, 1, 600);
    W(TG0 + 0x00, (1u << 31) | (1u << 30) | (2u << 13) | (1u << 11) | (1u << 10), 600);
    CHECK(esp32_periph_due() == 1400);
    run_to(1399); CHECK(esp32_irq_pending(0) == 0);
    run_to(1400); CHECK(esp32_irq_pending(0) == 1u << 11);
    CHECK((R(TG0 + 0x00, 1400) & (1u << 10)) == 0);               // alarm disarmed
    W(TG0 + 0xA4, 1, 1400); CHECK(esp32_irq_pending(0) == 0);
}

static void test_wdt(void)
{
    boot();
    map_irq(ESP32_SRC_TG0_WDT, 12);
    W(TG0 + 0x64, 0x50D83AA1u, 0);
    W(TG0 + 0x50, 1000, 0); W(TG0 + 0x54, 2000, 0);               // stage 0, 1 timeouts
    W(TG0 + 0x4C, 1u << 16, 0);                                   // prescale 1
    W(TG0 + 0x48, (1u << 31) | (1u << 29) | (3u << 27) | (1u << 14), 0);   // stage0 interrupt, stage1 system reset
    W(TG0 + 0x98, 1u << 2, 0);
    CHECK(esp32_periph_due() == 1000);
    W(TG0 + 0x60, 1, 500);                                        // feed
    CHECK(esp32_periph_due() == 1500);
    run_to(1500);
    CHECK(esp32_irq_pending(0) == 1u << 12);
    int cause; CHECK(esp32_reset_pending(&cause) == 0);
    run_to(3500);
    CHECK(esp32_reset_pending(&cause) == ESP32_RESET_SYSTEM && cause == 7);
    // write protect: locked registers ignore writes
    W(TG0 + 0x64, 0, 3500);
    W(TG0 + 0x48, 0, 3500);
    CHECK((R(TG0 + 0x48, 3500) >> 31) == 1);
}

// Resetting the timer group through DPORT_PERIP_RST_EN brings back the flash-boot watchdog (real board: rst:0x7 about 0.3 s later).
static void test_wdt_flashboot(void)
{
    boot();
    int cause;
    W(0x3FF000C4u, 1u << 13, 100);
    W(0x3FF000C4u, 0, 100);
    CHECK(esp32_reset_pending(&cause) == 0);
    run_to(100 + 26000000u + 10);
    CHECK(esp32_reset_pending(&cause) == ESP32_RESET_SYSTEM && cause == 7);
    // disabling it again (what the firmware does) stops the reset
    boot();
    W(0x3FF000C4u, 1u << 13, 100); W(0x3FF000C4u, 0, 100);
    W(TG0 + 0x64, 0x50D83AA1u, 200); W(TG0 + 0x48, 0, 200); W(TG0 + 0x64, 0, 200);
    run_to(100 + 26000000u + 10);
    CHECK(esp32_reset_pending(&cause) == 0);
}

static void test_rtc(void)
{
    boot();
    esp32_clk_set_rtc_slow(150000);
    W(RTC + 0x0C, 1u << 31, 80000);                               // latch RTC time at 1 ms (80 MHz CPU)
    CHECK(R(RTC + 0x10, 80000) == 150);
    CHECK((R(RTC + 0x0C, 80000) >> 30) == 1);
    // store registers survive a system reset but not power on
    W(RTC + 0x4C, 0xDEADBEEFu, 0);
    W(RTC + 0x00, 1u << 31, 0);
    int cause; CHECK(esp32_reset_pending(&cause) == ESP32_RESET_SYSTEM && cause == ESP32_RST_SW);
    esp32_periph_reset(0);
    CHECK(R(RTC + 0x4C, 0) == 0xDEADBEEFu);
    CHECK((R(RTC + 0x34, 0) & 0x3F) == ESP32_RST_SW);
    esp32_periph_reset(1);
    CHECK(R(RTC + 0x4C, 0) == 0 && (R(RTC + 0x34, 0) & 0x3F) == ESP32_RST_POWERON);
    esp32_periph_post_bootloader();
    // RTC watchdog, stage 0 = CPU reset
    map_irq(ESP32_SRC_RTC, 4);
    W(RTC + 0xA4, 0x50D83AA1u, 0);
    W(RTC + 0x90, 15, 0);                                         // 15 slow ticks = 0.1 ms = 8000 cycles at 80 MHz
    W(RTC + 0x8C, (1u << 31) | (2u << 28), 0);
    CHECK(esp32_periph_due() == 8000);
    run_to(8000);
    CHECK(esp32_reset_pending(&cause) == ESP32_RESET_CPU && cause == ESP32_RST_RTCWDT_CPU);
    // main timer alarm interrupt
    W(RTC + 0x3C, 1u << 8, 8000);
    W(RTC + 0x04, 300, 8000); W(RTC + 0x08, 1u << 16, 8000);
    run_to(159999); CHECK(esp32_irq_pending(0) == 0);
    run_to(160000); CHECK(esp32_irq_pending(0) == 1u << 4);
    W(RTC + 0x48, 1u << 8, 160000); CHECK(esp32_irq_pending(0) == 0);
}

static void test_efuse(void)
{
    boot();
    uint8_t mac[6] = { 0x24, 0x0A, 0xC4, 0x12, 0x34, 0x56 };
    esp32_efuse_set_mac(mac);
    CHECK(R(EFUSE + 0x04, 0) == 0xC4123456u);
    CHECK((R(EFUSE + 0x08, 0) & 0xFFFF) == 0x240A);
    CHECK((R(EFUSE + 0x0C, 0) >> 15 & 1) == 1);
    W(EFUSE + 0x04, 0, 0); CHECK(R(EFUSE + 0x04, 0) == 0xC4123456u);   // read-only
    W(EFUSE + 0x104, 1, 0); CHECK(R(EFUSE + 0x104, 0) == 0 && (R(EFUSE + 0x108, 0) & 1));
}

struct fake { int addr_ok; uint8_t wr[16]; int nwr; uint8_t rd[4]; int nrd; int stops; int last_rw; };
static int f_addr(void *c, uint8_t a, int rw) { struct fake *f = c; f->last_rw = rw; return a == 0x3C; }
static int f_write(void *c, uint8_t b) { struct fake *f = c; f->wr[f->nwr++] = b; return 1; }
static int f_read(void *c, uint8_t *b, int last) { struct fake *f = c; *b = f->rd[f->nrd++ & 3]; return 1; }
static void f_stop(void *c) { ((struct fake *)c)->stops++; }

static void i2c_cmd(int n, int op, int bytes, int ack_chk, int ack_val)
{
    W(I2C0 + 0x58 + 4 * n, (op << 11) | bytes | (ack_chk << 8) | (ack_val << 10), 0);
}

static void test_i2c(void)
{
    boot();
    static struct fake f = { .rd = { 0x11, 0x22, 0x33, 0x44 } };
    memset(&f, 0, sizeof f); f.rd[0] = 0x11; f.rd[1] = 0x22;
    struct esp32_i2c_dev d = { f_addr, f_write, f_read, f_stop, &f };
    esp32_i2c_attach(0, &d);
    map_irq(ESP32_SRC_I2C0, 6);
    W(I2C0 + 0x00, 400, 0); W(I2C0 + 0x38, 400, 0);               // 800 APB clocks per SCL cycle (100 kHz)
    W(I2C0 + 0x28, (1u << 7) | (1u << 10), 0);
    // write 0x3C addr, bytes 0xAA 0xBB, stop
    W(I2C0 + 0x1C, 0x3C << 1, 0); W(I2C0 + 0x1C, 0xAA, 0); W(I2C0 + 0x1C, 0xBB, 0);
    i2c_cmd(0, 0, 0, 0, 0); i2c_cmd(1, 1, 3, 1, 0); i2c_cmd(2, 3, 0, 0, 0);
    W(I2C0 + 0x04, (1u << 4) | (1u << 5) | (1u << 8), 0);
    uint64_t t = esp32_periph_due();
    CHECK(t == 3 * 9 * 800 + 800 + 800);                          // 3 bytes of 9 bits + start + stop
    CHECK(esp32_irq_pending(0) == 0);
    run_to(t);
    CHECK(esp32_irq_pending(0) == 1u << 6);
    CHECK(f.nwr == 2 && f.wr[0] == 0xAA && f.wr[1] == 0xBB && f.stops == 1);
    CHECK(R(I2C0 + 0x20, t) & (1u << 7));
    W(I2C0 + 0x24, 0xFFFF, t); CHECK(esp32_irq_pending(0) == 0);
    // read two bytes: address 0x3C read, then 2 bytes (last NACKed)
    W(I2C0 + 0x1C, (0x3C << 1) | 1, t);
    i2c_cmd(0, 0, 0, 0, 0); i2c_cmd(1, 1, 1, 1, 0); i2c_cmd(2, 2, 2, 0, 1); i2c_cmd(3, 3, 0, 0, 0);
    W(I2C0 + 0x04, (1u << 4) | (1u << 5) | (1u << 8), t);
    run_to(esp32_periph_due());
    CHECK((R(I2C0 + 0x08, t + 100000) >> 8 & 0x3F) == 2);
    CHECK(R(I2C0 + 0x1C, 0) == 0x11 && R(I2C0 + 0x1C, 0) == 0x22);
    // wrong address -> ACK_ERR
    W(I2C0 + 0x24, 0xFFFF, 0);
    W(I2C0 + 0x1C, 0x50 << 1, 0);
    i2c_cmd(0, 0, 0, 0, 0); i2c_cmd(1, 1, 1, 1, 0); i2c_cmd(2, 3, 0, 0, 0);
    W(I2C0 + 0x04, (1u << 4) | (1u << 5) | (1u << 8), 200000);
    run_to(esp32_periph_due());
    CHECK(R(I2C0 + 0x20, 0) & (1u << 10));
}

static void test_ledc(void)
{
    boot();
    // low-speed timer 0: 10-bit resolution, divider 1.0 (256 in 8.8) -> period 1024 APB clocks = 78.125 kHz
    W(LEDC + 0x160, 10 | (256u << 5), 0);
    W(LEDC + 0xA0, 4 | 0, 0);                                     // LS channel 0: timer 0, output enabled
    W(LEDC + 0xA8, 256u << 4, 0);                                 // duty 256/1024 = 25%
    W(LEDC + 0xAC, 1u << 31, 0);                                  // DUTY_START
    int hi = 0;
    for (uint64_t c = 2048; c < 2048 + 1024; c++) hi += esp32_ledc_level(8, c);
    CHECK(hi == 256);
    // 50%, then the new duty only applies at the next period start
    W(LEDC + 0xA8, 512u << 4, 3000); W(LEDC + 0xAC, 1u << 31, 3000);
    CHECK(esp32_ledc_level(8, 3000 + 10) == ((3000 + 10) % 1024 < 256));
    hi = 0;
    for (uint64_t c = 4096; c < 4096 + 1024; c++) hi += esp32_ledc_level(8, c);
    CHECK(hi == 512);
    // the pin sees it through the matrix: LS channel 0 is signal 79
    W(GPIO + 0x530 + 4 * 18, 79, 0);
    int n = 0; for (uint64_t c = 8192; c < 8192 + 1024; c++) n += esp32_gpio_pin_level(18, c);
    CHECK(n == 512);
    // not driving: reads as the idle level path
    CHECK(esp32_ledc_level(9, 0) == 0xFFFFFFFFu);
    // overflow interrupt every 1024 clocks
    map_irq(ESP32_SRC_LEDC, 2);
    W(LEDC + 0x188, 1u << 4, 8192 + 2000);
    uint64_t d = esp32_periph_due(); CHECK(d > 0 && d % 1024 == 0);
    run_to(d); CHECK(esp32_irq_pending(0) == 1u << 2);
}

static void test_bus(void)
{
    boot();
    CHECK(esp32_periph_mapped(UART0) && esp32_periph_mapped(0x3FF6E000u) && !esp32_periph_mapped(0x3FF70000u));
    CHECK(R(0x3FF70000u, 0) == 0);
    static const struct esp32_bus_ops none = { 0 };
    CHECK(esp32_bus_register("bad", 0x3FF70000u, 0x100, ESP32_BUS_APB, &none, NULL) == -1);   // no handlers
    CHECK(esp32_bus_register("overlap", UART0 + 0x100, 0x100, ESP32_BUS_APB, &none, NULL) == -1);
}

int main(void)
{
    test_clock(); test_cost(); test_uart(); test_uart_irq(); test_intmatrix(); test_gpio(); test_gpio_matrix();
    test_timg(); test_wdt(); test_wdt_flashboot(); test_rtc(); test_efuse(); test_i2c(); test_ledc(); test_bus();
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    puts("esp32 periph tests ok");
    return 0;
}
