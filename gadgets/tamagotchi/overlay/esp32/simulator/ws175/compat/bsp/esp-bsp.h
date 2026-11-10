#pragma once
/* The Waveshare BSP's I2C bus (SDA 15, SCL 14), with the PMU and IMU models on it. */
#include "esp_err.h"
#include "driver/i2c_master.h"
#define BSP_LCD_H_RES 466
#define BSP_LCD_V_RES 466
#define BSP_I2C_SCL GPIO_NUM_14
#define BSP_I2C_SDA GPIO_NUM_15
esp_err_t bsp_i2c_init(void);
i2c_master_bus_handle_t bsp_i2c_get_handle(void);
