#include "buddy_imu.h"

#include <math.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

static const char *TAG = "buddy_imu";

/* QMI8658 registers */
#define REG_WHO_AM_I 0x00   /* reads 0x05 */
#define REG_CTRL1    0x02
#define REG_CTRL2    0x03   /* accel full scale and rate */
#define REG_CTRL7    0x08   /* sensor enables */
#define REG_AX_L     0x35
#define REG_RESET    0x60
#define WHO_QMI8658  0x05
#define CTRL1_AUTOINC 0x40
#define CTRL2_2G_125HZ 0x06 /* aFS 000 = +-2 g, aODR 0110 */
#define CTRL7_ACC    0x01
#define LSB_PER_G    16384.0f

static i2c_master_dev_handle_t s_dev;
static buddy_imu_config_t s_cfg;
static volatile bool s_ready;
static float s_lp[3] = { 0, 0, 1 }, s_raw[3] = { 0, 0, 1 };
static volatile uint32_t s_shakes, s_moves;
#define MOVE_G 0.08f        /* off the resting reading, two reads running */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static esp_err_t rd(uint8_t reg, uint8_t *buf, size_t n)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, n, 20);
}

static esp_err_t wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_master_transmit(s_dev, b, 2, 20);
}

static esp_err_t attach(uint8_t addr)
{
    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 400000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_cfg.bus, &dc, &s_dev), TAG, "add device");
    uint8_t who = 0;
    if (rd(REG_WHO_AM_I, &who, 1) == ESP_OK && who == WHO_QMI8658) {
        return ESP_OK;
    }
    i2c_master_bus_rm_device(s_dev);
    s_dev = NULL;
    return ESP_ERR_NOT_FOUND;
}

static esp_err_t configure(void)
{
    wr(REG_RESET, 0xB0);
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_RETURN_ON_ERROR(wr(REG_CTRL1, CTRL1_AUTOINC), TAG, "ctrl1");
    ESP_RETURN_ON_ERROR(wr(REG_CTRL2, CTRL2_2G_125HZ), TAG, "ctrl2");
    ESP_RETURN_ON_ERROR(wr(REG_CTRL7, CTRL7_ACC), TAG, "ctrl7");
    vTaskDelay(pdMS_TO_TICKS(30));
    return ESP_OK;
}

static void poll_task(void *arg)
{
    const TickType_t period = pdMS_TO_TICKS(1000 / s_cfg.hz);
    const float k = 1 - expf(-(1.0f / s_cfg.hz) * 6);   /* ~170 ms smoothing */
    float last_mag = 1;
    const float kr = 1 - expf(-(1.0f / s_cfg.hz) / 1.2f);   /* where it rests: ~1.2 s */
    float rest[3] = { 0, 0, 1 };
    bool was_paused = true;
    int over = 0;
    TickType_t last_shake = 0, last_move = 0, wake = xTaskGetTickCount();
    int fails = 0;
    for (;;) {
        vTaskDelayUntil(&wake, period);
        if (s_cfg.paused && s_cfg.paused()) {
            was_paused = true;
            continue;
        }
        uint8_t b[6];
        if (rd(REG_AX_L, b, 6) != ESP_OK) {
            if (++fails == 10) {
                ESP_LOGW(TAG, "reads failing; reconfiguring");
                configure();
                fails = 0;
            }
            continue;
        }
        fails = 0;
        float a[3];
        for (int i = 0; i < 3; i++) {
            a[i] = (int16_t)(b[2 * i] | b[2 * i + 1] << 8) / LSB_PER_G;
        }
        float mag = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        TickType_t now = xTaskGetTickCount();
        if ((fabsf(mag - 1) > 0.7f || fabsf(mag - last_mag) > 0.8f) && now - last_shake > pdMS_TO_TICKS(400)) {
            s_shakes++;
            last_shake = now;
        }
        last_mag = mag;
        if (was_paused) {
            /* Back from a pause: wherever it is now is where it rests. */
            memcpy(rest, a, sizeof(rest));
            was_paused = false;
        }
        float dx = a[0] - rest[0], dy = a[1] - rest[1], dz = a[2] - rest[2];
        over = sqrtf(dx * dx + dy * dy + dz * dz) > MOVE_G ? over + 1 : 0;
        if (over >= 2 && now - last_move > pdMS_TO_TICKS(300)) {
            s_moves++;
            last_move = now;
            if (s_cfg.on_move) s_cfg.on_move();
        }
        for (int i = 0; i < 3; i++) rest[i] += (a[i] - rest[i]) * kr;
        taskENTER_CRITICAL(&s_lock);
        for (int i = 0; i < 3; i++) {
            s_raw[i] = a[i];
            s_lp[i] += (a[i] - s_lp[i]) * k;
        }
        taskEXIT_CRITICAL(&s_lock);
    }
}

esp_err_t buddy_imu_start(const buddy_imu_config_t *config)
{
    if (s_ready || s_dev) {
        return ESP_OK;
    }
    s_cfg = *config;
    if (s_cfg.hz <= 0) {
        s_cfg.hz = 25;
    }
    esp_err_t err = ESP_ERR_NOT_FOUND;
    if (s_cfg.addr) {
        err = attach(s_cfg.addr);
    } else {
        err = attach(0x6B);
        if (err != ESP_OK) {
            err = attach(0x6A);
        }
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no QMI8658 found");
        return err;
    }
    ESP_RETURN_ON_ERROR(configure(), TAG, "configure");
    BaseType_t ok = s_cfg.stack_in_psram
        ? xTaskCreateWithCaps(poll_task, "buddy_imu", 3072, NULL, 3, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        : xTaskCreate(poll_task, "buddy_imu", 3072, NULL, 3, NULL);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_ready = true;
    ESP_LOGI(TAG, "QMI8658 ready at %d Hz", s_cfg.hz);
    return ESP_OK;
}

bool buddy_imu_ready(void) { return s_ready; }

void buddy_imu_accel(float out[3])
{
    taskENTER_CRITICAL(&s_lock);
    memcpy(out, s_lp, sizeof(s_lp));
    taskEXIT_CRITICAL(&s_lock);
}

void buddy_imu_raw(float out[3])
{
    taskENTER_CRITICAL(&s_lock);
    memcpy(out, s_raw, sizeof(s_raw));
    taskEXIT_CRITICAL(&s_lock);
}

uint32_t buddy_imu_shakes(void) { return s_shakes; }

uint32_t buddy_imu_moves(void) { return s_moves; }
