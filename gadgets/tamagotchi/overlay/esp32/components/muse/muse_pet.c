/*
 * The pet: needs that change with time, care as a Tamagotchi's, and how it
 * takes being handled.
 *
 * Needs, 0..100: food, water, fun, energy, cleanliness and love. Food, water,
 * fun and love run down while it's awake (slower asleep); energy runs down
 * awake and fills asleep; cleanliness drops with every mess it makes.
 *
 * Care (the Care page, right of the face, and the face itself):
 *   Feed      a meal: food up; a while after eating it makes a mess
 *   Water     a drink: water up
 *   Play      fun up, energy down (too tired, it won't)
 *   Clean     the messes go, cleanliness full
 *   Medicine  cures it when it's sick (well, it won't take it)
 *   Lights    off, it sleeps (if it's at all tired); on, it wakes
 * A tap on it pets it (fun, love); a double tap feeds it.
 *
 * It falls sick if it's left messy (three messes for half an hour), starving
 * or parched for a couple of hours: then it looks ill till it has medicine.
 * It sleeps at night (22:00-07:00 by the clock) and naps when worn out, once
 * nobody has touched it for a couple of minutes; a touch wakes it. When a
 * need runs low it says so in a short bubble, now and then.
 *
 * Handling: shaken hard (six shakes in a few seconds) it feels queasy; turned
 * upside down or face down it panics, and is dizzy once put right; picked up
 * after a long rest it starts, then is glad; left alone a long while it gets
 * bored. (Three shakes making it grumpy is the avatar's own.)
 *
 * It never dies: neglect only shows in its face. Saved to NVS every few
 * minutes; time off counts too, once the clock is set.
 */
#include "muse_pet.h"

#include <math.h>
#include <string.h>
#include <time.h>

#include "buddy_avatar.h"
#include "buddy_imu.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "muse_clock.h"
#include "muse_pixel_buddy.h"
#include "muse_settings.h"
#include "muse_state.h"

static const char *TAG = "muse_pet";

#define SAVE_EVERY_US (5 * 60 * 1000000LL)
#define NAG_EVERY_US (20 * 60 * 1000000LL)
#define SETTLE_S 120             /* untouched this long before it dozes off */
#define MIN_US (60 * 1000000LL)

typedef struct {
    float food, water, fun, energy, clean, love;
    uint8_t poop, sick, lights_off, pad;
    int64_t poop_due_unix;  /* a mess is coming (after a meal), by the clock; 0 none */
    int64_t saved_unix;     /* when, by the clock; 0 if it wasn't set */
    uint32_t magic;
} pet_save_t;
#define PET_MAGIC 0x50455432u

static pet_save_t s_p = { 80, 80, 70, 80, 100, 60, 0, 0, 0, 0, 0, 0, PET_MAGIC };
static bool s_loaded, s_dirty, s_caught_up;
static int64_t s_last_save, s_last_tick, s_last_touch, s_last_nag, s_awake_until;
static bool s_asleep;
static uint32_t s_shakes_seen, s_moves_seen;
static int64_t s_shake_times[6];
static int64_t s_last_move;
static int64_t s_flipped_since;
static bool s_flipped;
static int64_t s_next_expr_at;
static int s_next_expr;
static float s_next_secs;
static int64_t s_last_bored;
static int64_t s_poop_due;        /* by esp_timer, while it's on */
static int64_t s_messy_since, s_starved_since, s_parched_since;
static int64_t s_bench_skip_us;   /* bench: time skipped ahead */

static inline float clampf(float v) { return v < 0 ? 0 : v > 100 ? 100 : v; }
static int64_t now_us(void) { return esp_timer_get_time() + s_bench_skip_us; }

static void express(buddy_av_expr_t e, float secs) { muse_pixel_express(e, secs); }

/* One face, then another when it's done (eating, then pleased). */
static void express_then(buddy_av_expr_t first, float secs, buddy_av_expr_t then, float then_secs)
{
    express(first, secs);
    s_next_expr = then;
    s_next_secs = then_secs;
    s_next_expr_at = now_us() + (int64_t)(secs * 1e6f);
}

