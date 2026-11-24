#include "buddy_nmea.h"

#include <stdlib.h>
#include <string.h>

#define MAX_FIELDS 20
#define KNOTS_TO_MPS 0.514444f

void buddy_nmea_init(buddy_nmea_t *p)
{
    memset(p, 0, sizeof(*p));
}

static int hex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* ddmm.mmmm (or dddmm.mmmm) and N/S/E/W to signed degrees. */
static bool coord(const char *v, const char *hemi, double *out)
{
    if (!*v || !*hemi) {
        return false;
    }
    double raw = strtod(v, NULL);
    int deg = (int)(raw / 100.0);
    double d = deg + (raw - deg * 100.0) / 60.0;
    *out = *hemi == 'S' || *hemi == 'W' ? -d : d;
    return true;
}

static void hms(const char *v, buddy_gps_fix_t *fix)
{
    if (strlen(v) >= 6) {
        fix->hour = (uint8_t)((v[0] - '0') * 10 + v[1] - '0');
        fix->min = (uint8_t)((v[2] - '0') * 10 + v[3] - '0');
        fix->sec = (uint8_t)((v[4] - '0') * 10 + v[5] - '0');
        fix->msec = v[6] == '.' ? (uint16_t)(atof(v + 6) * 1000 + 0.5) : 0;
    }
}

static bool parse_rmc(char **f, int n, buddy_gps_fix_t *fix)
{
    if (n < 10) {
        return false;
    }
    hms(f[1], fix);
    fix->rmc_seq++;
    fix->rmc_ms = strlen(f[1]) >= 6 ? ((fix->hour * 60 + fix->min) * 60 + fix->sec) * 1000 + fix->msec : -1;
    fix->valid = f[2][0] == 'A';
    if (fix->valid) {
        coord(f[3], f[4], &fix->lat);
        coord(f[5], f[6], &fix->lon);
        fix->speed_mps = (float)atof(f[7]) * KNOTS_TO_MPS;
        if (f[8][0]) {
            fix->course_deg = (float)atof(f[8]);
        }
    }
    if (strlen(f[9]) == 6) {
        fix->day = (uint8_t)((f[9][0] - '0') * 10 + f[9][1] - '0');
        fix->month = (uint8_t)((f[9][2] - '0') * 10 + f[9][3] - '0');
        fix->year = (uint16_t)(2000 + (f[9][4] - '0') * 10 + f[9][5] - '0');
    }
    return true;
}

static bool parse_gga(char **f, int n, buddy_gps_fix_t *fix)
{
    if (n < 10) {
        return false;
    }
    hms(f[1], fix);
    bool have = f[6][0] && f[6][0] != '0';
    fix->sats = (uint8_t)atoi(f[7]);
    if (f[8][0]) {
        fix->hdop = (float)atof(f[8]);
    }
    if (have) {
        coord(f[2], f[3], &fix->lat);
        coord(f[4], f[5], &fix->lon);
        fix->alt_m = (float)atof(f[9]);
    }
    return true;
}

static void parse_gsv(buddy_nmea_t *p, char **f, int n, buddy_gps_fix_t *fix);

static bool finish(buddy_nmea_t *p, buddy_gps_fix_t *fix)
{
    p->line[p->len] = 0;
    char *star = strrchr(p->line, '*');
    if (!star || star[1] == 0 || star[2] == 0) {
        p->bad++;
        return false;
    }
    uint8_t sum = 0;
    for (const char *c = p->line; c < star; c++) {
        sum ^= (uint8_t)*c;
    }
    int hi = hex(star[1]), lo = hex(star[2]);
    if (hi < 0 || lo < 0 || sum != (uint8_t)(hi << 4 | lo)) {
        p->bad++;
        return false;
    }
    p->good++;
    *star = 0;

    char *f[MAX_FIELDS];
    int n = 0;
    char *s = p->line;
    f[n++] = s;
    for (; *s && n < MAX_FIELDS; s++) {
        if (*s == ',') {
            *s = 0;
            f[n++] = s + 1;
        }
    }
    if (strlen(f[0]) != 5) {
        return false;
    }
    const char *type = f[0] + 2;   /* past the talker */
    if (!strcmp(type, "GSV")) {
        parse_gsv(p, f, n, fix);
        return false;   /* published with the next RMC or GGA */
    }
    if (!strcmp(type, "RMC")) {
        return parse_rmc(f, n, fix);
    }
    if (!strcmp(type, "GGA")) {
        return parse_gga(f, n, fix);
    }
    return false;
}

static int talker_slot(const char *t)
{
    switch (t[1]) {
    case 'P': return 0;
    case 'L': return 1;
    case 'A': return 2;
    case 'B': return 3;
    case 'Q': return 4;
    default: return 5;
    }
}

/* $xxGSV,count,number,in view,{PRN,elevation,azimuth,C/N0} x up to 4[,signal] */
static void parse_gsv(buddy_nmea_t *p, char **f, int n, buddy_gps_fix_t *fix)
{
    if (n < 4) return;
    int slot = talker_slot(f[0]), count = atoi(f[1]), number = atoi(f[2]);
    if (number == 1) {
        p->heard_part[slot] = 0;
        p->best_part[slot] = 0;
    }
    for (int k = 0; k < 4; k++) {
        int b = 4 + 4 * k;
        if (b + 3 >= n) break;
        int cn0 = atoi(f[b + 3]);
        if (f[b][0] && cn0 > 0) {
            p->heard_part[slot]++;
            if (cn0 > p->best_part[slot]) p->best_part[slot] = (uint8_t)cn0;
        }
    }
    if (number != count) return;
    p->view[slot] = (uint8_t)atoi(f[3]);
    p->heard[slot] = p->heard_part[slot];
    p->best[slot] = p->best_part[slot];
    int view = 0, heard = 0, best = 0;
    for (int i = 0; i < 6; i++) {
        view += p->view[i];
        heard += p->heard[i];
        if (p->best[i] > best) best = p->best[i];
    }
    fix->sky_view = (uint8_t)(view > 255 ? 255 : view);
    fix->sky_heard = (uint8_t)(heard > 255 ? 255 : heard);
    fix->sky_best = (uint8_t)best;
}

bool buddy_nmea_feed(buddy_nmea_t *p, char c, buddy_gps_fix_t *fix)
{
    if (c == '$') {
        p->in_sentence = true;
        p->len = 0;
        return false;
    }
    if (!p->in_sentence) {
        return false;
    }
    if (c == '\r' || c == '\n') {
        p->in_sentence = false;
        return finish(p, fix);
    }
    if (p->len >= sizeof(p->line) - 1) {
        p->in_sentence = false;   /* too long to be NMEA: wait for the next '$' */
        p->bad++;
        return false;
    }
    p->line[p->len++] = c;
    return false;
}
