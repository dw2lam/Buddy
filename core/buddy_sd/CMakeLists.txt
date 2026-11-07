idf_component_register(SRCS "buddy_sd.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES fatfs esp_driver_sdmmc sdmmc)
