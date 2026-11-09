idf_component_register(SRCS "buddy_weather.c" "buddy_weather_parse.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_http_client esp_timer mbedtls)
