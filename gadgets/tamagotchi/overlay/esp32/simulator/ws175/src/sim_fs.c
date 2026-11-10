/*
 * The microSD card: a folder on the Mac (simulator/sd by default, --sd DIR),
 * mounted at /sdcard. The firmware's SD watcher (core/buddy_sd) runs as on the
 * board: it mounts within its 5 s poll after the card goes in, and notices
 * when it's pulled. Until it has mounted, /sdcard paths don't exist, as on the
 * board. Paths outside /sdcard pass through untouched.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "sim.h"

#define CARD_BYTES (32ull * 1000 * 1000 * 1000)   /* a 32 GB card */

static volatile bool s_mounted;
static char s_mount[64] = "/sdcard";
static sdmmc_card_t s_card;

/* Maps a firmware path to the Mac's; NULL (errno ENOENT) if it's on an
 * unmounted card. */
static const char *map(const char *path, char *buf, size_t cap)
{
    size_t m = strlen(s_mount);
    if (!path || strncmp(path, s_mount, m) || (path[m] && path[m] != '/')) return path;
    if (!s_mounted) {
        errno = ENOENT;
        return NULL;
    }
    sim_lock();
    snprintf(buf, cap, "%s%s", g_sim.sd_dir, path + m);
    sim_unlock();
    return buf;
}

#define MAP(p, b) char b[1400]; const char *b##_p = map((p), b, sizeof(b)); if (!b##_p)

FILE *sim_fopen(const char *path, const char *mode)
{
    MAP(path, b) return NULL;
    return fopen(b_p, mode);
}

DIR *sim_opendir(const char *path)
{
    MAP(path, b) return NULL;
    return opendir(b_p);
}

int sim_stat(const char *path, struct stat *st)
{
    MAP(path, b) return -1;
    return stat(b_p, st);
}

int sim_mkdir(const char *path, mode_t mode)
{
    MAP(path, b) return -1;
    return mkdir(b_p, mode);
}

int sim_remove(const char *path)
{
    MAP(path, b) return -1;
    return remove(b_p);
}

int sim_unlink(const char *path)
{
    MAP(path, b) return -1;
    return unlink(b_p);
}

int sim_rmdir(const char *path)
{
    MAP(path, b) return -1;
    return rmdir(b_p);
}

int sim_rename(const char *a, const char *bb)
{
    MAP(a, b1) return -1;
    MAP(bb, b2) return -1;
    return rename(b1_p, b2_p);
}

int sim_open(const char *path, int flags, ...)
{
    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    MAP(path, b) return -1;
    return open(b_p, flags, mode);
}

int sim_access(const char *path, int mode)
{
    MAP(path, b) return -1;
    return access(b_p, mode);
}

int sim_truncate(const char *path, off_t len)
{
    MAP(path, b) return -1;
    return truncate(b_p, len);
}

/* ---- the SDMMC host and FAT mount ---- */

static bool card_there(void)
{
    if (!g_sim.sd_inserted) return false;
    struct stat st;
    return stat(g_sim.sd_dir, &st) == 0 && S_ISDIR(st.st_mode);
}

esp_err_t esp_vfs_fat_sdmmc_mount(const char *base_path, const sdmmc_host_t *host, const void *slot,
                                  const esp_vfs_fat_mount_config_t *cfg, sdmmc_card_t **out)
{
    (void)host;
    (void)slot;
    (void)cfg;
    if (!card_there()) return ESP_ERR_TIMEOUT;   /* no card answered */
    snprintf(s_mount, sizeof(s_mount), "%s", base_path);
    memset(&s_card, 0, sizeof(s_card));
    memcpy(s_card.cid.name, "SD32G", 6);
    s_card.max_freq_khz = 20000;
    s_mounted = true;
    *out = &s_card;
    return ESP_OK;
}

esp_err_t esp_vfs_fat_sdcard_unmount(const char *base_path, sdmmc_card_t *card)
{
    (void)base_path;
    (void)card;
    s_mounted = false;
    return ESP_OK;
}

esp_err_t sdmmc_get_status(sdmmc_card_t *card)
{
    (void)card;
    return card_there() ? ESP_OK : ESP_ERR_TIMEOUT;
}

void sdmmc_card_print_info(FILE *stream, const sdmmc_card_t *card)
{
    fprintf(stream, "Name: %s\n", card->cid.name);
}

/* What's on the card, counted in FAT clusters (16 KB, as buddy_sd formats). */
static uint64_t used_bytes(void)
{
    char *paths[] = { g_sim.sd_dir, NULL };
    FTS *fts = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
    if (!fts) return 0;
    uint64_t used = 0;
    int n = 0;
    FTSENT *e;
    while ((e = fts_read(fts)) && n++ < 50000) {
        if (e->fts_info == FTS_F) used += ((uint64_t)e->fts_statp->st_size + 16383) / 16384 * 16384;
    }
    fts_close(fts);
    return used;
}

esp_err_t esp_vfs_fat_info(const char *base_path, uint64_t *total, uint64_t *free_bytes)
{
    (void)base_path;
    if (!s_mounted) return ESP_ERR_INVALID_STATE;
    uint64_t used = used_bytes();
    *total = CARD_BYTES;
    *free_bytes = used < CARD_BYTES ? CARD_BYTES - used : 0;
    return ESP_OK;
}

bool sim_sd_mounted(void)
{
    return s_mounted;
}
