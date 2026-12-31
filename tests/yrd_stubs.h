#pragma once
#include <stddef.h>
#include <stdint.h>

typedef int esp_err_t;
enum { ESP_OK, ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_RESPONSE, ESP_ERR_TIMEOUT, ESP_FAIL,
       ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_SIZE, ESP_ERR_INVALID_CRC };
#define DMA_ATTR
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_RETURN_ON_ERROR(expr, tag, ...) do { (void)(tag); int r = (expr); if (r) return r; } while (0)
#define pdMS_TO_TICKS(ms) ((ms) / 10)

enum {
    GPIO_NUM_3 = 3, GPIO_NUM_4, GPIO_NUM_5, GPIO_NUM_6, GPIO_NUM_7, GPIO_NUM_10 = 10,
    GPIO_NUM_NC = -1, GPIO_MODE_INPUT, GPIO_MODE_OUTPUT, GPIO_INTR_DISABLE,
    GPIO_PULLUP_ENABLE, SPI2_HOST, SPI_DMA_CH_AUTO,
    SPI_DEVICE_HALFDUPLEX = 1, SPI_DEVICE_3WIRE = 2, SPI_DEVICE_NO_DUMMY = 4,
    SPI_TRANS_USE_RXDATA = 8
};
typedef struct { uint64_t pin_bit_mask; int mode, pull_up_en, intr_type; } gpio_config_t;
typedef struct { int mosi_io_num, miso_io_num, sclk_io_num, quadwp_io_num, quadhd_io_num, max_transfer_sz; } spi_bus_config_t;
typedef struct { int clock_speed_hz, mode, queue_size, spics_io_num, cs_ena_pretrans, cs_ena_posttrans, flags; } spi_device_interface_config_t;
typedef struct { size_t length, rxlength; const void *tx_buffer; unsigned flags; uint8_t rx_data[4]; } spi_transaction_t;
typedef void *spi_device_handle_t;
int gpio_config(const gpio_config_t *cfg);
int gpio_set_level(int pin, int level);
int gpio_get_level(int pin);
int64_t esp_timer_get_time(void);
void vTaskDelay(unsigned ticks);
int spi_bus_initialize(int bus, const spi_bus_config_t *cfg, int dma);
int spi_bus_add_device(int bus, const spi_device_interface_config_t *cfg, spi_device_handle_t *spi);
int spi_device_transmit(spi_device_handle_t spi, spi_transaction_t *transaction);