static void touched(void)
{
    s_last_touch = now_us();
    if (s_asleep && !s_p.lights_off) {
        s_asleep = false;
        s_awake_until = now_us() + 90 * 1000000LL;   /* up a while, then it may drift off again */
        express_then(BUDDY_EXPR_YAWN, 1.4f, BUDDY_EXPR_SLEEPY, 2.5f);
    }
}

/* Asleep with the lights off: care can wait till morning. */
static bool sleeping_it_off(void)
{
    if (!s_asleep || !s_p.lights_off) return false;
    express(BUDDY_EXPR_SLEEPY, 1.5f);
    return true;
}

void muse_pet_tap(void)
{
    bool was_asleep = s_asleep;
    touched();
    if (was_asleep) return;   /* woken (or still asleep, lights off): that's all a tap does */
    s_p.fun = clampf(s_p.fun + 4);
    s_p.love = clampf(s_p.love + 3);
    s_dirty = true;
    express(s_p.sick ? BUDDY_EXPR_SICK : s_p.love > 55 ? BUDDY_EXPR_LOVE : BUDDY_EXPR_HAPPY, 1.6f);
}

void muse_pet_feed(void)
{
    touched();
    if (sleeping_it_off()) return;
    if (s_p.food > 92) {
        express(BUDDY_EXPR_SICK, 2.5f);   /* too full */
        s_p.love = clampf(s_p.love - 1);
    } else {
        s_p.food = clampf(s_p.food + 30);
        s_p.love = clampf(s_p.love + 2);
        express_then(BUDDY_EXPR_EATING, 1.8f, BUDDY_EXPR_HAPPY, 1.4f);
        /* What goes in: a mess in an hour and a half to three. */
        if (!s_poop_due) s_poop_due = now_us() + (90 + (esp_timer_get_time() / 1000 % 90)) * MIN_US;
    }
    s_dirty = true;
    ESP_LOGI(TAG, "fed: food %.0f", (double)s_p.food);
}

void muse_pet_water(void)
{
    touched();
    if (sleeping_it_off()) return;
    if (s_p.water > 92) {
        express(BUDDY_EXPR_BORED, 1.5f);   /* not thirsty */
    } else {
        s_p.water = clampf(s_p.water + 35);
        express_then(BUDDY_EXPR_EATING, 1.2f, BUDDY_EXPR_HAPPY, 1.2f);
    }
    s_dirty = true;
    ESP_LOGI(TAG, "watered: water %.0f", (double)s_p.water);
}

void muse_pet_play(void)
{
    touched();
    if (sleeping_it_off()) return;
    if (s_p.energy < 12 || s_p.sick) {
        express(s_p.sick ? BUDDY_EXPR_SICK : BUDDY_EXPR_SLEEPY, 2.5f);   /* not up to it */
        return;
    }
    s_p.fun = clampf(s_p.fun + 22);
    s_p.energy = clampf(s_p.energy - 6);
    s_p.water = clampf(s_p.water - 4);
    s_p.love = clampf(s_p.love + 3);
    s_dirty = true;
    muse_pixel_poke();
    express(BUDDY_EXPR_LOVE, 2.2f);
    ESP_LOGI(TAG, "played: fun %.0f", (double)s_p.fun);
}

void muse_pet_clean(void)
{
    touched();
    bool had = s_p.poop > 0 || s_p.clean < 90;
    s_p.poop = 0;
    s_p.clean = 100;
    s_messy_since = 0;
    muse_pixel_set_poop(0);
    s_dirty = true;
    if (!s_asleep) express(had ? BUDDY_EXPR_HAPPY : BUDDY_EXPR_BORED, 1.5f);
    ESP_LOGI(TAG, "cleaned");
}

void muse_pet_medicine(void)
{
    touched();
    if (sleeping_it_off()) return;
    if (!s_p.sick) {
        express(BUDDY_EXPR_SAD, 1.6f);   /* it's well: no thank you */
        return;
    }
    s_p.sick = 0;
    s_p.love = clampf(s_p.love + 4);
    s_dirty = true;
    express_then(BUDDY_EXPR_SICK, 1.0f, BUDDY_EXPR_HAPPY, 1.8f);
    ESP_LOGI(TAG, "medicine: well again");
}

