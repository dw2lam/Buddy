#pragma once
/* The full-screen charging view (muse_charge_view.c). On the UI task. */
#include <stdbool.h>

/* The looks: water filling the screen, or a glowing bar. */
enum { MUSE_CHARGE_OFF, MUSE_CHARGE_WAVES, MUSE_CHARGE_BAR, MUSE_CHARGE_STYLE_COUNT };
bool muse_charge_view_show(int style, int pct, bool charging);
void muse_charge_view_hide(void);
void muse_charge_view_set(int pct, bool charging);
bool muse_charge_view_showing(void);
