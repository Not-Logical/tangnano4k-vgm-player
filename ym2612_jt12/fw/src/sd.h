#ifndef SD_H
#define SD_H

#include <stdint.h>

/* microSD in SPI mode, bit-banged on EMPU GPIO (CLK=GPIO2, MOSI=GPIO3,
 * MISO=GPIO4, CS=GPIO5). 512-byte blocks, block (LBA) addressing. */

enum sd_type { SD_NONE = 0, SD_V1 = 1, SD_V2_SC = 2, SD_V2_HC = 3 };

int  sd_init(void);                 /* returns enum sd_type (0 = failed) */
int  sd_type(void);
int  sd_read(uint32_t lba, uint8_t *buf);           /* 0 = ok */
int  sd_write(uint32_t lba, const uint8_t *buf);    /* 0 = ok */
int  sd_sync(void);                                 /* wait until not busy, 0 = ok */
uint32_t sd_sectors(void);          /* card capacity in 512-byte sectors (0 = unknown) */

#endif
