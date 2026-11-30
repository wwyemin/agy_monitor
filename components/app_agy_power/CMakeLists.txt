idf_component_register(SRCS "app_agy_power.c"
    INCLUDE_DIRS "include"
    REQUIRES app_agy_ui app_agy_net app_display esp-gsp esp-mosaico-bsp esp_timer freertos nvs_flash log)
