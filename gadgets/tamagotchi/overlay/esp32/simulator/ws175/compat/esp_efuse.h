#pragma once
/* eFuses: a simulator has none burnt (no pairing key, no NVS HMAC key), so
 * Link pairs the community way, as an unfused board does. */
#include <stdbool.h>
#include "esp_err.h"
typedef int esp_efuse_block_t;
typedef int esp_efuse_purpose_t;
typedef struct esp_efuse_desc esp_efuse_desc_t;
#define EFUSE_BLK_KEY0 4
#define EFUSE_BLK_KEY_MAX 10
#define ESP_EFUSE_KEY_PURPOSE_USER 0
#define ESP_EFUSE_KEY_PURPOSE_HMAC_UP 8
#define ESP_EFUSE_KEY_PURPOSE_ECDSA_KEY 9
static inline bool esp_efuse_key_block_unused(esp_efuse_block_t b) { (void)b; return true; }
static inline esp_efuse_purpose_t esp_efuse_get_key_purpose(esp_efuse_block_t b) { (void)b; return ESP_EFUSE_KEY_PURPOSE_USER; }
static inline bool esp_efuse_get_key_dis_read(esp_efuse_block_t b) { (void)b; return false; }
static inline bool esp_efuse_get_key_dis_write(esp_efuse_block_t b) { (void)b; return false; }
static inline bool esp_efuse_get_keypurpose_dis_write(esp_efuse_block_t b) { (void)b; return false; }
static inline bool esp_efuse_read_field_bit(const esp_efuse_desc_t *field[]) { (void)field; return false; }