void muse_pet_lights(void)
{
    s_last_touch = now_us();
    s_p.lights_off = !s_p.lights_off;
    s_dirty = true;
    if (s_p.lights_off) {
        if (s_p.energy < 90) {
            s_asleep = true;
            express(BUDDY_EXPR_YAWN, 1.5f);
        } else {
            express(BUDDY_EXPR_BORED, 2.0f);   /* not tired: it'll lie awake */
        }
    } else if (s_asleep) {
        s_asleep = false;
        s_awake_until = now_us() + 5 * MIN_US;
        express_then(BUDDY_EXPR_YAWN, 1.4f, BUDDY_EXPR_SLEEPY, 2.0f);
    }
    ESP_LOGI(TAG, "lights %s", s_p.lights_off ? "off" : "on");
}

void muse_pet_needs(muse_pet_needs_t *n)
{
    n->food = s_p.food;
    n->water = s_p.water;
    n->fun = s_p.fun;
    n->energy = s_p.energy;
    n->clean = s_p.clean;
    n->love = s_p.love;
    n->poop = s_p.poop;
    n->sick = s_p.sick;
    n->asleep = s_asleep;
    n->lights_off = s_p.lights_off;
}

bool muse_pet_asleep(void) { return s_asleep; }

void muse_pet_bench_set(float food, float fun, float energy, float love)
{
    s_p.food = clampf(food);
    s_p.fun = clampf(fun);
    s_p.energy = clampf(energy);
    s_p.love = clampf(love);
    s_dirty = true;
}

void muse_pet_bench_skip(int minutes) { s_bench_skip_us += (int64_t)minutes * MIN_US; }

void muse_pet_bench_poop(int n)
{
    s_p.poop = (uint8_t)(n < 0 ? 0 : n > 3 ? 3 : n);
    muse_pixel_set_poop(s_p.poop);
    s_dirty = true;
}

void muse_pet_bench_sick(bool sick)
{
    s_p.sick = sick;
    s_dirty = true;
}

/* Hours by the clock it's been off, run as if it slept through them. */
static void catch_up(void)
{
    if (s_caught_up) return;
    struct tm tm;
    if (!muse_clock_now(&tm)) return;
    s_caught_up = true;
    time_t now = time(NULL);
    if (s_p.poop_due_unix && now >= s_p.poop_due_unix && s_p.poop < 3) {
        s_p.poop++;
        s_p.clean = clampf(s_p.clean - 25);
        s_p.poop_due_unix = 0;
    } else if (s_p.poop_due_unix > now) {
        s_poop_due = now_us() + (int64_t)(s_p.poop_due_unix - now) * 1000000LL;
    }
    if (!s_p.saved_unix || now <= s_p.saved_unix) return;
    float h = fminf((float)(now - s_p.saved_unix) / 3600.0f, 72);
    s_p.food = clampf(s_p.food - 5 * h);
    s_p.water = clampf(s_p.water - 6 * h);
    s_p.fun = clampf(s_p.fun - 4 * h);
    s_p.love = clampf(s_p.love - 1.5f * h);
    s_p.energy = clampf(s_p.energy + 6 * h);
    s_p.clean = clampf(s_p.clean - 1 * h);
    s_dirty = true;
    ESP_LOGI(TAG, "off %.1f h: food %.0f water %.0f fun %.0f energy %.0f love %.0f", (double)h, (double)s_p.food,
             (double)s_p.water, (double)s_p.fun, (double)s_p.energy, (double)s_p.love);
}

static void save(void)
{
    struct tm tm;
    bool clock = muse_clock_now(&tm);
    s_p.saved_unix = clock ? (int64_t)time(NULL) : s_p.saved_unix;
    s_p.poop_due_unix = clock && s_poop_due ? (int64_t)time(NULL) + (s_poop_due - now_us()) / 1000000 : 0;
    s_p.magic = PET_MAGIC;
    muse_settings_pet_save(&s_p, sizeof(s_p));
    s_dirty = false;
    s_last_save = now_us();
}

static bool night(void)
{
    struct tm tm;
    if (!muse_clock_now(&tm)) return false;
    return tm.tm_hour >= 22 || tm.tm_hour < 7;
}

