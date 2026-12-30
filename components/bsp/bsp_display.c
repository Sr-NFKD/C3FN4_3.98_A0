/* YRD0400NZ15-CNG-A0. Registers, scan window and two temperature passes
 * follow the supplied YRD0400-C reference, with bounded BUSYN waits. */
#include "bsp/bsp_display.h"
#include "bsp/bsp_board.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define STRIP_BYTES (YRD_WIDTH / 4 * 16)
#define READY_MS 5000
#define REFRESH_MS 100000

static const char *TAG = "yrd0400";
static spi_device_handle_t spi;
DMA_ATTR static uint8_t strip[STRIP_BYTES];

static esp_err_t write_bytes(bool data, const uint8_t *src, size_t count)
{
    spi_transaction_t t = {.length = 8 * count, .tx_buffer = src};
    ESP_RETURN_ON_ERROR(gpio_set_level(BSP_EPD_PIN_DC, data), TAG, "D/C");
    return spi_device_transmit(spi, &t);
}

static esp_err_t command(uint8_t cmd, const uint8_t *params, size_t count)
{
    ESP_RETURN_ON_ERROR(write_bytes(false, &cmd, 1), TAG, "command 0x%02x", cmd);
    return count ? write_bytes(true, params, count) : ESP_OK;
}

static esp_err_t reg8(uint8_t cmd, uint8_t value)
{
    return command(cmd, &value, 1);
}

