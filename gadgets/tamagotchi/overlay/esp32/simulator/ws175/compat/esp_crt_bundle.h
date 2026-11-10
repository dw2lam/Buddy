#pragma once
#include "esp_err.h"
/* TLS verification is libcurl's (the Mac's trust store); this is a marker. */
esp_err_t esp_crt_bundle_attach(void *conf);
