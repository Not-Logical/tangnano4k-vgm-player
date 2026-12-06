#ifndef I2C_H
#define I2C_H

#include <stdint.h>

/* Bit-banged I2C master on GPIO0 (SCL) / GPIO1 (SDA), open-drain emulation:
 * DATAOUT stays 0, a line is pulled low by enabling its output. */
void i2c_init(void);
/* Write: start, addr7+W, data[0..len-1], stop. Returns 0 on ACK, -1 on NACK. */
int  i2c_write(uint8_t addr7, const uint8_t *data, uint32_t len);
/* Same, but with a one-byte prefix (e.g. SSD1315 control byte) before data. */
int  i2c_write_prefixed(uint8_t addr7, uint8_t prefix, const uint8_t *data, uint32_t len);

/* Address-only write; 0 if a device ACKs. */
int  i2c_probe(uint8_t addr7);
/* Both lines released: bit0 = SCL level, bit1 = SDA level. */
uint32_t i2c_lines(void);

#endif
