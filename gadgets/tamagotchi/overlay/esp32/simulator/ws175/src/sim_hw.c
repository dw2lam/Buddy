/*
 * The board's chips, at register level, so core/buddy_power and core/buddy_imu
 * run unchanged:
 *
 *   I2C bus (SDA 15 / SCL 14, 400 kHz)
 *     0x34  AXP2101 PMU: battery %, VBAT, VBUS, charge state and phase, the
 *           PWR key's edge/short/long latches (write-1-to-clear), the 10 s
 *           hold-off power-off, soft power-off (REG10 bit0), rails.
 *     0x6B  QMI8658 IMU: WHO_AM_I 0x05, reset, CTRL1/2/7, accel at +-2 g
 *           (16384 LSB/g), from the panel's tilt plus shake and nudge.
 *   GPIO
 *     0     BOOT button (talk), active low with pull-up
 *     16, 17, 18  the case's buttons A, B, C (muse_buttons.c), pulled down: sim.btn
 *
 * Writes are logged at debug level; unknown registers read back what was
 * written (0 at reset).
 */
#include <math.h>
#include "buddy_board/waveshare_s3_amoled_175.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "sim.h"

static const char *TAG = "sim_hw";

/* ======================= I2C bus ======================= */

typedef struct chip {
    uint8_t addr;
    uint8_t regs[256];
    pthread_mutex_t lock;
    void (*on_write)(struct chip *c, uint8_t reg, uint8_t v);
    uint8_t (*on_read)(struct chip *c, uint8_t reg);
} chip_t;

struct sim_i2c_bus { int port; };
struct sim_i2c_dev { chip_t *chip; uint16_t addr; };

static struct sim_i2c_bus s_bus = { 1 };
static chip_t s_axp, s_qmi;

static chip_t *chip_at(uint16_t addr)
{
    if (addr == 0x34) return &s_axp;
    if (addr == 0x6B) return &s_qmi;
    return NULL;
}

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *cfg, i2c_master_bus_handle_t *out)
{
    (void)cfg;
    *out = &s_bus;
    return ESP_OK;
}

esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t bus) { (void)bus; return ESP_OK; }

esp_err_t bsp_i2c_init(void) { return ESP_OK; }
i2c_master_bus_handle_t bsp_i2c_get_handle(void) { return &s_bus; }

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *cfg,
                                    i2c_master_dev_handle_t *out)
{
    (void)bus;
    struct sim_i2c_dev *d = calloc(1, sizeof(*d));
    d->addr = cfg->device_address;
    d->chip = chip_at(cfg->device_address);
    *out = d;
    return ESP_OK;   /* as ESP-IDF: adding never probes; the first transfer NACKs */
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t dev)
{
    free(dev);
    return ESP_OK;
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t addr, int timeout_ms)
{
    (void)bus;
    (void)timeout_ms;
    return chip_at(addr) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

/* A write: register address, then data bytes at auto-incrementing registers. */
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t *buf, size_t n, int timeout_ms)
{
    (void)timeout_ms;
    chip_t *c = dev->chip;
    if (!c) return ESP_FAIL;   /* NACK */
    if (!n) return ESP_OK;
    pthread_mutex_lock(&c->lock);
    uint8_t reg = buf[0];
    for (size_t i = 1; i < n; i++, reg++) {
        if (c->on_write) c->on_write(c, reg, buf[i]);
        else c->regs[reg] = buf[i];
    }
    pthread_mutex_unlock(&c->lock);
    return ESP_OK;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t *w, size_t wn, uint8_t *r, size_t rn,
                                      int timeout_ms)
{
    (void)timeout_ms;
    chip_t *c = dev->chip;
    if (!c) return ESP_FAIL;
    if (!wn) return ESP_ERR_INVALID_ARG;
    pthread_mutex_lock(&c->lock);
    uint8_t reg = w[0];
    for (size_t i = 0; i < rn; i++, reg++) {
        r[i] = c->on_read ? c->on_read(c, reg) : c->regs[reg];
    }
    pthread_mutex_unlock(&c->lock);
    return ESP_OK;
}

