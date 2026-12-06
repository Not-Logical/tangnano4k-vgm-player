#include "i2c.h"
#include "gpio.h"
#include "timer.h"

/* Half-period delay. ~400 kHz at 36 MHz including the GPIO access overhead;
 * increase if the display is unreliable (long wires, weak pull-ups). */
#define I2C_DELAY   20u     /* ~200 kHz */

static inline void dly(void)       { delay_cycles(I2C_DELAY); }
static inline void scl_low(void)   { GPIO0_OUTENSET = GPIO_OLED_SCL; }
static inline void sda_low(void)   { GPIO0_OUTENSET = GPIO_OLED_SDA; }
static inline void sda_rel(void)   { GPIO0_OUTENCLR = GPIO_OLED_SDA; }
static inline int  sda_in(void)    { return (gpio_read() & GPIO_OLED_SDA) != 0; }

static void scl_rel(void)
{
    GPIO0_OUTENCLR = GPIO_OLED_SCL;
    /* clock stretching: wait (bounded) for the slave to release SCL */
    for (int i = 0; i < 1000 && !(gpio_read() & GPIO_OLED_SCL); i++)
        ;
}

void i2c_init(void)
{
    gpio_write(GPIO_OLED_SCL | GPIO_OLED_SDA, 0);   /* outputs drive low when enabled */
    GPIO0_OUTENCLR = GPIO_OLED_SCL | GPIO_OLED_SDA; /* both released (high) */
    /* free a slave stuck in the middle of a byte */
    for (int i = 0; i < 9; i++) {
        scl_low(); dly();
        scl_rel(); dly();
    }
}

static void start(void)
{
    sda_rel(); scl_rel(); dly();
    sda_low(); dly();
    scl_low(); dly();
}

static void stop(void)
{
    sda_low(); dly();
    scl_rel(); dly();
    sda_rel(); dly();
}

static int put(uint8_t b)
{
    for (int i = 7; i >= 0; i--) {
        if ((b >> i) & 1u) sda_rel(); else sda_low();
        dly();
        scl_rel(); dly();
        scl_low();
    }
    sda_rel(); dly();
    scl_rel(); dly();
    int nack = sda_in();
    scl_low(); dly();
    return nack ? -1 : 0;
}

int i2c_write_prefixed(uint8_t addr7, uint8_t prefix, const uint8_t *data, uint32_t len)
{
    int r;
    start();
    r = put((uint8_t)(addr7 << 1));
    if (r == 0)
        r = put(prefix);
    while (r == 0 && len--)
        r = put(*data++);
    stop();
    return r;
}

int i2c_write(uint8_t addr7, const uint8_t *data, uint32_t len)
{
    int r;
    start();
    r = put((uint8_t)(addr7 << 1));
    while (r == 0 && len--)
        r = put(*data++);
    stop();
    return r;
}

int i2c_probe(uint8_t addr7)
{
    start();
    int r = put((uint8_t)(addr7 << 1));
    stop();
    return r;
}

uint32_t i2c_lines(void)
{
    GPIO0_OUTENCLR = GPIO_OLED_SCL | GPIO_OLED_SDA;
    delay_cycles(200);
    uint32_t v = gpio_read();
    return ((v & GPIO_OLED_SCL) ? 1u : 0u) | ((v & GPIO_OLED_SDA) ? 2u : 0u);
}
