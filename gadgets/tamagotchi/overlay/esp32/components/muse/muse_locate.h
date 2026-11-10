#pragma once
/* Where the gadget is without GPS, from the Wi-Fi around it (see muse_locate.c). */
#include <stdbool.h>
#include <stdint.h>

/* Looks again in the background (at most every 2 minutes; needs Wi-Fi). */
void muse_locate_request(void);
/* The same, looking again if the last look is older than secs (15 at least):
 * the locate button, and directions without GPS. */
void muse_locate_request_within(int secs);
/* The last fix: false if none yet. acc_m: its accuracy radius; age in seconds. */
bool muse_locate_get(double *lat, double *lon, float *acc_m, int *age_s);
