#pragma once
#include "esp_err.h"
#include "nvs.h"
#define NVS_DEFAULT_PART_NAME "nvs"
esp_err_t nvs_flash_init(void);
esp_err_t nvs_flash_erase(void);
esp_err_t nvs_flash_deinit(void);
esp_err_t nvs_flash_init_partition(const char *label);
esp_err_t nvs_flash_erase_partition(const char *label);
