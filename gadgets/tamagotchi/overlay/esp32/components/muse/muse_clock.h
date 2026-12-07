#pragma once
/* The time of day, from the network, in the weather's time zone (muse_clock.c). */
#include <stdbool.h>
#include <time.h>

void muse_clock_tick(void);          /* now and then, from the UI */
bool muse_clock_now(struct tm *out); /* false until it's set and the zone known */

/* Times as Settings > Display says: 24-hour (the default) or 12-hour. */
#include <stddef.h>
void muse_clock_hm(char *b, size_t n, int hour, int min);       /* a clock: "09:05" or "9:05" */
void muse_clock_hm_ampm(char *b, size_t n, int hour, int min);  /* a time in words: "21:05" or "9:05 PM" */
void muse_clock_hour(char *b, size_t n, int hour);              /* an hour alone: "21" or "9PM" */
