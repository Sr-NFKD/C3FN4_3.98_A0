#include "ble_epaper.h"
#include "bsp/bsp_display.h"
#include "nvs_flash.h"

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(bsp_display_init());
    ESP_ERROR_CHECK(ble_epaper_start());
}
