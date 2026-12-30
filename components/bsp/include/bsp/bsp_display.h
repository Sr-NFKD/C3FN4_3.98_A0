#pragma once
#include "esp_err.h"
#include "bsp/yrd_frame.h"

esp_err_t bsp_display_init(void);
esp_err_t bsp_display_refresh(const yrd_frame_t *frame);
