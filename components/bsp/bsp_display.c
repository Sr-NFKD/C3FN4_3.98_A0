/* 768 x 552 four-colour e-paper BSP driver for Huawei A0 and A1 panels. */
#include "bsp/bsp_display.h"
#include "clock_waveform.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#include "bsp/bsp_board.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define EPD_WIDTH 768
#define EPD_HEIGHT 552
#define EPD_A1_GATE_ROWS 600
#define EPD_CUSTOM_RAM_WIDTH 800
#define EPD_FRAME_BYTES (EPD_WIDTH * EPD_HEIGHT / 4)
#define EPD_SPI_CLOCK_HZ (500 * 1000)
#define EPD_CUSTOM_SPI_CLOCK_HZ (10 * 1000 * 1000)
#define EPD_TX_BYTES 4092
#define EPD_READY_TIMEOUT_US (5 * 1000 * 1000LL)
#define EPD_REFRESH_TIMEOUT_US (180 * 1000 * 1000LL)

_Static_assert(EPD_TX_BYTES >= CLOCK_WAVEFORM_BYTES &&
               EPD_TX_BYTES >= 16 * EPD_CUSTOM_RAM_WIDTH / 4,
               "DMA buffer must hold one complete LUT or padded strip");

static const char *TAG = "bsp_display";
static spi_device_handle_t s_spi;
static bsp_epd_panel_t s_panel;
/* The display worker serializes all panel updates. Each operation selects its
 * bus speed, and keeps the first SPI error until the next operation. */
static uint32_t s_spi_hz = EPD_SPI_CLOCK_HZ;
static esp_err_t s_io_error;
static bool s_clock_lut_loaded;
/* Legacy web upload buffer is allocated only if that API is used. */
static uint8_t *s_frame;
static uint8_t s_strip[16 * EPD_WIDTH / 4];
static int s_strip_y;
DMA_ATTR static uint8_t s_tx_buffer[EPD_TX_BYTES];

static esp_err_t epd_transmit(const uint8_t *bytes, size_t size)
{
    if (s_io_error == ESP_OK) {
        spi_transaction_t transaction = {
            .length = size * 8, .tx_buffer = bytes, .override_freq_hz = s_spi_hz
        };
        s_io_error = spi_device_transmit(s_spi, &transaction);
    }
    return s_io_error;
}

static void epd_write(bool data_mode, const uint8_t *bytes, size_t size)
{
    gpio_set_level(BSP_EPD_PIN_DC, data_mode);
    gpio_set_level(BSP_EPD_PIN_CS, 0);
    epd_transmit(bytes, size);
    gpio_set_level(BSP_EPD_PIN_CS, 1);
}

static void epd_command(uint8_t command) { epd_write(false, &command, 1); }
static void epd_data(const uint8_t *data, size_t size) { epd_write(true, data, size); }

static void epd_command_data(uint8_t command, const uint8_t *data, size_t size)
{
    epd_command(command);
    epd_data(data, size);
}

