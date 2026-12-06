/* SD card SPI-mode driver (mode 0, MSB first), bit-banged. */
#include "sd.h"
#include "gpio.h"
#include "timer.h"

#define CMD0    0u      /* GO_IDLE_STATE */
#define CMD8    8u      /* SEND_IF_COND */
#define CMD9    9u      /* SEND_CSD */
#define CMD12   12u     /* STOP_TRANSMISSION */
#define CMD16   16u     /* SET_BLOCKLEN */
#define CMD17   17u     /* READ_SINGLE_BLOCK */
#define CMD24   24u     /* WRITE_BLOCK */
#define CMD55   55u     /* APP_CMD */
#define CMD58   58u     /* READ_OCR */
#define ACMD41  (0x80u | 41u)

static int card_type = SD_NONE;
static uint32_t slow_delay;     /* extra half-period delay; > 0 only during init (<= 400 kHz) */

static inline void cs_low(void)  { gpio_write(GPIO_SD_CS, 0); }
static inline void cs_high(void) { gpio_write(GPIO_SD_CS, GPIO_SD_CS); }

static uint8_t xfer(uint8_t out)
{
    uint8_t in = 0;
    for (int i = 7; i >= 0; i--) {
        uint32_t mosi = ((out >> i) & 1u) ? GPIO_SD_MOSI : 0u;
        GPIO0_LB_MASKED(GPIO_SD_CLK | GPIO_SD_MOSI) = mosi;
        if (slow_delay) delay_cycles(slow_delay);
        GPIO0_LB_MASKED(GPIO_SD_CLK | GPIO_SD_MOSI) = mosi | GPIO_SD_CLK;
        in = (uint8_t)((in << 1) | ((gpio_read() & GPIO_SD_MISO) ? 1u : 0u));
        if (slow_delay) delay_cycles(slow_delay);
    }
    GPIO0_LB_MASKED(GPIO_SD_CLK) = 0;
    return in;
}

static int wait_ready(uint32_t timeout_ms)
{
    uint32_t t0 = millis();
    do {
        if (xfer(0xFF) == 0xFF)
            return 0;
    } while ((uint32_t)(millis() - t0) < timeout_ms);
    return -1;
}

static void deselect(void)
{
    cs_high();
    xfer(0xFF);         /* give the card a clock to release MISO */
}

static int select(void)
{
    cs_low();
    xfer(0xFF);
    if (wait_ready(500) == 0)
        return 0;
    deselect();
    return -1;
}

/* Sends a command, returns the R1 response (0xFF on timeout). CS stays low. */
static uint8_t cmd(uint8_t c, uint32_t arg)
{
    uint8_t r;
    if (c & 0x80u) {                    /* ACMDn = CMD55 + CMDn */
        c &= 0x7Fu;
        r = cmd(CMD55, 0);
        if (r > 1)
            return r;
    }
    deselect();
    if (select() != 0)
        return 0xFF;

    xfer((uint8_t)(0x40u | c));
    xfer((uint8_t)(arg >> 24));
    xfer((uint8_t)(arg >> 16));
    xfer((uint8_t)(arg >> 8));
    xfer((uint8_t)arg);
    xfer(c == CMD0 ? 0x95u : c == CMD8 ? 0x87u : 0x01u);   /* CRC only matters for CMD0/CMD8 */

    if (c == CMD12)
        xfer(0xFF);                     /* skip stuff byte */
    for (int n = 0; n < 10; n++) {
        r = xfer(0xFF);
        if (!(r & 0x80u))
            break;
    }
    return r;
}

