/* FatFs low-level disk I/O glue for the bit-banged microSD driver (drive 0 only). */
#include "ff.h"
#include "diskio.h"
#include "sd.h"

static DSTATUS stat = STA_NOINIT;

DSTATUS disk_status(BYTE pdrv)
{
    return pdrv ? STA_NOINIT : stat;
}

DSTATUS disk_initialize(BYTE pdrv)
{
    if (pdrv)
        return STA_NOINIT;
    if (sd_type() != SD_NONE || sd_init() != SD_NONE)
        stat &= (DSTATUS)~STA_NOINIT;
    else
        stat = STA_NOINIT;
    return stat;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv || !count)
        return RES_PARERR;
    if (stat & STA_NOINIT)
        return RES_NOTRDY;
    while (count--) {
        if (sd_read((uint32_t)sector++, buff) != 0)
            return RES_ERROR;
        buff += 512;
    }
    return RES_OK;
}

#if FF_FS_READONLY == 0
DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv || !count)
        return RES_PARERR;
    if (stat & STA_NOINIT)
        return RES_NOTRDY;
    while (count--) {
        if (sd_write((uint32_t)sector++, buff) != 0)
            return RES_ERROR;
        buff += 512;
    }
    return RES_OK;
}
#endif

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    if (pdrv)
        return RES_PARERR;
    if (stat & STA_NOINIT)
        return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC:
        return sd_sync() == 0 ? RES_OK : RES_ERROR;
    case GET_SECTOR_COUNT:
        *(LBA_t *)buff = sd_sectors();
        return RES_OK;
    case GET_BLOCK_SIZE:
        *(DWORD *)buff = 1;
        return RES_OK;
    default:
        return RES_PARERR;
    }
}
