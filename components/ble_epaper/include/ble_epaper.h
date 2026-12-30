#pragma once
#include "esp_err.h"
#include <stdint.h>

esp_err_t ble_epaper_start(void);
void ble_epaper_read_status(uint8_t out[20]);
void ble_epaper_disconnected(void);