int sd_init(void)
{
    uint8_t ocr[4];
    int type = SD_NONE;

    gpio_write(GPIO_SD_CS | GPIO_SD_CLK | GPIO_SD_MOSI, GPIO_SD_CS);
    GPIO0_OUTENSET = GPIO_SD_CS | GPIO_SD_CLK | GPIO_SD_MOSI;

    slow_delay = 40;                    /* roughly 150-300 kHz while identifying */
    delay_ms(2);
    for (int i = 0; i < 10; i++)        /* >= 74 clocks with CS high */
        xfer(0xFF);

    if (cmd(CMD0, 0) == 1) {
        uint32_t t0 = millis();
        if (cmd(CMD8, 0x1AAu) == 1) {   /* SD v2 */
            for (int i = 0; i < 4; i++)
                ocr[i] = xfer(0xFF);
            if (ocr[2] == 0x01 && ocr[3] == 0xAA) {
                while ((uint32_t)(millis() - t0) < 1000 && cmd(ACMD41, 1u << 30) != 0)
                    ;
                if ((uint32_t)(millis() - t0) < 1000 && cmd(CMD58, 0) == 0) {
                    for (int i = 0; i < 4; i++)
                        ocr[i] = xfer(0xFF);
                    type = (ocr[0] & 0x40u) ? SD_V2_HC : SD_V2_SC;
                }
            }
        } else {                        /* SD v1 (MMC not supported) */
            while ((uint32_t)(millis() - t0) < 1000 && cmd(ACMD41, 0) != 0)
                ;
            if ((uint32_t)(millis() - t0) < 1000)
                type = SD_V1;
        }
        if (type == SD_V1 || type == SD_V2_SC) {
            if (cmd(CMD16, 512) != 0)
                type = SD_NONE;
        }
    }
    deselect();
    slow_delay = 0;                     /* full bit-bang speed from now on */
    card_type = type;
    return type;
}

int sd_type(void)
{
    return card_type;
}

static int rx_block(uint8_t *buf, uint32_t len)
{
    uint8_t token;
    uint32_t t0 = millis();
    do {
        token = xfer(0xFF);
    } while (token == 0xFF && (uint32_t)(millis() - t0) < 200);
    if (token != 0xFE)
        return -1;
    while (len--)
        *buf++ = xfer(0xFF);
    xfer(0xFF);                         /* CRC */
    xfer(0xFF);
    return 0;
}

int sd_read(uint32_t lba, uint8_t *buf)
{
    int r = -1;
    if (card_type == SD_NONE)
        return -1;
    if (card_type != SD_V2_HC)
        lba *= 512u;
    if (cmd(CMD17, lba) == 0)
        r = rx_block(buf, 512);
    deselect();
    return r;
}

int sd_write(uint32_t lba, const uint8_t *buf)
{
    int r = -1;
    if (card_type == SD_NONE)
        return -1;
    if (card_type != SD_V2_HC)
        lba *= 512u;
    if (cmd(CMD24, lba) == 0 && wait_ready(500) == 0) {
        xfer(0xFE);                     /* data token */
        for (int i = 0; i < 512; i++)
            xfer(buf[i]);
        xfer(0xFF);                     /* dummy CRC */
        xfer(0xFF);
        if ((xfer(0xFF) & 0x1Fu) == 0x05u)  /* data accepted */
            r = 0;
    }
    deselect();
    return r;
}

int sd_sync(void)
{
    int r;
    if (card_type == SD_NONE)
        return -1;
    r = select();
    deselect();
    return r;
}

uint32_t sd_sectors(void)
{
    uint8_t csd[16];
    uint32_t n = 0;
    if (card_type == SD_NONE)
        return 0;
    if (cmd(CMD9, 0) == 0 && rx_block(csd, 16) == 0) {
        if ((csd[0] >> 6) == 1) {       /* CSD v2.0 (SDHC/SDXC) */
            uint32_t c_size = ((uint32_t)(csd[7] & 0x3F) << 16) | ((uint32_t)csd[8] << 8) | csd[9];
            n = (c_size + 1u) << 10;
        } else {                        /* CSD v1.0 */
            uint32_t read_bl_len = csd[5] & 0x0Fu;
            uint32_t c_size = ((uint32_t)(csd[6] & 0x03) << 10) | ((uint32_t)csd[7] << 2) | (csd[8] >> 6);
            uint32_t c_size_mult = ((csd[9] & 0x03u) << 1) | (csd[10] >> 7);
            n = (c_size + 1u) << (c_size_mult + 2u + read_bl_len - 9u);
        }
    }
    deselect();
    return n;
}
