/* HyperRAM driver, see hram.h and fpga/rtl/hram_ctrl.v. */
#include "hram.h"
#include "hw.h"
#include "timer.h"
#include "uart.h"

#define CFG_RUN         (1u << 8)
#define CFG_WLAT(n)     ((uint32_t)(n) & 0x1Fu)

static uint32_t cur_wlat;

static void set_cfg(uint32_t wlat)
{
    cur_wlat = wlat;
    HRAM_CFG = CFG_RUN | CFG_WLAT(wlat);
}

static void wr32(uint32_t a, uint32_t v)
{
    HRAM_ADDR = a;
    HRAM_DATA = v;
}

static uint32_t rd32(uint32_t a)
{
    HRAM_ADDR = a;
    return HRAM_DATA;
}

/* The write latency (CK cycles between command and data) depends on the
 * device's configuration register and on how the latency is counted, so it
 * is found by trying: with the right value every pattern reads back intact,
 * with a wrong one the data lands shifted by whole words or not at all. */
static int latency_ok(void)
{
    static const uint32_t pat[4] = { 0x11223344u, 0xA5C3E1F0u, 0x0F1E2D3Cu, 0xDEADBEEFu };
    for (int k = 0; k < 2; k++) {               /* two areas, opposite data */
        uint32_t base = k ? 0x7FFF00u : 0x000100u;
        for (int i = 0; i < 4; i++) wr32(base + 4u * (uint32_t)i, 0u);
        for (int i = 0; i < 4; i++) wr32(base + 4u * (uint32_t)i, k ? ~pat[i] : pat[i]);
        for (int i = 0; i < 4; i++)
            if (rd32(base + 4u * (uint32_t)i) != (k ? ~pat[i] : pat[i]))
                return 0;
    }
    return 1;
}

int hram_init(void)
{
    if (HRAM_ID != HRAM_ID_VALUE) {
        uart_puts("HRAM: controller missing\n");
        return -1;
    }
    HRAM_CFG = CFG_WLAT(12);            /* RESET# low */
    delay_ms(1);
    set_cfg(12);
    delay_ms(1);                        /* tVCS 150 us after reset/power-up */

    uint32_t first = 0, n_ok = 0;
    for (uint32_t w = 2; w <= 30; w++) {
        set_cfg(w);
        if (latency_ok()) {
            if (!n_ok) first = w;
            n_ok++;
        }
    }
    uint32_t st = HRAM_CFG;
    uart_puts("HRAM: read data at slot ");
    uart_putdec((int32_t)((st >> 16) & 0x3Fu));
    uart_puts(st & (1u << 23) ? ", 2x latency" : ", 1x latency");
    uart_puts(", read timeouts ");
    uart_putdec((int32_t)(st >> 24));
    uart_puts("\n");
    if (!n_ok) {
        uart_puts("HRAM: no working write latency\n");
        set_cfg(12);
        return -2;
    }
    uart_puts("HRAM: write latency ");
    uart_putdec((int32_t)first);
    uart_puts(" CK (");
    uart_putdec((int32_t)n_ok);
    uart_puts(" value(s) passed)\n");
    set_cfg(first);
    return n_ok == 1 ? 0 : 1;           /* 1: ambiguous, but usable */
}

void hram_read(uint32_t addr, void *buf, uint32_t len)
{
    uint8_t *p = buf;
    uint32_t skip = addr & 3u;
    if (!len)
        return;
    HRAM_ADDR = addr & ~3u;
    if (!skip && !((uint32_t)p & 3u)) {
        while (len >= 4u) {             /* fast path: aligned words */
            *(uint32_t *)(void *)p = HRAM_DATA;
            p += 4;
            len -= 4u;
        }
    }
    while (len) {
        uint32_t w = HRAM_DATA;
        for (uint32_t i = skip; i < 4u && len; i++, len--)
            *p++ = (uint8_t)(w >> (8u * i));
        skip = 0;
    }
}

void hram_write(uint32_t addr, const void *buf, uint32_t len)
{
    const uint8_t *p = buf;
    while (len) {
        uint32_t a = addr & ~3u, off = addr & 3u;
        uint32_t n = 4u - off;
        if (n > len) n = len;
        uint32_t w;
        if (off || n < 4u) {
            w = rd32(a);                /* partial word: read-modify-write */
        } else {
            w = 0;
        }
        for (uint32_t i = 0; i < n; i++) {
            uint32_t sh = 8u * (off + i);
            w = (w & ~(0xFFu << sh)) | ((uint32_t)p[i] << sh);
        }
        wr32(a, w);
        p += n;
        addr += n;
        len -= n;
    }
}

uint32_t hram_test(uint32_t len)
{
    uint32_t err = 0;
    HRAM_ADDR = 0;
    for (uint32_t a = 0; a < len; a += 4u)
        HRAM_DATA = a * 2654435761u;        /* address-dependent pattern */
    HRAM_ADDR = 0;
    for (uint32_t a = 0; a < len; a += 4u)
        if (HRAM_DATA != a * 2654435761u)
            err++;
    return err;
}


void hram_read_safe(uint32_t addr, void *buf, uint32_t len)
{
    __asm volatile ("cpsid i" ::: "memory");   /* PendSV must not move the address meanwhile */
    hram_read(addr, buf, len);
    __asm volatile ("cpsie i" ::: "memory");
}

void hram_write_safe(uint32_t addr, const void *buf, uint32_t len)
{
    __asm volatile ("cpsid i" ::: "memory");
    hram_write(addr, buf, len);
    __asm volatile ("cpsie i" ::: "memory");
}