/* JD79665 BUSY_N is low while the controller is busy. */
static esp_err_t epd_wait_idle(int64_t timeout_us)
{
    if (s_io_error != ESP_OK) return s_io_error;
    const int64_t deadline = esp_timer_get_time() + timeout_us;
    while (gpio_get_level(BSP_EPD_PIN_BUSY) == 0) {
        if (esp_timer_get_time() >= deadline) {
            ESP_LOGE(TAG, "BUSY timeout");
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return ESP_OK;
}

static void epd_reset(void)
{
    s_clock_lut_loaded = false;
    gpio_set_level(BSP_EPD_PIN_RST, 1); vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(BSP_EPD_PIN_RST, 0); vTaskDelay(pdMS_TO_TICKS(40));
    gpio_set_level(BSP_EPD_PIN_RST, 1); vTaskDelay(pdMS_TO_TICKS(50));
}

static void epd_set_rect(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    const uint8_t window[] = {x0 >> 8, x0 & 0xff, x1 >> 8, x1 & 0xff,
        y0 >> 8, y0 & 0xff, y1 >> 8, y1 & 0xff, 1};
    epd_command_data(0x83, window, sizeof(window));
}

static void epd_set_window(uint16_t y0, uint16_t y1)
{
    epd_set_rect(0, y0, EPD_WIDTH - 1, y1);
}

static void epd_set_a1_resolution(uint16_t width)
{
    const uint8_t resolution[] = {width >> 8, width & 0xff,
                                  EPD_A1_GATE_ROWS >> 8, EPD_A1_GATE_ROWS & 0xff};
    epd_command_data(0x61, resolution, sizeof(resolution));
}

static void epd_configure_a1(uint16_t width)
{
    /* Register values and order verified by MoInk's A1 driver:
     * https://github.com/atunverse/moink/blob/36001ef25bb5ad68d05eded8fd60094b55cb1f4d/src/epd_drv.c
     */
    static const struct {
        uint8_t command;
        uint8_t size;
        uint8_t data[6];
    } settings[] = {
        {0xaa, 6, {0x49, 0x55, 0x20, 0x08, 0x09, 0x18}},
        {0x01, 1, {0x3f}},
        {0x00, 2, {0x4b, 0x69}},
        {0x05, 4, {0x40, 0x1f, 0x1f, 0x2c}},
        {0x08, 4, {0x6f, 0x1f, 0x1f, 0x22}},
        {0x06, 4, {0x6f, 0x1f, 0x14, 0x14}},
        {0x03, 4, {0x00, 0x54, 0x00, 0x44}},
        {0x60, 2, {0x02, 0x00}},
        {0x30, 1, {0x08}},
        {0x50, 1, {0x3f}},
    };
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); ++i) {
        epd_command_data(settings[i].command, settings[i].data, settings[i].size);
    }
    epd_set_a1_resolution(width);
    epd_command_data(0x65, (const uint8_t[]){0x10, 0x00, 0x20, 0x00}, 4);
    epd_command_data(0xe3, (const uint8_t[]){0x2f}, 1);
    epd_command_data(0x84, (const uint8_t[]){0x01}, 1);
    epd_set_rect(0, 0, width - 1, EPD_A1_GATE_ROWS - 1);
}

static esp_err_t epd_power_on(int64_t timeout_us)
{
    epd_command(0x04);
    vTaskDelay(1);
    return epd_wait_idle(timeout_us);
}

static esp_err_t epd_init_controller(bool a1, int64_t ready_timeout_us, uint16_t width)
{
    static const uint8_t resolution[] = {EPD_WIDTH >> 8, EPD_WIDTH & 0xff,
                                         EPD_HEIGHT >> 8, EPD_HEIGHT & 0xff};
    const uint8_t panel_setting = 0x0b;
    epd_reset();
    ESP_LOGI(TAG, "BUSY=%d after reset", gpio_get_level(BSP_EPD_PIN_BUSY));
    ESP_RETURN_ON_ERROR(epd_wait_idle(ready_timeout_us), TAG, "reset did not complete");
    vTaskDelay(pdMS_TO_TICKS(30));
    if (a1) {
        epd_configure_a1(width);
    } else {
        epd_command_data(0x00, &panel_setting, 1);
        epd_command_data(0x61, resolution, sizeof(resolution));
    }
    return epd_power_on(ready_timeout_us);
}

/* The established A1 stream starts at the bottom right of the logical image. */
static void reverse_row(uint8_t *dst, const uint8_t *src, size_t bytes)
{
    for (size_t i = 0; i < bytes; ++i) {
        uint8_t b = src[bytes - 1 - i];
        dst[i] = ((b & 0x03) << 6) | ((b & 0x0c) << 2) |
                 ((b & 0x30) >> 2) | ((b & 0xc0) >> 6);
    }
}

static esp_err_t epd_send_frame(const uint8_t *frame, bsp_display_render_fn render, void *ctx,
                                bool a1, int64_t ready_timeout_us)
{
    const size_t row_bytes = EPD_WIDTH / 4;
    ESP_RETURN_ON_ERROR(epd_power_on(ready_timeout_us), TAG, "frame power-on failed");

    if (a1) {
        epd_set_window(0, EPD_HEIGHT - 1);
        epd_command(0x10);
        gpio_set_level(BSP_EPD_PIN_DC, 1);
        gpio_set_level(BSP_EPD_PIN_CS, 0);
    }

    esp_err_t err = ESP_OK;
    int rendered_strip_y = -1;
    for (uint16_t row_index = 0; row_index < EPD_HEIGHT; ++row_index) {
        const uint16_t source_y = a1 ? EPD_HEIGHT - 1 - row_index : row_index;
        const int strip_y = source_y - source_y % 16;
        if (render && strip_y != rendered_strip_y) {
            bsp_display_strip_begin(strip_y);
            err = render(ctx, strip_y);
            if (err != ESP_OK) break;
            rendered_strip_y = strip_y;
            vTaskDelay(1);
        }
        if (!a1) {
            const uint16_t scan_y = EPD_HEIGHT - 1 - source_y;
            const uint16_t panel_y = scan_y < EPD_HEIGHT / 2
                                   ? scan_y * 2 : 2 * (EPD_HEIGHT - scan_y) - 1;
            epd_set_window(panel_y, panel_y);
            epd_command(0x10);
        }
        const uint8_t *row = render ? s_strip + (source_y % 16) * row_bytes
                                    : frame + source_y * row_bytes;
        reverse_row(s_tx_buffer, row, row_bytes);
        if (a1) {
            err = epd_transmit(s_tx_buffer, row_bytes);
            if (err != ESP_OK) break;
        } else {
            epd_data(s_tx_buffer, row_bytes);
            if (s_io_error != ESP_OK) return s_io_error;
        }
        taskYIELD();
    }
    if (a1) gpio_set_level(BSP_EPD_PIN_CS, 1);
    return err;
}

