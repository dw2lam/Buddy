/*
 * Waveshare ESP32-S3-Touch-AMOLED-1.75 (not the 1.75C): what a firmware needs
 * to reach the board's shared hardware. From Waveshare's BSP and
 * HARDWARE_REFERENCE.md; the 8-pin header is H2 on the schematic.
 *
 * Header: 1 VBUS, 2 GND, 3 3V3, 4 GPIO44 (U0RXD), 5 GPIO43 (U0TXD),
 *         6 GPIO17, 7 GPIO18, 8 GPIO16. All logic is 3.3 V, not 5 V tolerant.
 */
#pragma once

#define BUDDY_BOARD_NAME        "Waveshare ESP32-S3-Touch-AMOLED-1.75"

/* microSD, 1-bit SDMMC. No card detect, so buddy_sd polls. GPIO41 is the
 * card's D3/CS, wired but unused in 1-bit mode. */
#define BUDDY_SD_CLK            2
#define BUDDY_SD_CMD            1
#define BUDDY_SD_D0             3

/* GPS on the pins Waveshare's own GNSS variant (-G) uses, which keeps it off
 * UART0, the console on GPIO43 and 44. */
#define BUDDY_GPS_UART          1
#define BUDDY_GPS_RX            17      /* to the module's TX */
#define BUDDY_GPS_TX            18      /* to the module's RX */

/* Free for a button. GPIO43 and 44 also work once the console leaves UART0. */
#define BUDDY_BUTTON_GPIO_A     16

/* Shared I2C: AXP2101 0x34, ES8311 0x18, ES7210 0x40, PCF85063 RTC 0x51,
 * QMI8658 IMU 0x6B, TCA9554 0x20, CST9217 touch 0x5A. */
#define BUDDY_I2C_SCL           14
#define BUDDY_I2C_SDA           15