esp_err_t i2c_master_receive(i2c_master_dev_handle_t dev, uint8_t *buf, size_t n, int timeout_ms)
{
    (void)timeout_ms;
    if (!dev->chip) return ESP_FAIL;
    memset(buf, 0, n);
    return ESP_OK;
}

/* ======================= AXP2101 ======================= */

#define AXP_STATUS1 0x00
#define AXP_STATUS2 0x01
#define AXP_COMMON_CFG 0x10
#define AXP_PWROFF_EN 0x22
#define AXP_IRQ_LEVEL 0x27
#define AXP_VBAT_H 0x34
#define AXP_VBAT_L 0x35
#define AXP_INTEN2 0x41
#define AXP_INTSTS1 0x48
#define AXP_INTSTS2 0x49
#define AXP_INTSTS3 0x4A
#define AXP_ICC 0x62
#define AXP_BAT_PERCENT 0xA4

#define PKEY_POS_EDGE (1u << 0)
#define PKEY_NEG_EDGE (1u << 1)
#define PKEY_LONG (1u << 2)
#define PKEY_SHORT (1u << 3)

static int64_t s_pwr_down_us;   /* PWR held since; 0 = up */
static bool s_pwr_long_sent;
static double s_pct_exact;
static int64_t s_last_tick;

/* Open-circuit voltage of a Li-ion cell against its charge. */
static int ocv_mv(int pct, bool charging)
{
    static const int T[11] = { 3200, 3600, 3680, 3740, 3780, 3820, 3860, 3920, 3980, 4060, 4180 };
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    int i = pct >= 100 ? 9 : pct / 10;
    int v = T[i] + (T[i + 1] - T[i]) * (pct - i * 10) / 10;
    return v + (charging ? 70 : 0);
}

static bool charging(void)
{
    return g_sim.usb && g_sim.battery_present && g_sim.charge_enabled && g_sim.battery_pct < 100;
}

static uint8_t axp_read(chip_t *c, uint8_t reg)
{
    int pct = g_sim.battery_pct;
    switch (reg) {
    case AXP_STATUS1:
        return (uint8_t)((g_sim.usb ? 1u << 5 : 0) | (g_sim.battery_present ? 1u << 3 : 0));
    case AXP_STATUS2: {
        /* bits[6:5]: 01 charging, 10 discharging, 00 standby; bits[2:0]: 2 CC, 3 CV, 4 done */
        uint8_t dir = charging() ? 0x20 : g_sim.usb ? 0x00 : 0x40;
        uint8_t phase = charging() ? (pct < 80 ? 2 : 3) : g_sim.usb && pct >= 100 ? 4 : 0;
        return dir | phase;
    }
    case AXP_BAT_PERCENT:
        return (uint8_t)(g_sim.battery_present ? pct : 0x7F);
    case AXP_VBAT_H:
        return (uint8_t)((ocv_mv(pct, charging()) >> 8) & 0x1F);
    case AXP_VBAT_L:
        return (uint8_t)(ocv_mv(pct, charging()) & 0xFF);
    default:
        return c->regs[reg];
    }
}

static void axp_write(chip_t *c, uint8_t reg, uint8_t v)
{
    if (reg >= AXP_INTSTS1 && reg <= AXP_INTSTS3) {
        c->regs[reg] &= (uint8_t)~v;   /* write 1 to clear */
        return;
    }
    c->regs[reg] = v;
    if (reg == AXP_COMMON_CFG && (v & 0x01)) {
        ESP_LOGW(TAG, "AXP2101: soft power-off (REG10 bit0) - the board is off; PWR turns it on");
        g_sim.powered_off = true;
    }
}

/* Latches a PWR key event, if its interrupt is enabled (REG41). */
static void axp_latch(uint8_t bits)
{
    pthread_mutex_lock(&s_axp.lock);
    s_axp.regs[AXP_INTSTS2] |= bits & s_axp.regs[AXP_INTEN2];
    pthread_mutex_unlock(&s_axp.lock);
}

void sim_board_power_key(bool down)
{
    if (down == g_sim.pwr_held) return;
    g_sim.pwr_held = down;
    if (down) {
        s_pwr_down_us = sim_uptime_us();
        s_pwr_long_sent = false;
        axp_latch(PKEY_NEG_EDGE);
    } else {
        int64_t held = sim_uptime_us() - s_pwr_down_us;
        s_pwr_down_us = 0;
        axp_latch(PKEY_POS_EDGE | (held < 1500000 ? PKEY_SHORT : 0));
    }
}

