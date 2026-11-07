/* Host test: renders a sheet, checks strips match, and benchmarks. See run.sh. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "buddy_avatar.h"

static void *alloc(unsigned n) { return malloc(n); }
#define S 320

static void dump(FILE *f, const uint16_t *p) { fwrite(p, 2, S * S, f); }

int main(int argc, char **argv)
{
    static uint16_t full[S * S], strip[S * S];
    buddy_avatar_t *a = buddy_avatar_create(S, alloc, NULL);
    assert(a);
    FILE *f = fopen(argc > 1 ? argv[1] : "sheet.raw", "wb");
    int n = buddy_avatar_type_count();
    for (int t = 0; t < n; t++) {
        buddy_avatar_set_type(a, t);
        for (int i = 0; i < 40; i++) buddy_avatar_step(a, 1.f / 60);
        buddy_avatar_draw(a, full, S, 0, S - 1, 0, S - 1);
        dump(f, full);
    }
    buddy_avatar_set_type(a, 0);
    for (int s = 0; s < BUDDY_AV_STATE_COUNT; s++) {
        buddy_avatar_set_state(a, s);
        buddy_avatar_set_level(a, 0.7f);
        for (int i = 0; i < 50; i++) buddy_avatar_step(a, 1.f / 60);
        buddy_avatar_draw(a, full, S, 0, S - 1, 0, S - 1);
        dump(f, full);
    }
    /* Fuzzy off, each motion, and dancing, with colour overrides. */
    buddy_avatar_set_state(a, BUDDY_AV_IDLE);
    buddy_avatar_set_type(a, 2);
    buddy_avatar_set_color(a, 0xff5d8f);
    buddy_avatar_dance(a, 120);
    buddy_avatar_set_level(a, 0.8f);
    for (int k = 0; k < 6; k++) {
        for (int i = 0; i < 9; i++) buddy_avatar_step(a, 1.f / 60);
        buddy_avatar_draw(a, full, S, 0, S - 1, 0, S - 1);
        dump(f, full);
    }
    buddy_avatar_dance(a, 0);
    buddy_avatar_set_color(a, 0);
    fclose(f);

    /* Strips, in any order, match one full draw. */
    for (int t = 0; t < n * 4; t++) {
        buddy_avatar_set_type(a, t % n);
        buddy_avatar_set_motion(a, t / n);
        buddy_avatar_set_skin(a, t % 2);
        buddy_avatar_dance(a, t & 4 ? 128 : 0);
        buddy_avatar_poke(a);
        for (int i = 0; i < 17; i++) buddy_avatar_step(a, 1.f / 60);
        buddy_avatar_draw(a, full, S, 0, S - 1, 0, S - 1);
        for (int y = S - 16; y >= 0; y -= 16) {
            buddy_avatar_draw(a, strip + y * S, S, 0, S / 2 - 1, y, y + 15);
            buddy_avatar_draw(a, strip + y * S + S / 2, S, S / 2, S - 1, y, y + 15);
        }
        assert(!memcmp(full, strip, sizeof(full)));
        /* Pixels outside the bbox stay off. */
        int x0, y0, x1, y1;
        buddy_avatar_bbox(a, &x0, &y0, &x1, &y1);
        for (int y = 0; y < S; y++)
            for (int x = 0; x < S; x++)
                if (x < x0 || x > x1 || y < y0 || y > y1) assert(full[y * S + x] == 0);
    }
    /* Long uptime and every state: no crash, still draws. */
    buddy_avatar_set_state(a, BUDDY_AV_WORKING);
    for (int i = 0; i < 300000; i++) buddy_avatar_step(a, 1.f / 60);

    buddy_avatar_set_type(a, 0);
    buddy_avatar_set_state(a, BUDDY_AV_IDLE);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int frames = 2000;
    for (int i = 0; i < frames; i++) {
        buddy_avatar_step(a, 1.f / 60);
        int x0, y0, x1, y1;
        buddy_avatar_bbox(a, &x0, &y0, &x1, &y1);
        for (int y = y0; y <= y1; y += 16)
            buddy_avatar_draw(a, full, S, x0, x1, y, y + 15 > y1 ? y1 : y + 15);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = ((t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / frames;
    printf("buddy_avatar: all tests passed; %d types; host %.3f ms per frame\n", n, ms);
    return 0;
}