static esp_err_t wait_ready(unsigned timeout_ms)
{
    int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (!gpio_get_level(BSP_EPD_PIN_BUSY)) {
        if (esp_timer_get_time() >= end) {
            ESP_LOGE(TAG, "BUSYN stuck low");
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(1);
    }
    return ESP_OK;
}

static esp_err_t reset_and_configure(void)
{
    static const struct {
        uint8_t cmd, count, params[9];
        bool wait;
    } init[] = {
        {0x00, 2, {0x27, 0x29}, false},
        {0x01, 2, {0x07, 0x00}, false},
        {0x03, 3, {0x10, 0x54, 0x44}, false},
        {0x06, 4, {0x25, 0x25, 0x3c, 0x17}, false},
        {0x30, 1, {0x08}, true},
        {0x41, 1, {0x00}, false},
        {0x50, 1, {0x37}, false},
        {0x62, 2, {0x02, 0x02}, false},
        /* The 552 visible gate lines are addressed as 48..599. */
        {0x83, 9, {0x00, 0x00, 0x02, 0xff, 0x00, 0x30, 0x02, 0x57, 0x01}, true},
        {0xe7, 1, {0x1c}, false},
        {0xe3, 1, {0x22}, false},
        {0xe9, 1, {0x01}, false},
        {0xe1, 1, {0x02}, false},
    };
    ESP_RETURN_ON_ERROR(gpio_set_level(BSP_EPD_PIN_RST, 1), TAG, "RST");
    vTaskDelay(pdMS_TO_TICKS(20) + 1);
    ESP_RETURN_ON_ERROR(gpio_set_level(BSP_EPD_PIN_RST, 0), TAG, "RST");
    vTaskDelay(pdMS_TO_TICKS(100) + 1);
    ESP_RETURN_ON_ERROR(gpio_set_level(BSP_EPD_PIN_RST, 1), TAG, "RST");
    vTaskDelay(pdMS_TO_TICKS(100) + 1);
    ESP_RETURN_ON_ERROR(wait_ready(READY_MS), TAG, "reset");
    for (size_t i = 0; i < sizeof(init) / sizeof(init[0]); ++i) {
        ESP_RETURN_ON_ERROR(command(init[i].cmd, init[i].params, init[i].count), TAG, "init");
        if (init[i].wait) {
            vTaskDelay(1);
            ESP_RETURN_ON_ERROR(wait_ready(READY_MS), TAG, "init busy");
        }
    }
    return ESP_OK;
}

static esp_err_t read_temperature(uint8_t *temperature)
{
    ESP_RETURN_ON_ERROR(reg8(0x41, 0x00), TAG, "internal temperature");
    ESP_RETURN_ON_ERROR(command(0x40, NULL, 0), TAG, "measure");
    vTaskDelay(pdMS_TO_TICKS(10) + 1);
    ESP_RETURN_ON_ERROR(wait_ready(READY_MS), TAG, "temperature busy");
    spi_transaction_t t = {.flags = SPI_TRANS_USE_RXDATA, .rxlength = 8};
    ESP_RETURN_ON_ERROR(gpio_set_level(BSP_EPD_PIN_DC, 1), TAG, "D/C");
    ESP_RETURN_ON_ERROR(spi_device_transmit(spi, &t), TAG, "read SDA");
    *temperature = t.rx_data[0];
    if (*temperature > 50) {
        ESP_LOGE(TAG, "temperature byte 0x%02x outside 0..50 C; check bidirectional SDA", *temperature);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

static esp_err_t refresh_pass(const yrd_frame_t *frame, unsigned pass, uint8_t band)
{
    ESP_RETURN_ON_ERROR(reg8(0xe0, 0x02), TAG, "temperature mode");
    ESP_RETURN_ON_ERROR(reg8(0xe6, band), TAG, "temperature band");
    vTaskDelay(1);
    ESP_RETURN_ON_ERROR(wait_ready(READY_MS), TAG, "temperature band busy");
    ESP_RETURN_ON_ERROR(command(0x10, NULL, 0), TAG, "RAM write");
    for (size_t pos = 0; pos < YRD_PASS_BYTES; pos += STRIP_BYTES) {
        size_t len = YRD_PASS_BYTES - pos;
        if (len > STRIP_BYTES) len = STRIP_BYTES;
        yrd_frame_pass(frame, pass, pos, strip, len);
        ESP_RETURN_ON_ERROR(write_bytes(true, strip, len), TAG, "RAM data");
    }
    ESP_RETURN_ON_ERROR(reg8(0x17, 0xa5), TAG, "refresh");
    /* A disconnected BUSYN line is pulled high. Do not report a successful
     * refresh, or issue a second pass, unless the controller actually started. */
    const int64_t end = esp_timer_get_time() + 1000000;
    while (gpio_get_level(BSP_EPD_PIN_BUSY)) {
        if (esp_timer_get_time() >= end) {
            ESP_LOGE(TAG, "no BUSYN pulse on pass %u", pass + 1);
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(1);
    }
    return wait_ready(REFRESH_MS);
}

esp_err_t bsp_display_refresh(const yrd_frame_t *frame)
{
    if (!frame || !spi) return ESP_ERR_INVALID_STATE;
    ESP_RETURN_ON_ERROR(reset_and_configure(), TAG, "controller init");
    uint8_t temperature;
    ESP_RETURN_ON_ERROR(read_temperature(&temperature), TAG, "temperature");
    const uint8_t band = yrd_temperature_band(temperature);
    ESP_LOGI(TAG, "panel %u C, E6 values %u and %u", temperature, band, band + 5);
    ESP_RETURN_ON_ERROR(refresh_pass(frame, 0, band), TAG, "pass 1");
    ESP_RETURN_ON_ERROR(refresh_pass(frame, 1, band + 5), TAG, "pass 2");
    ESP_RETURN_ON_ERROR(wait_ready(READY_MS), TAG, "before sleep");
    return reg8(0x07, 0xa5);
}

esp_err_t bsp_display_init(void)
{
    if (spi) return ESP_OK;
    const gpio_config_t outputs = {
        .pin_bit_mask = (1ULL << BSP_EPD_PIN_RST) | (1ULL << BSP_EPD_PIN_DC),
        .mode = GPIO_MODE_OUTPUT, .intr_type = GPIO_INTR_DISABLE};
    const gpio_config_t input = {
        .pin_bit_mask = 1ULL << BSP_EPD_PIN_BUSY, .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, .intr_type = GPIO_INTR_DISABLE};
    ESP_RETURN_ON_ERROR(gpio_config(&outputs), TAG, "control GPIO");
    ESP_RETURN_ON_ERROR(gpio_config(&input), TAG, "BUSYN");
    ESP_RETURN_ON_ERROR(gpio_set_level(BSP_EPD_PIN_RST, 1), TAG, "RST");
    ESP_RETURN_ON_ERROR(gpio_set_level(BSP_EPD_PIN_DC, 1), TAG, "D/C");
    const spi_bus_config_t bus = {
        .mosi_io_num = BSP_EPD_PIN_MOSI, .miso_io_num = GPIO_NUM_NC,
        .sclk_io_num = BSP_EPD_PIN_SCK, .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC, .max_transfer_sz = STRIP_BYTES};
    /* BS stays low and D/C remains separate. IDF's 3WIRE flag only selects
     * shared MOSI/RX for the vendor's 8-bit SDA temperature read. */
    const spi_device_interface_config_t device = {
        .clock_speed_hz = 2000000, .mode = 0, .queue_size = 1,
        .spics_io_num = BSP_EPD_PIN_CS, .cs_ena_pretrans = 2, .cs_ena_posttrans = 2,
        .flags = SPI_DEVICE_HALFDUPLEX | SPI_DEVICE_3WIRE | SPI_DEVICE_NO_DUMMY};
    ESP_RETURN_ON_ERROR(spi_bus_initialize(BSP_EPD_SPI_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "SPI bus");
    return spi_bus_add_device(BSP_EPD_SPI_HOST, &device, &spi);
}