esp_err_t bsp_display_init(bsp_epd_panel_t panel)
{
    if (panel != BSP_EPD_PANEL_A0 && panel != BSP_EPD_PANEL_A1) return ESP_ERR_INVALID_ARG;
    if (s_spi != NULL) return panel == s_panel ? ESP_OK : ESP_ERR_INVALID_STATE;

    const gpio_config_t outputs = {
        .pin_bit_mask = (1ULL << BSP_EPD_PIN_RST) | (1ULL << BSP_EPD_PIN_DC) |
                        (1ULL << BSP_EPD_PIN_CS),
        .mode = GPIO_MODE_OUTPUT, .intr_type = GPIO_INTR_DISABLE};
    const gpio_config_t input = {
        .pin_bit_mask = 1ULL << BSP_EPD_PIN_BUSY, .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, .intr_type = GPIO_INTR_DISABLE};
    const spi_bus_config_t bus = {
        .mosi_io_num = BSP_EPD_PIN_MOSI, .miso_io_num = GPIO_NUM_NC,
        .sclk_io_num = BSP_EPD_PIN_SCK, .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC, .max_transfer_sz = EPD_TX_BYTES};
    const spi_device_interface_config_t device = {
        .clock_speed_hz = EPD_SPI_CLOCK_HZ, .mode = 0,
        .spics_io_num = GPIO_NUM_NC, .queue_size = 1};

    ESP_RETURN_ON_ERROR(gpio_config(&outputs), TAG, "output GPIO init failed");
    ESP_RETURN_ON_ERROR(gpio_config(&input), TAG, "BUSY GPIO init failed");
    gpio_set_level(BSP_EPD_PIN_CS, 1);
    gpio_set_level(BSP_EPD_PIN_DC, 0);
    gpio_set_level(BSP_EPD_PIN_RST, 1);
    ESP_RETURN_ON_ERROR(spi_bus_initialize(BSP_EPD_SPI_HOST, &bus, SPI_DMA_CH_AUTO),
                        TAG, "SPI bus init failed");
    esp_err_t err = spi_bus_add_device(BSP_EPD_SPI_HOST, &device, &s_spi);
    if (err != ESP_OK) {
        spi_bus_free(BSP_EPD_SPI_HOST);
        return err;
    }
    s_panel = panel;
    ESP_LOGI(TAG, "panel configured: %s", panel == BSP_EPD_PANEL_A1 ? "A1" : "A0");
    return ESP_OK;
}

esp_err_t bsp_display_clear_white(void)
{
    if (s_spi == NULL) return ESP_ERR_INVALID_STATE;

    /* Colour code 1 is white: four packed white pixels form 0x55. */
    if (s_frame) memset(s_frame, 0x55, EPD_FRAME_BYTES);
    return bsp_display_render(NULL, NULL);
}

size_t bsp_display_frame_size(void)
{
    return EPD_FRAME_BYTES;
}

esp_err_t bsp_display_frame_write(size_t offset, const void *data, size_t size)
{
    if (data == NULL || offset > EPD_FRAME_BYTES || size > EPD_FRAME_BYTES - offset) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_frame) {
        s_frame = malloc(EPD_FRAME_BYTES);
        if (!s_frame) return ESP_ERR_NO_MEM;
        memset(s_frame, 0x55, EPD_FRAME_BYTES);
    }
    memcpy(s_frame + offset, data, size);
    return ESP_OK;
}

