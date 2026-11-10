#pragma once
/*
 * esp_codec_dev for the ES8311 speaker and the mic (sim_audio.c). The speaker
 * is a sink: samples are metered (level shown in the panel) and dropped unless
 * the panel's "Speaker out" is turned on. The mic is a source driven by the
 * panel's mic level (a tone + noise at that level), or silence.
 */
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define ESP_CODEC_DEV_OK 0
#define ESP_CODEC_DEV_DRV_ERR (-1)
#define ESP_CODEC_DEV_INVALID_ARG (-2)
#define ESP_CODEC_DEV_WRONG_STATE (-4)
typedef struct sim_codec_dev *esp_codec_dev_handle_t;
typedef struct { uint8_t bits_per_sample; uint8_t channel; uint16_t channel_mask; uint32_t sample_rate; int mclk_multiple; } esp_codec_dev_sample_info_t;
typedef enum { ESP_CODEC_DEV_TYPE_NONE, ESP_CODEC_DEV_TYPE_IN = 1, ESP_CODEC_DEV_TYPE_OUT = 2, ESP_CODEC_DEV_TYPE_IN_OUT = 3 } esp_codec_dev_type_t;
typedef struct { esp_codec_dev_type_t dev_type; const void *codec_if; const void *data_if; } esp_codec_dev_cfg_t;
#define ESP_CODEC_DEV_MAKE_CHANNEL_MASK(ch) ((uint16_t)1 << (ch))
esp_codec_dev_handle_t esp_codec_dev_new(const esp_codec_dev_cfg_t *config);
int esp_codec_dev_delete(esp_codec_dev_handle_t dev);
int esp_codec_dev_open(esp_codec_dev_handle_t dev, const esp_codec_dev_sample_info_t *info);
int esp_codec_dev_close(esp_codec_dev_handle_t dev);
int esp_codec_dev_read(esp_codec_dev_handle_t dev, void *data, int size);
int esp_codec_dev_write(esp_codec_dev_handle_t dev, const void *data, int size);
int esp_codec_dev_set_in_gain(esp_codec_dev_handle_t dev, float gain);
int esp_codec_dev_set_in_channel_gain(esp_codec_dev_handle_t dev, uint16_t mask, float gain);
int esp_codec_dev_set_out_vol(esp_codec_dev_handle_t dev, int volume);
int esp_codec_dev_set_out_mute(esp_codec_dev_handle_t dev, int mute);
int esp_codec_dev_set_in_mute(esp_codec_dev_handle_t dev, int mute);
#ifdef __cplusplus
}
#endif
