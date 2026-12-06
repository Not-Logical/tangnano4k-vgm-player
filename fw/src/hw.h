#ifndef HW_H
#define HW_H

#include <stdint.h>

#define SYSCLK_HZ       36000000u

#define REG32(a)        (*(volatile uint32_t *)(a))

/* OPM + PSG bridge on the AHB2 master extension (see fpga/rtl/opm_bus.v) */
#define OPM_BASE        0xA0000000u
#define OPM_FIFO        REG32(OPM_BASE + 0x00)  /* write: (reg << 8) | data, or OPM_PSG | data */
#define OPM_PSG         (1u << 16)              /* FIFO entry for the SN76489 */
#define OPM_STATUS      REG32(OPM_BASE + 0x00)
#define OPM_CTRL        REG32(OPM_BASE + 0x04)
#define OPM_SAMPLES     REG32(OPM_BASE + 0x08)  /* counts OPM samples, 62.5 kHz */
#define OPM_ID          REG32(OPM_BASE + 0x0C)
#define OPM_LEVEL       REG32(OPM_BASE + 0x10)  /* {R,L} of the 62.5 kHz I2S output */
/* HyperRAM controller (fpga/rtl/hram_ctrl.v), same AHB extension, +0x100 */
#define HRAM_BASE       (OPM_BASE + 0x100u)
#define HRAM_ADDR       REG32(HRAM_BASE + 0x00)  /* byte address, 4-byte aligned */
#define HRAM_DATA       REG32(HRAM_BASE + 0x04)  /* 4 bytes at ADDR, then ADDR += 4 */
#define HRAM_CFG        REG32(HRAM_BASE + 0x08)  /* [4:0] write latency, [8] RESET# */
#define HRAM_ID         REG32(HRAM_BASE + 0x0C)
#define HRAM_ID_VALUE   0x4852414Du              /* "HRAM" */

#define PCM_DATA       REG32(OPM_BASE + 0x14)  /* write: push {R,L} 16-bit pair, 15.625 kHz */
#define PCM_STATUS      REG32(OPM_BASE + 0x14)  /* [2:0] FIFO level, [15:8] underrun count */
#define PCM_FIFO_DEPTH  4u
#define PCM_RATE        15625u                  /* = SYSCLK_HZ / 2304 = OPM rate / 4 */
/* The write FIFO is only 4 entries deep: always test OPM_ST_FULL before pushing. */

#define OPM_ST_EMPTY    (1u << 0)
#define OPM_ST_FULL     (1u << 1)
#define OPM_ST_BUSY     (1u << 2)
#define OPM_ST_DONE     (1u << 3)
#define OPM_ST_IRQ_N    (1u << 4)
#define OPM_ST_RESET    (1u << 7)
#define OPM_ST_KEY1     (1u << 8)   /* on-board S1 */
#define OPM_ST_KEY2     (1u << 9)   /* on-board S2 */
#define OPM_ST_SW(n)    (1u << (10 + (n)))  /* external SW1..SW5 -> n = 0..4 (SW5 = pin 17) */
#define OPM_ST_KEYS_MASK (0x7Fu << 8)

/* EMPU GPIO0 (CMSDK AHB GPIO), base address confirmed. */
#define GPIO0_BASE      0x40010000u
#define GPIO0_DATA      REG32(GPIO0_BASE + 0x000)   /* read: pin state */
#define GPIO0_DATAOUT   REG32(GPIO0_BASE + 0x004)
#define GPIO0_OUTENSET  REG32(GPIO0_BASE + 0x010)
#define GPIO0_OUTENCLR  REG32(GPIO0_BASE + 0x014)

/* GPIO bit assignment (see fpga/rtl/top.v and fpga/constraints/tangnano4k.cst).
 * Outputs reach the pins only after OUTENSET; before that the FPGA holds all
 * chip selects high and SCK/MOSI low, so set DATAOUT first, then OUTENSET. */
#define GPIO_OLED_SCL   (1u << 0)   /* pin 1,  open-drain: DATAOUT=0, toggle OUTEN */
#define GPIO_OLED_SDA   (1u << 1)   /* pin 48, open-drain */
#define GPIO_SD_CLK     (1u << 2)   /* pin 44 */
#define GPIO_SD_MOSI    (1u << 3)   /* pin 43 */
#define GPIO_SD_MISO    (1u << 4)   /* pin 42, input */
#define GPIO_SD_CS      (1u << 5)   /* pin 46 */

#define OPM_CTRL_IC     (1u << 0)
#define OPM_CTRL_LED    (1u << 1)
#define OPM_CTRL_MUTE   (1u << 2)
#define OPM_CTRL_ATT(n) (((uint32_t)(n) & 7u) << 4)
#define OPM_CTRL_PSG(g) (((uint32_t)(g) & 31u) << 8)    /* PSG gain, 16 = 1.0 */

#define OPM_ID_VALUE    0x4F504D32u             /* "OPM2" = OPM1 + SN76489 */
#define OPM_RATE        62500u                  /* OPM samples per second */

/* CMSDK APB UART0 */
#define UART0_BASE      0x40004000u
#define UART0_DATA      REG32(UART0_BASE + 0x00)
#define UART0_STATE     REG32(UART0_BASE + 0x04)
#define UART0_CTRL      REG32(UART0_BASE + 0x08)
#define UART0_INTSTAT   REG32(UART0_BASE + 0x0C)
#define UART0_BAUDDIV   REG32(UART0_BASE + 0x10)

#define UART_ST_TXFULL  (1u << 0)
#define UART_ST_RXFULL  (1u << 1)

/* Cortex-M3 SysTick */
#define SYST_CSR        REG32(0xE000E010)
#define SYST_RVR        REG32(0xE000E014)
#define SYST_CVR        REG32(0xE000E018)
#define SCB_ICSR        REG32(0xE000ED04)
#define SCB_ICSR_PENDSVSET (1u << 28)
#define SCB_SHPR3       REG32(0xE000ED20)       /* [23:16] PendSV, [31:24] SysTick priority */
#define DEMCR           REG32(0xE000EDFC)
#define DWT_CTRL        REG32(0xE0001000)
#define DWT_CYCCNT      REG32(0xE0001004)

#endif
