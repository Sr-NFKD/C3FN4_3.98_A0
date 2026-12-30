#pragma once

#include <stdatomic.h>
#include "ble_protocol.h"
#include "bsp/yrd_frame.h"

enum {
    PHOTO_IDLE, PHOTO_RECEIVING, PHOTO_REFRESHING, PHOTO_DONE, PHOTO_FAILED
};
enum {
    BLE_COMMAND_OK, BLE_COMMAND_INVALID, BLE_COMMAND_STORAGE_ERROR,
    BLE_COMMAND_STATE_ERROR, BLE_COMMAND_NOT_SUPPORTED, BLE_COMMAND_BUSY
};

/* Even the largest reply fits in one notification at MTU 23. */
typedef struct {
    uint8_t payload[10];
    uint8_t size;
} ble_command_reply_t;

typedef struct {
    yrd_frame_t frame;
    atomic_uint state;
    uint32_t id, expected_crc, crc, received;
    /* Both clients use stop-and-wait, retrying a lost reply with the same sequence. */
    bool cached;
    uint8_t command;
    uint16_t sequence, length;
    uint32_t payload_crc;
    ble_command_reply_t reply;
} photo_session_t;

/* True only when a newly verified frame should be displayed. */
bool photo_command(photo_session_t *s, const ble_frame_view_t *req, ble_command_reply_t *reply);
void photo_status(const photo_session_t *s, uint8_t out[20]);
