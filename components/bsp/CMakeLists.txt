idf_component_register(SRCS "bsp_display.c" "clock_waveform.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_gpio esp_driver_spi esp_timer)