static esp_err_t display_refresh(const uint8_t *frame, bsp_display_render_fn render, void *ctx)
{
    if (s_spi == NULL) return ESP_ERR_INVALID_STATE;

    s_spi_hz = EPD_SPI_CLOCK_HZ;
    s_io_error = ESP_OK;
    const bool a1 = s_panel == BSP_EPD_PANEL_A1;
    const int64_t ready_timeout_us = a1 ? EPD_REFRESH_TIMEOUT_US : EPD_READY_TIMEOUT_US;
    ESP_RETURN_ON_ERROR(epd_init_controller(a1, ready_timeout_us, EPD_WIDTH), TAG, "panel init failed");
    ESP_RETURN_ON_ERROR(epd_send_frame(frame, render, ctx, a1, ready_timeout_us), TAG, "frame write failed");
    epd_set_window(0, (a1 ? EPD_A1_GATE_ROWS : EPD_HEIGHT) - 1);

    epd_command(0x12);
    const uint8_t zero = 0;
    epd_data(&zero, 1);
    const int64_t refresh_started_us = esp_timer_get_time();
    vTaskDelay(1);
    if (epd_wait_idle(EPD_REFRESH_TIMEOUT_US) != ESP_OK) return ESP_ERR_TIMEOUT;
    if (a1 && esp_timer_get_time() - refresh_started_us < 250000) {
        /* Some A1 panels release BUSY before the waveform completes. */
        ESP_LOGW(TAG, "A1 BUSY released early, waiting for refresh");
        vTaskDelay(pdMS_TO_TICKS(14000));
        if (epd_wait_idle(EPD_REFRESH_TIMEOUT_US) != ESP_OK) return ESP_ERR_TIMEOUT;
    }

    vTaskDelay(pdMS_TO_TICKS(500));
    epd_command(0x02);
    epd_data(&zero, 1);
    vTaskDelay(1);
    return epd_wait_idle(ready_timeout_us);
}

esp_err_t bsp_display_refresh(void)
{
    if (!s_frame) return ESP_ERR_INVALID_STATE;
    return display_refresh(s_frame, NULL, NULL);
}

void bsp_display_strip_fill(uint8_t color)
{
    memset(s_strip, (color & 3u) * 0x55u, sizeof(s_strip));
}

void bsp_display_strip_begin(int y0)
{
    s_strip_y = y0;
    bsp_display_strip_fill(1);
}

uint8_t *bsp_display_strip_pixels(void)
{
    return s_strip;
}

void bsp_display_strip_pixel(int x, int y, uint8_t color)
{
    if (x < 0 || x >= EPD_WIDTH || y < s_strip_y || y >= s_strip_y + 16 || y >= EPD_HEIGHT) return;
    const size_t index = (y - s_strip_y) * (EPD_WIDTH / 4) + x / 4;
    const unsigned shift = 6 - 2 * (x & 3);
    s_strip[index] = (s_strip[index] & ~(3u << shift)) | ((color & 3u) << shift);
}

static esp_err_t white_strip(void *ctx, int y0)
{
    (void)ctx; (void)y0;
    return ESP_OK;
}

esp_err_t bsp_display_render(bsp_display_render_fn render, void *ctx)
{
    return display_refresh(NULL, render ? render : white_strip, ctx);
}

bool bsp_display_custom_supported(void)
{
    return s_spi && s_panel == BSP_EPD_PANEL_A1;
}

/* R27 and R39 register values and timing come from the supplied
 * 3.98Inch-ESP32C3-EPD main/epd_panel.c and display/clock_waveform.c. */
static void epd_custom_registers(uint8_t pll)
{
    const uint8_t psr[] = {0x4b, 0xf9};
    const uint8_t power[] = {0x3f, 0x00, 0x14, 0x00, 0x50, 0x14};
    epd_command_data(0x00, psr, sizeof(psr));
    epd_command_data(0x01, power, sizeof(power));
    epd_command_data(0x30, &pll, 1);
}

