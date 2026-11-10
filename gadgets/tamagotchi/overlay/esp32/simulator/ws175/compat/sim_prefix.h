#pragma once
/*
 * Force-included first in every firmware source the Waveshare 1.75 simulator
 * compiles (not in LVGL). It routes the C library's allocator through the
 * board's metered heap and the clock through the simulated RTC, without
 * touching the sources.
 */
#define MUSE_SIM 1
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <fcntl.h>

#ifdef __cplusplus
extern "C" {
#endif
/* Plain malloc follows ESP-IDF's policy with CONFIG_SPIRAM_USE_MALLOC: up to
 * CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL (2048) bytes from internal RAM, larger
 * from PSRAM, each falling back to the other. */
void *sim_malloc(size_t n);
void *sim_calloc(size_t n, size_t m);
void *sim_realloc(void *p, size_t n);
void sim_free(void *p);
char *sim_strdup(const char *s);
char *sim_strndup(const char *s, size_t n);
/* RTC: 1970 + uptime until SNTP syncs, then the Mac's clock + an offset. */
time_t sim_rtc_time(time_t *t);
int sim_gettimeofday(struct timeval *tv, void *tz);
int sim_settimeofday(const struct timeval *tv, const void *tz);
/* The microSD card: paths under /sdcard map to the simulator's card folder. */
FILE *sim_fopen(const char *path, const char *mode);
DIR *sim_opendir(const char *path);
int sim_stat(const char *path, struct stat *st);
int sim_mkdir(const char *path, mode_t mode);
int sim_remove(const char *path);
int sim_unlink(const char *path);
int sim_rename(const char *a, const char *b);
int sim_rmdir(const char *path);
int sim_open(const char *path, int flags, ...);
int sim_access(const char *path, int mode);
int sim_truncate(const char *path, off_t len);
#ifdef __cplusplus
}
#endif

#define malloc(n) sim_malloc(n)
#define calloc(n, m) sim_calloc((n), (m))
#define realloc(p, n) sim_realloc((p), (n))
#define free(p) sim_free(p)
#define strdup(s) sim_strdup(s)
#define strndup(s, n) sim_strndup((s), (n))
#define time(t) sim_rtc_time(t)
#define gettimeofday(tv, tz) sim_gettimeofday((tv), (tz))
#define settimeofday(tv, tz) sim_settimeofday((tv), (tz))
#define fopen(p, m) sim_fopen((p), (m))
#define opendir(p) sim_opendir(p)
#define stat(p, s) sim_stat((p), (s))
#define mkdir(p, m) sim_mkdir((p), (m))
#define remove(p) sim_remove(p)
#define unlink(p) sim_unlink(p)
#define rename(a, b) sim_rename((a), (b))
#define rmdir(p) sim_rmdir(p)
#define open(...) sim_open(__VA_ARGS__)
#define access(p, m) sim_access((p), (m))
#define truncate(p, l) sim_truncate((p), (l))
