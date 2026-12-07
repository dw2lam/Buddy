/*
 * The Waveshare ESP32-S3-Touch-AMOLED-1.75 as muse_board_get() returns it,
 * mirroring boards/board_waveshare_s3_175c.c's CONFIG_MUSE_BOARD_WAVESHARE_S3_175
 * branch: BOOT (GPIO0) talks, PWR is read from the AXP2101's key latch every
 * 20 ms, the same hint positions, 16 ms frames, the PMU's power reading and
 * soft power-off. Only the panel, touch and codecs are the simulator's.
 *
 * Then app_main as Home Link runs it for Muse (main/muse_glue.c): the input's
 * power setup, the console hook, muse_app_run(). Once the UI is up the heap is
 * calibrated to the board's idle free memory (sim_heap.c).
 */
#include <stdio.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "boards/muse_lcd_bands.h"
#include "muse_board.h"
#include "muse_input.h"
#include "muse_link.h"
#include "muse_pmu.h"
#include "sim.h"

static const char *TAG = "board";

#define PMU_KEY_EVERY 2

lv_display_t *sim_display_start(lv_indev_t **touch);
bool sim_display_lock(int timeout_ms);
void sim_display_unlock(void);
void sim_display_pause(bool pause);
esp_codec_dev_handle_t sim_codec_speaker(void);
esp_codec_dev_handle_t sim_codec_mic(void);
bool sim_console_hook(const char *line);

static muse_gpio_button_t s_boot;

static esp_err_t init(void)
{
    ESP_RETURN_ON_ERROR(bsp_i2c_init(), TAG, "i2c init");
    ESP_RETURN_ON_ERROR(muse_gpio_button_init(&s_boot, GPIO_NUM_0), TAG, "boot button");
    esp_err_t err = muse_pmu_init(bsp_i2c_get_handle(), true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "PMU unavailable (%s): battery status disabled", esp_err_to_name(err));
        return ESP_OK;
    }
    err = muse_pmu_keep_rails(BIT(0), BIT(0));
    if (err != ESP_OK) ESP_LOGW(TAG, "unused rails left on (%s)", esp_err_to_name(err));
    return ESP_OK;
}

static void set_brightness(int pct)
{
    g_sim.brightness = pct * 255 / 100;   /* CO5300 0x51 */
}

static void panel_sleep(bool sleep)
{
    g_sim.panel_sleep = sleep;   /* SLPIN / SLPOUT */
    vTaskDelay(pdMS_TO_TICKS(120));
}

static void display_pause(bool pause)
{
    if (!pause) vTaskDelay(pdMS_TO_TICKS(60));   /* the touch controller's reset */
    sim_display_pause(pause);
}

static esp_err_t audio_init(esp_codec_dev_handle_t *spk, esp_codec_dev_handle_t *mic)
{
    *spk = sim_codec_speaker();
    *mic = sim_codec_mic();
    return ESP_OK;
}

static void set_mic_gain(esp_codec_dev_handle_t mic, int db)
{
    db = (db / 3) * 3;
    esp_codec_dev_set_in_gain(mic, db == 33 ? 34.5f : (float)db);
}

static unsigned poll_buttons(void)
{
    static unsigned tick;
    unsigned ev = muse_gpio_button_poll(&s_boot);
    if (tick++ % PMU_KEY_EVERY == 0) {
        unsigned key = muse_pmu_poll_key();
        ev |= (key & MUSE_PMU_KEY_PRESS ? MUSE_BTN_AUX_PRESS : 0) | (key & MUSE_PMU_KEY_RELEASE ? MUSE_BTN_AUX_RELEASE : 0);
    }
    return ev;
}

static const muse_board_t s_board = {
    .name = "Waveshare ESP32-S3-Touch-AMOLED-1.75",
    .width = BSP_LCD_H_RES,
    .height = BSP_LCD_V_RES,
    .round = true,
    .touch = true,
    .diagonal_in = 1.75f,
    .talk_button = "boot",
    .aux_button = "pwr",
    .wake_button = "pwr",
    .talk_hint = { LV_ALIGN_CENTER, 153, 129 },
    .aux_hint = { LV_ALIGN_CENTER, 153, -129 },
    .frame_ms = 16,
    .init = init,
    .display_start = sim_display_start,
    .display_lock = sim_display_lock,
    .display_unlock = sim_display_unlock,
    .set_brightness = set_brightness,
    .panel_sleep = panel_sleep,
    .display_pause = display_pause,
    .draw_frame = muse_lcd_bands_frame,
    .audio_init = audio_init,
    .mic_slot = -1,
    .set_mic_gain = set_mic_gain,
    .poll_buttons = poll_buttons,
    .read_power = muse_pmu_read_power,
    .power_off = muse_pmu_power_off,
};

const muse_board_t *muse_board_get(void)
{
    return &s_board;
}

/* ---- app_main ---- */

static size_t s_cal_int = 21 * 1024, s_cal_psram = 2150 * 1024;
static bool s_calibrate = true;

void sim_board_set_calibration(size_t int_free, size_t psram_free, bool on)
{
    s_cal_int = int_free;
    s_cal_psram = psram_free;
    s_calibrate = on;
}

static void main_task(void *arg)
{
    (void)arg;
    muse_input_power_init();
    muse_input_set_console_hook(sim_console_hook);
    muse_app_run(muse_board_get());
    /* Let the boot animation and the first fetches settle, then leave the
     * board's idle headroom (sim_heap.c). */
    vTaskDelay(pdMS_TO_TICKS(2500));
    if (s_calibrate) sim_heap_calibrate(s_cal_int, s_cal_psram);
    fprintf(stderr, "@ready\n");
    vTaskDelete(NULL);
}

void sim_board_boot(void)
{
    /* ESP-IDF's main task: CONFIG_ESP_MAIN_TASK_STACK_SIZE of internal RAM. */
    xTaskCreatePinnedToCore(main_task, "main", 8192, NULL, 1, NULL, 0);
}
