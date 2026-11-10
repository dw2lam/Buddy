#pragma once
#include <stdint.h>
#include <stdio.h>
#include "esp_err.h"
#include "driver/sdmmc_host.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { int mfg_id; int oem_id; char name[8]; int revision; int serial; int date; } sdmmc_cid_t;
typedef struct { int capacity; int sector_size; } sdmmc_csd_t;
typedef struct { sdmmc_host_t host; sdmmc_cid_t cid; sdmmc_csd_t csd; uint32_t max_freq_khz; int real_freq_khz; } sdmmc_card_t;
esp_err_t sdmmc_get_status(sdmmc_card_t *card);
void sdmmc_card_print_info(FILE *stream, const sdmmc_card_t *card);
#ifdef __cplusplus
}
#endif
