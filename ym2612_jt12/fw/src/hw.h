#ifndef HW_H
#define HW_H

#include <stdint.h>

#define SYSCLK_HZ       36000000u

#define REG32(a)        (*(volatile uint32_t *)(a))

/* Sound bridge on the AHB2 master extension (see fpga/rtl/vgm_bus.v) */
#define SND_BASE        0xA0000000u
#define SND_CMD         REG32(SND_BASE + 0x00)  /* write: timed command, see SND_* below */
#define SND_STATUS      REG32(SND_BASE + 0x00)
#define SND_CTRL        REG32(SND_BASE + 0x04)
#define SND_SAMPLES     REG32(SND_BASE + 0x08)  /* output samples, 53.267 kHz */
#define SND_ID          REG32(SND_BASE + 0x0C)
#define SND_LEVEL       REG32(SND_BASE + 0x10)  /* {R,L} of the last output sample */
#define SND_CLOCK       REG32(SND_BASE + 0x14)  /* free-running 44.1 kHz counter */
#define SND_PLAYED      REG32(SND_BASE + 0x18)  /* stream time played (44.1 kHz units) */
#define SND_VOLUME      REG32(SND_BASE + 0x1C)  /* master volume, 256 = 1.0 */
/* HyperRAM controller (fpga/rtl/hram_ctrl.v), same AHB extension, +0x100 */
#define HRAM_BASE       (SND_BASE + 0x100u)
#define HRAM_ADDR       REG32(HRAM_BASE + 0x00)  /* byte address, 4-byte aligned */
#define HRAM_DATA       REG32(HRAM_BASE + 0x04)  /* 4 bytes at ADDR, then ADDR += 4 */
#define HRAM_CFG        REG32(HRAM_BASE + 0x08)  /* [4:0] write latency, [8] RESET# */
#define HRAM_ID         REG32(HRAM_BASE + 0x0C)
#define HRAM_ID_VALUE   0x4852414Du              /* "HRAM" */

#define SND_ID_VALUE    0x56474D31u             /* "VGM1" */
#define SND_RATE        44100u                  /* stream time unit (VGM samples) */
#define SND_FIFO_DEPTH  1024u

/* command words */
#define SND_YM0(r, d)   (((uint32_t)(r) << 8) | (uint32_t)(d))              /* YM2612 port 0 */
#define SND_YM1(r, d)   ((1u << 16) | ((uint32_t)(r) << 8) | (uint32_t)(d)) /* YM2612 port 1 */
#define SND_PSG(d)      ((2u << 16) | (uint32_t)(d))                        /* SN76489 */
#define SND_WAIT(n)     ((3u << 16) | (uint32_t)(n))                        /* n = 1..65535 */

#define SND_ST_EMPTY    (1u << 0)
#define SND_ST_FULL     (1u << 1)
#define SND_ST_DONE     (1u << 3)   /* FIFO empty, sequencer idle, waits elapsed */
#define SND_ST_RESET    (1u << 7)
#define SND_ST_KEY1     (1u << 8)   /* on-board S1 */
#define SND_ST_KEY2     (1u << 9)   /* on-board S2 */
#define SND_ST_SW(n)    (1u << (10 + (n)))  /* external SW1..SW5 -> n = 0..4 (SW5 = pin 17) */
#define SND_ST_KEYS_MASK (0x7Fu << 8)
#define SND_ST_LEVEL(s) (((s) >> 16) & 0x7FFu)  /* FIFO entries in use */

#define SND_CTRL_RESET  (1u << 0)   /* chips in reset, FIFO drained */
#define SND_CTRL_LED    (1u << 1)
#define SND_CTRL_MUTE   (1u << 2)
#define SND_CTRL_ATT(n) (((uint32_t)(n) & 7u) << 4)
#define SND_CTRL_HIFI   (1u << 7)   /* YM2612 DAC interpolation */
#define SND_CTRL_PSG(g) (((uint32_t)(g) & 31u) << 8)   /* PSG gain, 16 = 1.0 */
#define SND_CTRL_FMOFF  (1u << 13)
#define SND_CTRL_PSGOFF (1u << 14)
#define SND_CTRL_PAUSE  (1u << 15)  /* stream time stops */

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
