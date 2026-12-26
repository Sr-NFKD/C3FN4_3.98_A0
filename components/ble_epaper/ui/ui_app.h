#ifndef UI_APP_H
#define UI_APP_H

#include <stdbool.h>
#include <stdint.h>
#include "epd_panel.h"

typedef enum {
    UI_MODE_CALENDAR = 0,
    UI_MODE_PHOTO,
    UI_MODE_CALENDAR_PHOTO,
    UI_MODE_STATUS,
    UI_MODE_CALENDAR_CLOCK,
    UI_MODE_CLOCK,
} ui_mode_t;

typedef struct {
    ui_mode_t mode;
    uint8_t photo_slot;
    /* NVS stores 0..3; the renderer maps this to 0/90/180/270 degrees. */
    uint8_t rotation;
    bool wifi_connected;
    bool ntp_synced;
    bool weather_stale;
    bool clock_enabled;
    bool clock_seconds;
    bool experimental_color_gray;
    bool fast_calendar_clock;
    bool fast_clock_page;
    int16_t temperature_c10;
    char weather_summary[48];
    char timezone[64];
    char today_plan[31];
} ui_app_state_t;

void ui_app_init(void);
void ui_app_set_state(const ui_app_state_t *state);
ui_mode_t ui_app_mode(void);
esp_err_t ui_app_render(bsp_display_cancel_fn cancel);
esp_err_t ui_app_refresh_clock(void);

/* R39 colour-gray recipe table: photo index 0..15 -> recipe 0..63.
 * flags bit0 (UI_R39_SKIP_EMPTY): only run passes for recipes present in the photo.
 * RAM only; reboot restores the default table with every pass enabled. */
#define UI_R39_SKIP_EMPTY 0x01u
void ui_app_set_r39_table(const uint8_t table[16], uint8_t flags);
void ui_app_get_r39_table(uint8_t table[16], uint8_t *flags);

#endif
