/* Buddy: no DAC driver here; the host owns the codec. Volume is applied in
 * software (audio_output.c), and a local mute through dac_set_volume. */
#pragma once
#include <stdbool.h>
void dac_set_volume(float volume_db);
float airplay_dac_volume_db(void);
