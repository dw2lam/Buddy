/* Buddy: the host owns Wi-Fi; only the MAC string is needed. */
#pragma once
#include <stddef.h>
void wifi_get_mac_str(char *mac_str, size_t len);
