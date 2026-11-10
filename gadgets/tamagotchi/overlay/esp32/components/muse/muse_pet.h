#pragma once
/* The pet's needs, care and reactions (muse_pet.c). On the UI task. */
#include <stdbool.h>

/* Each frame; idle: the face is up and nothing's going on (no voice turn). */
void muse_pet_tick(bool idle);
void muse_pet_tap(void);
void muse_pet_feed(void);
void muse_pet_play(void);
void muse_pet_stats(float *food, float *fun, float *energy, float *love);
bool muse_pet_asleep(void);
void muse_pet_save_now(void);
/* Bench (pet=, pet.skip=). */
void muse_pet_bench_set(float food, float fun, float energy, float love);
void muse_pet_bench_skip(int minutes);
