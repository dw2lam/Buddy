#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/*
 * A microSD card on 1-bit SDMMC. A background task mounts an inserted card's
 * FAT filesystem and notices when it's pulled, for slots with no card-detect
 * pin. It never formats a card: one that won't mount is reported and left alone.
 */
typedef enum {
    BUDDY_SD_NONE,      /* not started */
    BUDDY_SD_EMPTY,     /* no card answered */
    BUDDY_SD_BAD,       /* a card answered but its filesystem won't mount */
    BUDDY_SD_READY,
} buddy_sd_state_t;

typedef struct {
    buddy_sd_state_t state;
    uint64_t total_bytes;   /* READY only */
    uint64_t free_bytes;
    char name[9];           /* the card's product name */
} buddy_sd_info_t;

typedef struct {
    int clk, cmd, d0;
    const char *root;       /* mount point; NULL: "/sdcard" */
    int max_files;          /* open at once; 0: 4 */
    /* Polled before touching the card; true skips this round, so a sleeping
     * device isn't woken for it. NULL: never. */
    bool (*paused)(void);
    /* The watcher's stack goes in PSRAM. Nothing it does touches flash. */
    bool stack_in_psram;
} buddy_sd_config_t;

esp_err_t buddy_sd_start(const buddy_sd_config_t *config);
buddy_sd_state_t buddy_sd_state(void);
void buddy_sd_info(buddy_sd_info_t *out);
const char *buddy_sd_root(void);
const char *buddy_sd_state_name(buddy_sd_state_t state);
