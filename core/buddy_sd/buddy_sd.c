#include "buddy_sd.h"

#include <string.h>

#include "driver/sdmmc_host.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "sdmmc_cmd.h"


static const char *TAG = "buddy_sd";

#define POLL_MS 5000

static buddy_sd_config_t s_cfg;
static const char *s_root = "/sdcard";
static sdmmc_card_t *s_card;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static buddy_sd_info_t s_info;

static void publish(const buddy_sd_info_t *info)
{
    portENTER_CRITICAL(&s_mux);
    s_info = *info;
    portEXIT_CRITICAL(&s_mux);
}

static void measure(buddy_sd_info_t *info)
{
    uint64_t total = 0, free_bytes = 0;
    if (esp_vfs_fat_info(s_root, &total, &free_bytes) == ESP_OK) {
        info->total_bytes = total;
        info->free_bytes = free_bytes;
    }
}

static esp_err_t try_mount(void)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = s_cfg.clk;
    slot.cmd = s_cfg.cmd;
    slot.d0 = s_cfg.d0;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    const esp_vfs_fat_mount_config_t config = {
        .format_if_mount_failed = false,
        .max_files = s_cfg.max_files ? s_cfg.max_files : 4,
        .allocation_unit_size = 16 * 1024,
    };
    return esp_vfs_fat_sdmmc_mount(s_root, &host, &slot, &config, &s_card);
}

static void watch_task(void *arg)
{
    (void)arg;
    buddy_sd_info_t info = { .state = BUDDY_SD_EMPTY };
    esp_err_t last = ESP_OK;
    for (;;) {
        if (!s_cfg.paused || !s_cfg.paused()) {
            if (s_card) {
                if (sdmmc_get_status(s_card) != ESP_OK) {
                    ESP_LOGW(TAG, "card removed");
                    esp_vfs_fat_sdcard_unmount(s_root, s_card);
                    s_card = NULL;
                    info = (buddy_sd_info_t){ .state = BUDDY_SD_EMPTY };
                    publish(&info);
                } else {
                    measure(&info);
                    publish(&info);
                }
            } else {
                esp_err_t err = try_mount();
                if (err == ESP_OK) {
                    info = (buddy_sd_info_t){ .state = BUDDY_SD_READY };
                    memcpy(info.name, s_card->cid.name, sizeof(s_card->cid.name));
                    measure(&info);
                    publish(&info);
                    ESP_LOGI(TAG, "mounted %s at %s: %llu MB, %llu MB free", info.name, s_root,
                             info.total_bytes >> 20, info.free_bytes >> 20);
                } else {
                    /* FAIL: a card answered and FAT didn't. The rest: no card. */
                    buddy_sd_state_t state = err == ESP_FAIL ? BUDDY_SD_BAD : BUDDY_SD_EMPTY;
                    if (err != last) {
                        ESP_LOGW(TAG, "not mounted: %s (%s)", esp_err_to_name(err), buddy_sd_state_name(state));
                    }
                    info = (buddy_sd_info_t){ .state = state };
                    publish(&info);
                }
                last = err;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

esp_err_t buddy_sd_start(const buddy_sd_config_t *config)
{
    s_cfg = *config;
    if (config->root) {
        s_root = config->root;
    }
    s_info.state = BUDDY_SD_EMPTY;
    BaseType_t ok = config->stack_in_psram
        ? xTaskCreateWithCaps(watch_task, "buddy_sd", 4096, NULL, 2, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        : xTaskCreate(watch_task, "buddy_sd", 4096, NULL, 2, NULL);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

const char *buddy_sd_root(void)
{
    return s_root;
}

buddy_sd_state_t buddy_sd_state(void)
{
    portENTER_CRITICAL(&s_mux);
    buddy_sd_state_t state = s_info.state;
    portEXIT_CRITICAL(&s_mux);
    return state;
}

void buddy_sd_info(buddy_sd_info_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_info;
    portEXIT_CRITICAL(&s_mux);
}

const char *buddy_sd_state_name(buddy_sd_state_t state)
{
    switch (state) {
    case BUDDY_SD_EMPTY: return "empty";
    case BUDDY_SD_BAD:   return "unreadable";
    case BUDDY_SD_READY: return "ready";
    default:            return "none";
    }
}
