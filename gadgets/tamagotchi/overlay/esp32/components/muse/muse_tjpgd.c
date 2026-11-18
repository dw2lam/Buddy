/*
 * TJpgDec, the JPEG decoder LVGL carries (src/libs/tjpgd), built here for
 * muse_np.c's covers without turning on LVGL's own JPEG image decoder.
 * Nothing may be included before this: lv_conf_internal.h keeps the first
 * value it sees.
 */
#define LV_USE_TJPGD 1
#include "src/libs/tjpgd/tjpgd.c"
#if !LV_USE_TJPGD
#error "LV_USE_TJPGD was set before muse_tjpgd.c could"
#endif