/* ======================= QMI8658 ======================= */

#define QMI_WHO 0x00
#define QMI_REV 0x01
#define QMI_CTRL7 0x08
#define QMI_AX_L 0x35
#define QMI_RESET 0x60

static float s_noise_state;

static float noise(float amp)
{
    s_noise_state = s_noise_state * 0.6f + ((float)(arc4random() % 2001) / 1000.0f - 1.0f) * 0.4f;
    return s_noise_state * amp;
}

/* What the chip reads, from the panel's pose: roll leans the screen left or
 * right (screen x is chip Y), pitch tips it back toward lying face up (chip
 * Z). Gravity is chip +X standing upright (screen down), but an accelerometer
 * reads the push against it: -1 g on X upright, -1 g on Z face up, as the
 * board does. */
static void accel_g(float a[3])
{
    float roll = g_sim.tilt_x_deg * (float)M_PI / 180, pitch = g_sim.tilt_y_deg * (float)M_PI / 180;
    a[0] = -cosf(roll) * cosf(pitch);
    a[1] = -sinf(roll) * cosf(pitch);
    a[2] = -sinf(pitch);
    int64_t now = sim_uptime_us();
    if (now < g_sim.shake_until_us) {
        /* Jolts of 1.5-2.5 g, flipping direction several times a second. */
        float phase = (float)(now % 160000) / 160000.0f;
        float j = (phase < 0.5f ? 1 : -1) * (1.5f + (float)(arc4random() % 100) / 100.0f);
        a[0] += j * 0.8f;
        a[1] += j * 0.6f;
    } else if (now < g_sim.nudge_until_us) {
        /* Picked up: a slow wobble of ~0.2 g. */
        float t = (float)(g_sim.nudge_until_us - now) / 1e6f;
        a[1] += 0.2f * sinf(t * 12);
        a[2] += 0.15f * cosf(t * 9);
    }
    for (int i = 0; i < 3; i++) a[i] += noise(0.004f);
}