static esp_err_t epd_checked_refresh(unsigned scans, uint8_t pll)
{
    epd_command_data(0x12, (const uint8_t[]){0}, 1);
    if (s_io_error != ESP_OK) return s_io_error;
    const int64_t issued = esp_timer_get_time();
    while (gpio_get_level(BSP_EPD_PIN_BUSY)) {
        int64_t waited = esp_timer_get_time() - issued;
        if (waited >= 2000000) return ESP_ERR_TIMEOUT;
        if (waited < 10000) esp_rom_delay_us(50);
        else vTaskDelay(1);
    }
    const int64_t started = esp_timer_get_time();
    ESP_RETURN_ON_ERROR(epd_wait_idle(EPD_REFRESH_TIMEOUT_US), TAG, "custom refresh BUSY");
    const int64_t elapsed = esp_timer_get_time() - started;
    if (!scans && elapsed < 250000) {
        /* Retain the A1 factory-refresh early-BUSY workaround. */
        vTaskDelay(pdMS_TO_TICKS(14000));
        return epd_wait_idle(EPD_REFRESH_TIMEOUT_US);
    }
    const int64_t expected = (int64_t)scans * (pll == 2 ? 19733 : 8401);
    if (scans && (elapsed + 12000 < expected * 8 / 10 ||
                  elapsed > expected * 12 / 10 + 17000)) {
        ESP_LOGE(TAG, "waveform BUSY %lld us, expected %lld us", elapsed, expected);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

static esp_err_t epd_finish_custom(esp_err_t result)
{
    if (gpio_get_level(BSP_EPD_PIN_BUSY) && s_io_error == ESP_OK) {
        epd_command_data(0x02, (const uint8_t[]){0}, 1);
        vTaskDelay(1);
        esp_err_t off = epd_wait_idle(EPD_READY_TIMEOUT_US);
        if (off != ESP_OK && (result == ESP_OK || result == ESP_ERR_NOT_FINISHED)) result = off;
    }
    if (result != ESP_OK) s_clock_lut_loaded = false;
    return result;
}

esp_err_t bsp_display_partial_bw(int x, int y, int width, int height,
                                 bsp_display_bw_row_fn render_row, void *ctx)
{
    if (!bsp_display_custom_supported()) return ESP_ERR_NOT_SUPPORTED;
    if (!render_row || x < 0 || y < 0 || width <= 0 || height <= 0 ||
        x > EPD_WIDTH - width || y > EPD_HEIGHT - height || (x & 3) || (width & 3)) {
        return ESP_ERR_INVALID_ARG;
    }
    s_spi_hz = EPD_CUSTOM_SPI_CLOCK_HZ;
    s_io_error = ESP_OK;
    if (!s_clock_lut_loaded) {
        epd_set_a1_resolution(EPD_CUSTOM_RAM_WIDTH);
        epd_custom_registers(7);
        if (!clock_waveform_build_r27(s_tx_buffer, CLOCK_WAVEFORM_BYTES)) return ESP_FAIL;
        epd_command_data(0x20, s_tx_buffer, CLOCK_WAVEFORM_BYTES);
        if (s_io_error != ESP_OK) return s_io_error;
        s_clock_lut_loaded = true;
    }
    esp_err_t err = epd_power_on(EPD_READY_TIMEOUT_US);
    uint8_t actions[EPD_WIDTH / 4];
    const int gate = EPD_HEIGHT - y - height;
    /* PTL x addressing is mirrored relative to the serial stream. The A1
     * logical-to-stream reversal cancels that mirror. Y still counts from
     * the last logical row, just as on a full A1 refresh. */
    for (int pass = 0; pass < 2 && err == ESP_OK; ++pass) {
        epd_set_rect(x, gate, x + width - 1, gate + height - 1);
        epd_command(0x10);
        gpio_set_level(BSP_EPD_PIN_DC, 1);
        gpio_set_level(BSP_EPD_PIN_CS, 0);
        for (int row = y + height - 1; row >= y; --row) {
            err = render_row(ctx, row, actions);
            if (err != ESP_OK) break;
            reverse_row(s_tx_buffer, actions, width / 4);
            err = epd_transmit(s_tx_buffer, width / 4);
            if (err != ESP_OK) break;
        }
        gpio_set_level(BSP_EPD_PIN_CS, 1);
        if (err == ESP_OK) {
            epd_set_rect(x, gate, x + width - 1, gate + height - 1);
            err = epd_checked_refresh(18, 7);
        }
    }
    return epd_finish_custom(err);
}

static esp_err_t epd_r39_pass(bsp_display_color_fn render, void *ctx, int recipe,
                              uint8_t scans, uint8_t pll, bsp_display_cancel_fn cancel)
{
    if (cancel && cancel()) return ESP_ERR_NOT_FINISHED;
    epd_set_rect(0, 0, EPD_CUSTOM_RAM_WIDTH - 1, EPD_A1_GATE_ROWS - 1);
    epd_command(0x10);
    gpio_set_level(BSP_EPD_PIN_DC, 1);
    gpio_set_level(BSP_EPD_PIN_CS, 0);
    const size_t stride = EPD_CUSTOM_RAM_WIDTH / 4;
    const size_t visible_bytes = EPD_WIDTH / 4;
    const uint8_t padding = recipe < 0 ? 0x55 : 0;
    esp_err_t err = s_io_error;
    /* Supply the full controller RAM, including the 32 invisible leading
     * columns and the last 48 gates. All mask padding uses the hold action. */
    for (int py = 0; py < EPD_A1_GATE_ROWS && err == ESP_OK;) {
        if (cancel && cancel()) {
            err = ESP_ERR_NOT_FINISHED;
            break;
        }
        const int source_y = EPD_HEIGHT - 1 - py;
        int rows = source_y >= 0 ? 1 + source_y % 16 : 16;
        if (rows > EPD_A1_GATE_ROWS - py) rows = EPD_A1_GATE_ROWS - py;
        memset(s_tx_buffer, padding, rows * stride);
        if (render && source_y >= 0) {
            const int y0 = source_y - rows + 1;
            bsp_display_strip_begin(y0);
            err = render(ctx, y0, recipe);
            if (err != ESP_OK) break;
            for (int r = 0; r < rows; ++r) {
                reverse_row(s_tx_buffer + r * stride + stride - visible_bytes,
                            s_strip + (rows - 1 - r) * visible_bytes, visible_bytes);
            }
        }
        err = epd_transmit(s_tx_buffer, rows * stride);
        py += rows;
    }
    gpio_set_level(BSP_EPD_PIN_CS, 1);
    if (err != ESP_OK) return err;
    if (cancel && cancel()) return ESP_ERR_NOT_FINISHED;
    epd_set_rect(0, 0, EPD_CUSTOM_RAM_WIDTH - 1, EPD_A1_GATE_ROWS - 1);
    return epd_checked_refresh(scans, pll);
}

static uint64_t s_r39_recipe_mask = UINT64_MAX;

void bsp_display_r39_set_recipe_mask(uint64_t mask)
{
    s_r39_recipe_mask = mask;
}

esp_err_t bsp_display_r39(bsp_display_color_fn render, void *ctx, bsp_display_cancel_fn cancel)
{
    if (!bsp_display_custom_supported()) return ESP_ERR_NOT_SUPPORTED;
    if (!render) return ESP_ERR_INVALID_ARG;
    if (cancel && cancel()) return ESP_ERR_NOT_FINISHED;
    s_spi_hz = EPD_CUSTOM_SPI_CLOCK_HZ;
    s_io_error = ESP_OK;
    esp_err_t err = epd_init_controller(true, EPD_READY_TIMEOUT_US, EPD_CUSTOM_RAM_WIDTH);
    if (err == ESP_OK) err = epd_r39_pass(NULL, NULL, -1, 0, 0, cancel);
    if (err == ESP_OK) err = epd_r39_pass(render, ctx, -1, 0, 0, cancel);
    err = epd_finish_custom(err);
    if (err != ESP_OK) return err;
    if (cancel && cancel()) return ESP_ERR_NOT_FINISHED;

    uint8_t last_pll = 2;
    bool power_requested = false;
    unsigned passes = 0;
    const uint64_t recipe_mask = s_r39_recipe_mask;
    epd_custom_registers(last_pll);
    for (unsigned recipe = 1; recipe < 64 && err == ESP_OK; ++recipe) {
        if ((recipe & 15u) == 0) continue;
        if (!((recipe_mask >> recipe) & 1u)) continue; /* no pixel uses this recipe */
        if (cancel && cancel()) {
            err = ESP_ERR_NOT_FINISHED;
            break;
        }
        uint8_t pll, scans;
        if (!color_waveform_build_r39(s_tx_buffer, CLOCK_WAVEFORM_BYTES, recipe, &pll, &scans)) {
            err = ESP_ERR_INVALID_ARG;
            break;
        }
        if (pll != last_pll) {
            epd_command_data(0x30, &pll, 1);
            esp_rom_delay_us(1000);
            last_pll = pll;
        }
        epd_command_data(0x20, s_tx_buffer, CLOCK_WAVEFORM_BYTES);
        if (!power_requested) {
            power_requested = true;
            err = epd_power_on(EPD_READY_TIMEOUT_US);
        }
        if (err == ESP_OK) err = epd_r39_pass(render, ctx, recipe, scans, pll, cancel);
        if (err == ESP_OK) ++passes;
        vTaskDelay(1);
    }
    ESP_LOGI(TAG, "R39 recipe passes: %u, %s", passes, esp_err_to_name(err));
    return power_requested ? epd_finish_custom(err) : err;
}
