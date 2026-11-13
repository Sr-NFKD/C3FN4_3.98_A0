#include "bsp/bsp_display.h"
#include "esp_log.h"
#include "ble_epaper.h"
#include "firmware_update.h"

#define APP_EPD_PANEL BSP_EPD_PANEL_A1 /* BSP_EPD_PANEL_A0 or BSP_EPD_PANEL_A1 */
_Static_assert(APP_EPD_PANEL == BSP_EPD_PANEL_A0 || APP_EPD_PANEL == BSP_EPD_PANEL_A1,
               "Select BSP_EPD_PANEL_A0 or BSP_EPD_PANEL_A1");

static const char *TAG = "app";

void app_main(void)
{
    #define APP_POWER_ON_CLEAR_WHITE_COUNT 0 /* 0: disable; 1: once; 2: twice; etc. */

    ESP_LOGI(TAG, "initializing display");
    ESP_ERROR_CHECK(bsp_display_init(APP_EPD_PANEL));
    ESP_ERROR_CHECK(ble_epaper_start(APP_POWER_ON_CLEAR_WHITE_COUNT));
    firmware_update_confirm_boot();
    ESP_LOGI(TAG, "ready: EPD-Calendar (upstream mini-program protocol)");
}
