#pragma once
/*
 * Battery calibration (muse_battcal.c): full, run down at a steady load to the
 * cut-off, charged back to full, while a watcher checks the voltage moves the
 * way it should. From that: the battery's capacity and its own
 * voltage-to-charge tables, kept in NVS and used for the percentage
 * (buddy_power_set_curve). On the UI task, but for muse_battcal_active().
 */
#include <stdbool.h>
#include <stddef.h>


/* The cut-off: on battery, below this (smoothed) for 30 s, it powers off.
 * That's 0 %: a lithium cell run lower wears, and its own guard stops it
 * near 3.0 V anyway. */
#define MUSE_BATT_CUTOFF_MV 3300

typedef enum {
    MUSE_BCAL_OFF,
    MUSE_BCAL_FILL,     /* charging to full first */
    MUSE_BCAL_READY,    /* full: unplug to start */
    MUSE_BCAL_DRAIN,    /* running down, on battery */
    MUSE_BCAL_EMPTY,    /* reached the cut-off: plug in */
    MUSE_BCAL_CHARGE,   /* charging back to full, measured */
    MUSE_BCAL_DONE,     /* the result, until dismissed */
} muse_bcal_phase_t;

/* At boot, after NVS: applies a saved calibration and picks up a run. */
void muse_battcal_init(void);
void muse_battcal_start(void);
void muse_battcal_stop(void);
/* Drops the saved calibration (back to the generic curve). */
void muse_battcal_forget(void);
/* Any task: a run is under way (the screen is the calibration's). */
bool muse_battcal_active(void);
muse_bcal_phase_t muse_battcal_phase(void);
/* Each UI frame; does its work once a second. */
void muse_battcal_tick(void);
/* One line on the saved calibration ("392 mAh, 11 Nov"), false if none. */
bool muse_battcal_summary(char *buf, size_t len);
/* Console: where it is, in a line. */
void muse_battcal_print(void);
/* Bench: jump to a phase (to try the screens); seconds of fake history. */
void muse_battcal_bench_phase(int phase);