/* The face it rests in, from its needs. */
static buddy_av_expr_t mood(void)
{
    if (s_p.sick) return BUDDY_EXPR_SICK;
    if (s_p.food < 15 || s_p.water < 15 || s_p.love < 12) return BUDDY_EXPR_SAD;
    if (s_p.energy < 18) return BUDDY_EXPR_SLEEPY;
    if (s_p.fun < 25) return BUDDY_EXPR_BORED;
    return BUDDY_EXPR_NONE;
}

/* Now and then, a word about what it needs (a hint: it goes by itself). */
static void nag(int64_t t)
{
    if (s_asleep || t - s_last_nag < NAG_EVERY_US) return;
    const char *say = s_p.sick ? "I DON'T FEEL WELL"
                      : s_p.food < 25 ? "I'M HUNGRY"
                      : s_p.water < 25 ? "I'M THIRSTY"
                      : s_p.poop >= 2 ? "IT'S MESSY IN HERE"
                      : s_p.fun < 25 ? "PLAY WITH ME?"
                      : s_p.energy < 15 ? "SO SLEEPY..."
                      : s_p.love < 20 ? "DO YOU STILL LIKE ME?" : NULL;
    if (!say || muse_state_hint_pending()) return;
    char cur[8];
    uint32_t v = 0;
    muse_state_caption(cur, sizeof(cur), &v);
    if (cur[0]) return;   /* something else is up there */
    s_last_nag = t;
    muse_state_set_hint(say);
}

/* Upside down (standing) or face down: the chip reads +1 g on X or Z then
 * (it reads -1 g on X upright, -1 g on Z face up). */
static void handling(int64_t t, bool idle)
{
    if (!buddy_imu_ready()) return;
    if (!muse_settings_avatar_tilt()) {
        /* Motion off (the default): no reactions to being turned over, shaken
         * or picked up; the counts are kept so turning it on starts fresh. */
        s_shakes_seen = buddy_imu_shakes();
        s_moves_seen = buddy_imu_moves();
        s_flipped_since = 0;
        return;
    }
    float a[3];
    buddy_imu_accel(a);
    bool flipped = a[0] > 0.65f || a[2] > 0.65f;
    if (flipped) {
        if (!s_flipped_since) s_flipped_since = t;
        if (!s_flipped && t - s_flipped_since > 600000 && idle) {
            s_flipped = true;
            touched();
            express(BUDDY_EXPR_SCARED, 3600);   /* held till it is put right */
            s_p.love = clampf(s_p.love - 2);
            s_dirty = true;
        }
    } else {
        s_flipped_since = 0;
        if (s_flipped) {
            s_flipped = false;
            muse_pixel_dizzy();
            express_then(BUDDY_EXPR_SURPRISED, 0.8f, BUDDY_EXPR_HAPPY, 1.2f);
        }
    }
    /* Shaken hard: six shakes inside 8 s. */
    uint32_t n = buddy_imu_shakes();
    while (s_shakes_seen != n) {
        s_shakes_seen++;
        memmove(&s_shake_times[0], &s_shake_times[1], sizeof(s_shake_times) - sizeof(s_shake_times[0]));
        s_shake_times[5] = t;
        touched();
        if (s_shake_times[0] && t - s_shake_times[0] < 8000000) {
            memset(s_shake_times, 0, sizeof(s_shake_times));
            express(BUDDY_EXPR_SICK, 4);
            s_p.love = clampf(s_p.love - 4);
            s_p.fun = clampf(s_p.fun + 2);
            s_dirty = true;
            ESP_LOGI(TAG, "shaken queasy");
        }
    }
    /* Picked up after a long rest. */
    uint32_t m = buddy_imu_moves();
    if (m != s_moves_seen) {
        s_moves_seen = m;
        if (s_last_move && t - s_last_move > 10 * MIN_US && idle && !s_flipped) {
            touched();
            express_then(BUDDY_EXPR_SURPRISED, 1.0f, BUDDY_EXPR_HAPPY, 1.5f);
        }
        s_last_move = t;
    }
}

