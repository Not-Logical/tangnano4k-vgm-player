#ifndef UART_H
#define UART_H

#include <stdint.h>

void uart_init(uint32_t baud);
void uart_putc(char c);
int  uart_getc(void);           /* -1 if no data */
void uart_puts(const char *s);  /* converts \n to \r\n */
void uart_putn(const char *s, unsigned n);
void uart_putdec(int32_t v);
void uart_puthex(uint32_t v, int digits);

#endif
