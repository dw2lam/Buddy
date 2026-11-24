#pragma once
/* The pet's needs, care and reactions (muse_pet.c). On the UI task. */
#include <stdbool.h>

typedef struct {
    float food, water, fun, energy, clean, love;   /* 0..100 */
    int poop;                                      /* messes, 0..3 */
    bool sick, asleep, lights_off;
} muse_pet_needs_t;

/* Each frame; idle: the face is up and nothing's going on (no voice turn). */
void muse_pet_tick(bool idle);
/* Care. */
void muse_pet_tap(void);
void muse_pet_feed(void);
void muse_pet_water(void);
void muse_pet_play(void);
void muse_pet_clean(void);
void muse_pet_medicine(void);
void muse_pet_lights(void);
void muse_pet_needs(muse_pet_needs_t *out);
bool muse_pet_asleep(void);
void muse_pet_save_now(void);
/* Bench (pet=, pet.skip=, pet.poop=, pet.sick=). */
void muse_pet_bench_set(float food, float fun, float energy, float love);
void muse_pet_bench_skip(int minutes);
void muse_pet_bench_poop(int n);
void muse_pet_bench_sick(bool sick);

/* Care, over the face (muse_care.c): swipe left on Muse for it. */
#include "lvgl.h"
void muse_care_build(lv_obj_t *face);
void muse_care_tick(void);
void muse_care_open(void);
void muse_care_close(void);
bool muse_care_is_open(void);
/* Do one of Care's six (0 Feed, Water, Play, Clean, Medicine, 5 Lights), as its button does. */
void muse_care_act(int i);
