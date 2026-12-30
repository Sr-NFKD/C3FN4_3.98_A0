#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Controller order from YRD0400-C, with the 0x27 scan setting. */
#define YRD_WIDTH 768u
#define YRD_HEIGHT 552u
#define YRD_FRAME_BYTES (YRD_WIDTH * YRD_HEIGHT / 2u)
#define YRD_PASS_BYTES (YRD_FRAME_BYTES / 2u)

/* Six inks fit in three bits. Keep one image in SRAM (155.25 KiB) across
 * both passes without allocating two framebuffers or touching old photos. */
typedef struct {
    uint8_t low[YRD_PASS_BYTES];
    uint8_t high[YRD_PASS_BYTES / 2u];
} yrd_frame_t;

bool yrd_frame_write(yrd_frame_t *frame, size_t offset, const uint8_t *src, size_t count);
void yrd_frame_pass(const yrd_frame_t *frame, unsigned pass, size_t offset, uint8_t *out, size_t count);
uint8_t yrd_temperature_band(uint8_t temperature);
