#pragma once
/* Files to the SD card over Wi-Fi (see muse_sdrecv.c). */
#include <stdbool.h>
#include <stdint.h>

/* Starts listening (port, and a fresh code into *token); false if it can't. */
bool muse_sdrecv_start(uint16_t *port, char token[9]);
void muse_sdrecv_stop(void);
