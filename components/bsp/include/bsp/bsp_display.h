#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BSP_EPD_PANEL_A0,
    BSP_EPD_PANEL_A1,
} bsp_epd_panel_t;

/** Select the panel and initialize the e-paper GPIO and SPI bus. */
esp_err_t bsp_display_init(bsp_epd_panel_t panel);

/** Refresh the entire e-paper panel to white, then power off its controller. */
esp_err_t bsp_display_clear_white(void);

/** Size of the packed four-colour framebuffer in bytes. */
size_t bsp_display_frame_size(void);

/** Write one chunk into the BSP-owned framebuffer. */
esp_err_t bsp_display_frame_write(size_t offset, const void *data, size_t size);

/** Refresh the panel from the BSP-owned framebuffer. */
esp_err_t bsp_display_refresh(void);

/** Render into a 16-row strip; retain the board's proven physical row mapping. */
typedef esp_err_t (*bsp_display_render_fn)(void *ctx, int y0);
esp_err_t bsp_display_render(bsp_display_render_fn render, void *ctx);
void bsp_display_strip_fill(uint8_t color);
void bsp_display_strip_pixel(int x, int y, uint8_t color);
void bsp_display_strip_begin(int y0);
uint8_t *bsp_display_strip_pixels(void);

/** The custom JD79665 waveforms require the A1 panel and its full init table. */
bool bsp_display_custom_supported(void);
typedef esp_err_t (*bsp_display_bw_row_fn)(void *ctx, int y, uint8_t *actions);
/** R27 partial refresh. Each packed pixel is 0=hold, 1=darken or 2=lighten.
 * x and width must be multiples of four in native 768x552 coordinates. */
esp_err_t bsp_display_partial_bw(int x, int y, int width, int height,
                                 bsp_display_bw_row_fn render_row, void *ctx);

typedef esp_err_t (*bsp_display_color_fn)(void *ctx, int y0, int recipe);
typedef bool (*bsp_display_cancel_fn)(void);
/** Render the factory family image (recipe -1), followed by 60 R39 masks. */
esp_err_t bsp_display_r39(bsp_display_color_fn render, void *ctx, bsp_display_cancel_fn cancel);
/** Restrict following bsp_display_r39() calls to recipes whose bit is set (bit n = recipe n).
 * UINT64_MAX (default) keeps the original behaviour of running every pass, empty or not.
 * The two factory pre-passes always run. */
void bsp_display_r39_set_recipe_mask(uint64_t mask);

#ifdef __cplusplus
}
#endif