static uint8_t qmi_read(chip_t *c, uint8_t reg)
{
    if (reg == QMI_WHO) return 0x05;
    if (reg == QMI_REV) return 0x7C;
    if (reg >= QMI_AX_L && reg < QMI_AX_L + 6) {
        if (!(c->regs[QMI_CTRL7] & 0x01)) return 0;   /* accelerometer off */
        /* Sampled once per burst: the read of AX_L latches all three axes. */
        static int16_t s_latched[3];
        if (reg == QMI_AX_L) {
            float a[3];
            accel_g(a);
            for (int i = 0; i < 3; i++) {
                float v = a[i] * 16384.0f;
                s_latched[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            }
        }
        int i = (reg - QMI_AX_L) / 2;
        return (uint8_t)((reg - QMI_AX_L) % 2 ? (uint16_t)s_latched[i] >> 8 : (uint16_t)s_latched[i] & 0xFF);
    }
    return c->regs[reg];
}

static void qmi_write(chip_t *c, uint8_t reg, uint8_t v)
{
    if (reg == QMI_RESET && v == 0xB0) {
        memset(c->regs, 0, sizeof(c->regs));
        return;
    }
    c->regs[reg] = v;
}

/* ======================= GPIO ======================= */

typedef struct {
    bool input, pullup, intr_on;
    int level;            /* driven from outside (buttons) */
    gpio_int_type_t intr;
    gpio_isr_t isr;
    void *arg;
} pin_t;

static pin_t s_pins[GPIO_NUM_MAX];
static pthread_mutex_t s_gpio_lock = PTHREAD_MUTEX_INITIALIZER;

static bool valid(gpio_num_t g) { return g >= 0 && g < GPIO_NUM_MAX; }

esp_err_t gpio_config(const gpio_config_t *cfg)
{
    for (int g = 0; g < GPIO_NUM_MAX; g++) {
        if (!(cfg->pin_bit_mask & (1ULL << g))) continue;
        s_pins[g].input = cfg->mode & GPIO_MODE_INPUT;
        s_pins[g].pullup = cfg->pull_up_en;
        if (cfg->pull_down_en) s_pins[g].level = 0;   /* held low until something drives it */
        s_pins[g].intr = cfg->intr_type;
    }
    return ESP_OK;
}

esp_err_t gpio_reset_pin(gpio_num_t g) { if (valid(g)) memset(&s_pins[g], 0, sizeof(pin_t)); return ESP_OK; }
esp_err_t gpio_set_direction(gpio_num_t g, gpio_mode_t m) { if (valid(g)) s_pins[g].input = m & GPIO_MODE_INPUT; return ESP_OK; }
esp_err_t gpio_set_level(gpio_num_t g, uint32_t level) { (void)g; (void)level; return ESP_OK; }
esp_err_t gpio_set_pull_mode(gpio_num_t g, int pull) { (void)g; (void)pull; return ESP_OK; }
esp_err_t gpio_pullup_en(gpio_num_t g) { if (valid(g)) s_pins[g].pullup = true; return ESP_OK; }
esp_err_t gpio_hold_en(gpio_num_t g) { (void)g; return ESP_OK; }
esp_err_t gpio_hold_dis(gpio_num_t g) { (void)g; return ESP_OK; }

/* Buttons pull their line low when pressed; idle, the pull-up holds it high. */
int gpio_get_level(gpio_num_t g)
{
    if (!valid(g)) return 0;
    if (g == 0) return g_sim.boot_held ? 0 : 1;
    return s_pins[g].level;
}

static void maybe_interrupt(gpio_num_t g)
{
    pin_t *p = &s_pins[g];
    if (!p->intr_on || !p->isr) return;
    int lv = gpio_get_level(g);
    bool fire = (p->intr == GPIO_INTR_LOW_LEVEL && lv == 0) || (p->intr == GPIO_INTR_HIGH_LEVEL && lv == 1) ||
                p->intr == GPIO_INTR_ANYEDGE || (p->intr == GPIO_INTR_NEGEDGE && lv == 0) ||
                (p->intr == GPIO_INTR_POSEDGE && lv == 1);
    if (fire) p->isr(p->arg);
}

void sim_gpio_set_input(gpio_num_t g, int level)
{
    if (!valid(g)) return;
    pthread_mutex_lock(&s_gpio_lock);
    s_pins[g].level = level;
    pthread_mutex_unlock(&s_gpio_lock);
    maybe_interrupt(g);
}

void sim_board_case_button(int i, bool down)
{
    static const gpio_num_t PINS[] = { BUDDY_BUTTON_GPIO_A, BUDDY_BUTTON_GPIO_B, BUDDY_BUTTON_GPIO_C };
    if (i < 0 || i > 2) return;
    g_sim.case_held[i] = down;
    sim_gpio_set_input(PINS[i], down ? 1 : 0);
}

void sim_board_boot_key(bool down)
{
    g_sim.boot_held = down;
    maybe_interrupt(0);
}

esp_err_t gpio_set_intr_type(gpio_num_t g, gpio_int_type_t t) { if (valid(g)) s_pins[g].intr = t; return ESP_OK; }
esp_err_t gpio_intr_enable(gpio_num_t g)
{
    if (!valid(g)) return ESP_ERR_INVALID_ARG;
    s_pins[g].intr_on = true;
    maybe_interrupt(g);
    return ESP_OK;
}
esp_err_t gpio_intr_disable(gpio_num_t g) { if (valid(g)) s_pins[g].intr_on = false; return ESP_OK; }
esp_err_t gpio_install_isr_service(int flags) { (void)flags; return ESP_OK; }
esp_err_t gpio_isr_handler_add(gpio_num_t g, gpio_isr_t isr, void *arg)
{
    if (!valid(g)) return ESP_ERR_INVALID_ARG;
    s_pins[g].isr = isr;
    s_pins[g].arg = arg;
    return ESP_OK;
}
esp_err_t gpio_isr_handler_remove(gpio_num_t g) { if (valid(g)) s_pins[g].isr = NULL; return ESP_OK; }
esp_err_t gpio_wakeup_enable(gpio_num_t g, gpio_int_type_t t) { (void)g; (void)t; return ESP_OK; }
esp_err_t gpio_wakeup_disable(gpio_num_t g) { (void)g; return ESP_OK; }

/* ======================= the board's clock: key timing, battery ======================= */

static void *hw_tick(void *arg)
{
    (void)arg;
    pthread_setname_np("sim_hw");
    s_last_tick = sim_uptime_us();
    s_pct_exact = g_sim.battery_pct;
    for (;;) {
        sim_sleep_us(20000);
        int64_t now = sim_uptime_us();
        double dt = (now - s_last_tick) / 1e6;
        s_last_tick = now;

        /* PWR held: a long-press latch past ~1.5 s (REG27's default), and with
         * REG22 bit1 the PMU cuts the power past the hold-off (REG27[3:2]). */
        if (s_pwr_down_us) {
            int64_t held = now - s_pwr_down_us;
            if (!s_pwr_long_sent && held >= 1500000) {
                s_pwr_long_sent = true;
                axp_latch(PKEY_LONG);
            }
            static const int OFF_S[] = { 4, 6, 8, 10 };
            int off_s = OFF_S[(s_axp.regs[AXP_IRQ_LEVEL] >> 2) & 3];
            if ((s_axp.regs[AXP_PWROFF_EN] & 0x02) && held >= (int64_t)off_s * 1000000 && !g_sim.powered_off) {
                ESP_LOGW(TAG, "AXP2101: PWR held %d s - power cut", off_s);
                g_sim.powered_off = true;
            }
        }

        /* The cell: charging at ~1 %/20 s on USB, draining ~1 %/3 min on battery.
         * A slider move resets the exact value. */
        if ((int)s_pct_exact != g_sim.battery_pct) s_pct_exact = g_sim.battery_pct;
        if (g_sim.battery_present && !g_sim.powered_off) {
            double k = g_sim.batt_rate > 0 ? g_sim.batt_rate : 1;
            if (charging()) s_pct_exact += k * dt / 20.0;
            else if (!g_sim.usb) s_pct_exact -= k * dt / 180.0;
            if (s_pct_exact > 100) s_pct_exact = 100;
            if (s_pct_exact < 0) s_pct_exact = 0;
            g_sim.battery_pct = (int)s_pct_exact;
        }
    }
    return NULL;
}

void sim_hw_init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&s_axp.lock, &a);
    pthread_mutex_init(&s_qmi.lock, &a);
    s_axp.addr = 0x34;
    s_axp.on_read = axp_read;
    s_axp.on_write = axp_write;
    /* Power-on defaults the firmware reads before changing. */
    s_axp.regs[AXP_COMMON_CFG] = 0x04;   /* 16 s PWR shutdown on, as shipped */
    s_axp.regs[AXP_IRQ_LEVEL] = 0x1C;
    s_axp.regs[AXP_PWROFF_EN] = 0x06;
    s_axp.regs[0x30] = 0x0B;             /* ADC enables */
    s_axp.regs[0x40] = 0xCC;             /* INTEN1..3 as reset */
    s_axp.regs[0x41] = 0xFC;
    s_axp.regs[0x42] = 0x00;
    s_axp.regs[AXP_ICC] = 0x08;          /* 200 mA */
    s_axp.regs[0x80] = 0x1F;             /* DCDC1-5 on */
    s_axp.regs[0x90] = 0xFF;             /* every LDO on */
    s_axp.regs[0x91] = 0x01;
    s_qmi.addr = 0x6B;
    s_qmi.on_read = qmi_read;
    s_qmi.on_write = qmi_write;
    for (int g = 0; g < GPIO_NUM_MAX; g++) s_pins[g].level = 1;   /* pulled up */
    pthread_t th;
    pthread_create(&th, NULL, hw_tick, NULL);
    pthread_detach(th);
}

void sim_hw_status(char *out, size_t cap)
{
    snprintf(out, cap, "battery=%d%%%s usb=%d charging=%d vbat=%dmV pwr=%d boot=%d tilt=%.0f,%.0f off=%d",
             g_sim.battery_pct, g_sim.battery_present ? "" : "(none)", g_sim.usb, charging(),
             ocv_mv(g_sim.battery_pct, charging()), g_sim.pwr_held, g_sim.boot_held, (double)g_sim.tilt_x_deg,
             (double)g_sim.tilt_y_deg, g_sim.powered_off);
}
