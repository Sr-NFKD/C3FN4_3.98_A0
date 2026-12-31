idf_component_register(
    SRCS "ble_epaper.c" "ble/ble_service.c" "ble/ble_gatt.c"
         "ble/ble_protocol.c" "ble/ble_commands.c"
    INCLUDE_DIRS "include" "ble"
    REQUIRES bsp bt nvs_flash firmware_update app_update esp_app_format)