/* Falls sick when messy, starving or parched for long enough. */
static void health(int64_t t)
{
    s_messy_since = s_p.poop >= 3 ? (s_messy_since ? s_messy_since : t) : 0;
    s_starved_since = s_p.food < 5 ? (s_starved_since ? s_starved_since : t) : 0;
    s_parched_since = s_p.water < 5 ? (s_parched_since ? s_parched_since : t) : 0;
    bool ill = (s_messy_since && t - s_messy_since > 30 * MIN_US) || (s_starved_since && t - s_starved_since > 120 * MIN_US) ||
               (s_parched_since && t - s_parched_since > 120 * MIN_US);
    if (ill && !s_p.sick) {
        s_p.sick = 1;
        s_dirty = true;
        ESP_LOGI(TAG, "fell sick");
    }
}

void muse_pet_tick(bool idle)
{
    if (!s_loaded) {
        s_loaded = true;
        pet_save_t p;
        if (muse_settings_pet_load(&p, sizeof(p)) && p.magic == PET_MAGIC) s_p = p;
        s_last_touch = s_last_move = s_last_tick = now_us();
        s_shakes_seen = buddy_imu_shakes();
        s_moves_seen = buddy_imu_moves();
        s_last_nag = now_us() - NAG_EVERY_US + MIN_US;   /* nothing in its first minute */
        s_asleep = s_p.lights_off;
        muse_pixel_set_poop(s_p.poop);
    }
    int64_t t = now_us();
    handling(t, idle);
    if (s_next_expr_at && t >= s_next_expr_at) {
        s_next_expr_at = 0;
        express((buddy_av_expr_t)s_next_expr, s_next_secs);
    }
    /* Not idle (talking to Muse): that's company too. */
    if (!idle) s_last_touch = t;
    if (t - s_last_tick < 1000000) return;
    float h = (float)(t - s_last_tick) / 3.6e9f;
    s_last_tick = t;
    catch_up();

    /* A mess, a while after a meal. */
    if (s_poop_due && t >= s_poop_due && !s_asleep) {
        s_poop_due = 0;
        if (s_p.poop < 3) s_p.poop++;
        s_p.clean = clampf(s_p.clean - 25);
        muse_pixel_set_poop(s_p.poop);
        express(BUDDY_EXPR_SURPRISED, 1.0f);
        s_dirty = true;
        ESP_LOGI(TAG, "made a mess (%d)", s_p.poop);
    }

    /* Asleep: lights off, or at night, or worn out, once left alone a while. */
    bool alone = (t - s_last_touch) / 1000000 > SETTLE_S && t > s_awake_until;
    bool sleep = s_p.lights_off ? (s_asleep || s_p.energy < 90)
                                : idle && alone && (night() || s_p.energy < 15 || (s_asleep && s_p.energy < 65));
    if (s_p.lights_off && s_asleep && s_p.energy >= 100) sleep = false;   /* slept its fill: up */
    if (sleep != s_asleep) {
        s_asleep = sleep;
        ESP_LOGI(TAG, "%s", sleep ? "dozes off" : "wakes up");
        if (sleep) express(BUDDY_EXPR_YAWN, 1.5f);
        s_dirty = true;
    }
    muse_pixel_pet_asleep(s_asleep);
    if (s_asleep) {
        s_p.energy = clampf(s_p.energy + 14 * h);
        s_p.food = clampf(s_p.food - 2 * h);
        s_p.water = clampf(s_p.water - 2 * h);
        s_p.fun = clampf(s_p.fun - 1 * h);
    } else {
        s_p.energy = clampf(s_p.energy - 5 * h);
        s_p.food = clampf(s_p.food - 7 * h);
        s_p.water = clampf(s_p.water - 9 * h);
        s_p.fun = clampf(s_p.fun - 9 * h);
        s_p.love = clampf(s_p.love - 2 * h);
    }
    s_p.clean = clampf(s_p.clean - 1 * h);
    health(t);
    s_dirty = true;
    muse_pixel_set_mood(mood());

    /* Alone a long while, awake: bored, now and then. */
    if (idle && !s_asleep && (t - s_last_touch) > 45 * MIN_US && t - s_last_bored > 3 * MIN_US) {
        s_last_bored = t;
        express(BUDDY_EXPR_BORED, 4);
    }
    if (idle) nag(t);
    if (s_dirty && t - s_last_save > SAVE_EVERY_US) save();
}

void muse_pet_save_now(void)
{
    if (s_loaded) save();
}
