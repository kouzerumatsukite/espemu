// esp32emu glue: peripheral library devices behind x32_peri_read/write, events at XE.tick, interrupts into X.intpend, clock sync.
#include "esp32.h"
#include "x32_internal.h"
#include "dev32.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #e); failures++; } } while (0)

static void advance(uint64_t cycles)               // run the clock without a CPU, polling devices like x32_run does
{
    uint64_t end = XE.cycles + cycles;
    while (XE.cycles < end) {
        uint64_t step = end - XE.cycles;
        if (x32_dev_due != UINT64_MAX && x32_dev_due > XE.tick) {
            uint64_t c = (x32_dev_due - XE.tick + XE.tpc - 1) / XE.tpc;
            if (c < step) step = c;
        }
        XE.cycles += step; XE.tick += step * XE.tpc; x32_now = XE.cycles;
        if (XE.tick >= x32_dev_due) x32_dev_poll();
    }
}

int main(void)
{
    x32_quiet = 1;
    XE.xtal_mhz = 40;
    x32_set_clock(80, 80);
    x32_peri_reset();
    CHECK(XE.cpu_mhz == 80 && XE.apb_mhz == 80);

    // clock switch through DPORT_CPU_PER_CONF
    x32_peri_write(0x3FF0003Cu, 2, 0);
    CHECK(XE.cpu_mhz == 240 && XE.apb_mhz == 80);
    x32_peri_write(0x3FF0003Cu, 0, 0);
    CHECK(XE.cpu_mhz == 80);

    // timer group 0, timer 0: alarm after 100 us raises source 14 on CPU line 9 (PRO map write routes it)
    x32_peri_write(0x3FF00104u + 4 * 14, 9, 0);
    X.intenable = 1u << 9;
    x32_peri_write(0x3FF5F000u + 0x98, 1, 0);                                       // INT_ENA T0
    x32_peri_write(0x3FF5F000u + 0x10, 80000, 0);                                   // alarm at 80000 counts = 1 ms at divider 1
    x32_peri_write(0x3FF5F000u + 0x00, (1u << 31) | (1u << 30) | (1u << 13) | (1u << 11) | (1u << 10), 0);
    advance(80 * 900);
    CHECK(!(X.intpend & (1u << 9)));
    advance(80 * 120);
    CHECK(X.intpend & (1u << 9));
    CHECK(x32_peri_read(0x3FF5F000u + 0xA0, 0) == 1);
    x32_peri_write(0x3FF5F000u + 0xA4, 1, 0);
    CHECK(!(X.intpend & (1u << 9)));

    // Interrupt matrix per core: the same source goes to PRO line 5 and APP line 7 through their own maps
    // (software interrupt FROM_CPU_INTR0 is source 24 at DPORT 0x0DC).
    x32_peri_write(0x3FF00104u + 4 * 24, 5, 0);
    x32_peri_write(0x3FF00218u + 4 * 24, 7, 0);
    uint32_t *app_ip = x32_core_intpend(1);
    x32_peri_write(0x3FF000DCu, 1, 0);
    CHECK(X.intpend & (1u << 5));
    CHECK(*app_ip & (1u << 7));
    CHECK(!(X.intpend & (1u << 7)) && !(*app_ip & (1u << 5)));
    x32_peri_write(0x3FF000DCu, 0, 0);
    CHECK(!(X.intpend & (1u << 5)) && !(*app_ip & (1u << 7)));
    x32_peri_write(0x3FF00218u + 4 * 24, 9, 0);                                      // remapping the APP side moves only the APP line
    x32_peri_write(0x3FF000DCu, 1, 0);
    CHECK((X.intpend & (1u << 5)) && (*app_ip & (1u << 9)) && !(*app_ip & (1u << 7)));
    x32_peri_write(0x3FF000DCu, 0, 0);

    // UART0 TX byte reaches the output hook's stream; the TX FIFO counter follows the baud rate
    char buf[16] = ""; FILE *f = fmemopen(buf, sizeof buf, "w"); x32_uart_out = f;
    x32_uart_tx('Q'); fflush(f);
    CHECK(buf[0] == 'Q');
    CHECK(((x32_peri_read(0x3FF40000u + 0x1C, 0) >> 16) & 0xFF) == 1);
    advance(80 * 120);                                                               // 10 bits at 115200 baud = 87 us
    CHECK(((x32_peri_read(0x3FF40000u + 0x1C, 0) >> 16) & 0xFF) == 0);
    fclose(f);

    // GPIO input reads high until driven; output through GPIO_OUT
    CHECK(((x32_peri_read(0x3FF4403Cu, 0) >> 5) & 1) == 1);
    x32_peri_write(0x3FF44024u, 1u << 5, 0);                                         // ENABLE_W1TS
    x32_peri_write(0x3FF4400Cu, 1u << 5, 0);                                         // OUT_W1TC
    CHECK(((x32_peri_read(0x3FF4403Cu, 0) >> 5) & 1) == 0);

    // RTC_CNTL read costs more than a plain APB read
    uint32_t cost = 0;
    x32_load(0x3FF48034u, 4, 0, &cost);
    uint32_t c_apb = 0; x32_load(0x3FF40014u, 4, 0, &c_apb);
    CHECK(cost > c_apb);

    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    puts("esp32 glue tests ok");
    return 0;
}
