#include "uart.h"
#include "hw.h"

void uart_init(uint32_t baud)
{
    UART0_BAUDDIV = SYSCLK_HZ / baud;
    UART0_CTRL = 0x3;   /* TX + RX enable, no interrupts */
}

void uart_putc(char c)
{
    while (UART0_STATE & UART_ST_TXFULL)
        ;
    UART0_DATA = (uint8_t)c;
}

int uart_getc(void)
{
    if (!(UART0_STATE & UART_ST_RXFULL))
        return -1;
    return (int)(UART0_DATA & 0xFF);
}

void uart_puts(const char *s)
{
    while (*s) {
        if (*s == '\n')
            uart_putc('\r');
        uart_putc(*s++);
    }
}

void uart_putn(const char *s, unsigned n)
{
    while (n--)
        uart_putc(*s++);
}

void uart_putdec(int32_t v)
{
    char buf[12];
    int i = 0;
    uint32_t u = (v < 0) ? (uint32_t)(-v) : (uint32_t)v;
    if (v < 0)
        uart_putc('-');
    do {
        buf[i++] = (char)('0' + u % 10);
        u /= 10;
    } while (u);
    while (i)
        uart_putc(buf[--i]);
}

void uart_puthex(uint32_t v, int digits)
{
    while (digits--)
        uart_putc("0123456789ABCDEF"[(v >> (digits * 4)) & 0xF]);
}
