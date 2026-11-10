#pragma once
/*
 * NVS, persisted to a file (simulator/state/nvs.txt by default, or --nvs PATH)
 * so settings survive restarts like the board's flash. --fresh starts empty.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef uint32_t nvs_handle_t;
typedef nvs_handle_t nvs_handle;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
typedef nvs_open_mode_t nvs_open_mode;
typedef enum { NVS_TYPE_U8 = 0x01, NVS_TYPE_I8 = 0x11, NVS_TYPE_U16 = 0x02, NVS_TYPE_I16 = 0x12, NVS_TYPE_U32 = 0x04, NVS_TYPE_I32 = 0x14, NVS_TYPE_U64 = 0x08, NVS_TYPE_I64 = 0x18, NVS_TYPE_STR = 0x21, NVS_TYPE_BLOB = 0x42, NVS_TYPE_ANY = 0xff } nvs_type_t;
esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *out);
esp_err_t nvs_open_from_partition(const char *part, const char *ns, nvs_open_mode_t mode, nvs_handle_t *out);
void nvs_close(nvs_handle_t h);
esp_err_t nvs_commit(nvs_handle_t h);
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key);
esp_err_t nvs_erase_all(nvs_handle_t h);
#define NVS_DECL(T, N) esp_err_t nvs_get_##N(nvs_handle_t h, const char *k, T *v); esp_err_t nvs_set_##N(nvs_handle_t h, const char *k, T v);
NVS_DECL(uint8_t, u8)
NVS_DECL(int8_t, i8)
NVS_DECL(uint16_t, u16)
NVS_DECL(int16_t, i16)
NVS_DECL(uint32_t, u32)
NVS_DECL(int32_t, i32)
NVS_DECL(uint64_t, u64)
NVS_DECL(int64_t, i64)
#undef NVS_DECL
esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *out, size_t *len);
esp_err_t nvs_set_str(nvs_handle_t h, const char *k, const char *v);
esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *out, size_t *len);
esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t len);
esp_err_t nvs_find_key(nvs_handle_t h, const char *k, nvs_type_t *type);
#ifdef __cplusplus
}
#endif
