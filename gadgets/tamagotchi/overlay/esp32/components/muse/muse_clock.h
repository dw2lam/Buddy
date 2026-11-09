#pragma once
/* The time of day, from the network, in the weather's time zone (muse_clock.c). */
#include <stdbool.h>
#include <time.h>

void muse_clock_tick(void);          /* now and then, from the UI */
bool muse_clock_now(struct tm *out); /* false until it's set and the zone known */
