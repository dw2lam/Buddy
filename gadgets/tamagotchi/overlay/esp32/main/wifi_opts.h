#pragma once

#include <stdbool.h>

// Per-network options beside the saved networks (wifi_known.h): whether the
// device joins it by itself, and a manual IP setup in place of DHCP. Kept in
// RAM after wifi_opts_init() so any task can read them; a network with no
// entry auto-joins over DHCP. Saved as JSON in the "wifi_opts" key.

#define WIFI_OPTS_MAX 8
#define WIFI_OPTS_SSID_MAX 32
#define WIFI_OPTS_ID_MAX 64

typedef struct {
    char ssid[WIFI_OPTS_SSID_MAX + 1];
    bool auto_join;
    bool manual_ip;
    char ip[16], mask[16], gw[16], dns[16];   // dotted quads; dns may be empty
    // WPA2/WPA3-Enterprise (eduroam and the like): the username it signs in
    // with, its password being the saved one. Empty for a network with a
    // single shared password.
    char identity[WIFI_OPTS_ID_MAX + 1];
} wifi_opts_t;

// Loads them. Needs an internal-RAM stack (NVS); call once at boot.
void wifi_opts_init(void);
// The options for a network (the defaults if none are saved). Any task.
void wifi_opts_get(const char *ssid, wifi_opts_t *out);
// Replaces a network's options in RAM; wifi_opts_save() writes them. Any task.
void wifi_opts_set(const wifi_opts_t *opts);
// Drops a network's options in RAM.
void wifi_opts_forget(const char *ssid);
// Writes them if they changed. Needs an internal-RAM stack.
bool wifi_opts_save(void);
// Whether a manual setup has a usable address, mask and router.
bool wifi_opts_manual_valid(const wifi_opts_t *opts);
