#include "ble_commands.h"
#include "firmware_update.h"
#include <string.h>

static uint32_t read32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void write32(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = value >> (8 * i);
}

void photo_status(const photo_session_t *s, uint8_t out[20])
{
    const unsigned state = atomic_load(&s->state);
    out[0] = 1;
    out[1] = state;
    out[2] = state == PHOTO_FAILED;
    out[3] = 6;
    write32(out + 4, s->received);
    write32(out + 8, YRD_FRAME_BYTES);
    write32(out + 12, YRD_WIDTH | (YRD_HEIGHT << 16));
    write32(out + 16, s->crc);
}

static uint8_t ota_command(const ble_frame_view_t *req, ble_command_reply_t *reply)
{
    const uint8_t *p = req->payload;
    const size_t len = req->payload_len;
    esp_err_t err;
    switch (req->type) {
    case BLE_CMD_OTA_BEGIN:
        if (len != 8) return BLE_COMMAND_INVALID;
        err = firmware_update_begin(read32(p), read32(p + 4));
        if (err == ESP_OK) {
            write32(reply->payload + 1, firmware_update_received());
            write32(reply->payload + 5, firmware_update_capacity());
            reply->size = 9;
        }
        break;
    case BLE_CMD_OTA_DATA:
        if (len <= 4) return BLE_COMMAND_INVALID;
        err = firmware_update_write(read32(p), p + 4, len - 4);
        if (err == ESP_OK) {
            write32(reply->payload + 1, firmware_update_received());
            reply->size = 5;
        }
        break;
    case BLE_CMD_OTA_END:
        if (len) return BLE_COMMAND_INVALID;
        err = firmware_update_commit();
        break;
    case BLE_CMD_OTA_ABORT:
        if (len) return BLE_COMMAND_INVALID;
        firmware_update_abort();
        return BLE_COMMAND_OK;
    default:
        return BLE_COMMAND_NOT_SUPPORTED;
    }
    if (err == ESP_OK) return BLE_COMMAND_OK;
    if (err == ESP_ERR_INVALID_ARG || err == ESP_ERR_INVALID_SIZE || err == ESP_ERR_INVALID_CRC)
        return BLE_COMMAND_INVALID;
    if (err == ESP_ERR_INVALID_STATE || err == ESP_ERR_TIMEOUT) return BLE_COMMAND_STATE_ERROR;
    return BLE_COMMAND_STORAGE_ERROR;
}

static uint8_t process(photo_session_t *s, const ble_frame_view_t *req, ble_command_reply_t *reply)
{
    const uint8_t *p = req->payload;
    const size_t len = req->payload_len;
    const unsigned state = atomic_load(&s->state);
    const bool active = state == PHOTO_RECEIVING;
    uint8_t *out = reply->payload;
    if (req->type == BLE_CMD_GET_INFO) {
        if (len) return BLE_COMMAND_INVALID;
        out[1] = 2; /* Photo-only schema. PHOTO_BEGIN returns the exact resume offset. */
        out[2] = active;
        write32(out + 3, active ? s->id : 0);
        reply->size = 7;
        return BLE_COMMAND_OK;
    }
    if (req->type == BLE_CMD_OTA_INFO) {
        if (len) return BLE_COMMAND_INVALID;
        firmware_update_identity(out + 1);
        reply->size = 10;
        return BLE_COMMAND_OK;
    }
    if (req->type >= BLE_CMD_OTA_BEGIN && req->type <= BLE_CMD_OTA_ABORT) {
        if (active || state == PHOTO_REFRESHING) return BLE_COMMAND_BUSY;
        return ota_command(req, reply);
    }
    if (req->type < BLE_CMD_PHOTO_BEGIN || req->type > BLE_CMD_PHOTO_ABORT)
        return BLE_COMMAND_NOT_SUPPORTED;
    if (state == PHOTO_REFRESHING || firmware_update_active()) return BLE_COMMAND_BUSY;
    switch (req->type) {
    case BLE_CMD_PHOTO_BEGIN:
        if (len != 13 || p[4] != 0 || read32(p + 5) != YRD_FRAME_BYTES)
            return BLE_COMMAND_INVALID;
        if (active) {
            if (s->id != read32(p) || s->expected_crc != read32(p + 9))
                return BLE_COMMAND_STATE_ERROR;
        } else {
            s->id = read32(p);
            s->expected_crc = read32(p + 9);
            s->crc = s->received = 0;
            atomic_store(&s->state, PHOTO_RECEIVING);
        }
        write32(out + 2, s->received);
        write32(out + 6, YRD_FRAME_BYTES);
        reply->size = 10;
        return BLE_COMMAND_OK;
    case BLE_CMD_PHOTO_DATA:
        if (!active) return BLE_COMMAND_STATE_ERROR;
        if (len <= 4 || read32(p) != s->received ||
            !yrd_frame_write(&s->frame, s->received, p + 4, len - 4))
            return BLE_COMMAND_INVALID;
        s->crc = ble_proto_crc32_update(s->crc, p + 4, len - 4);
        s->received += len - 4;
        write32(out + 1, s->received);
        reply->size = 5;
        return BLE_COMMAND_OK;
    case BLE_CMD_PHOTO_END:
        if (!active || s->received != YRD_FRAME_BYTES) return BLE_COMMAND_STATE_ERROR;
        if (len != 4 || read32(p) != s->expected_crc || s->crc != s->expected_crc) {
            s->received = s->crc = 0;
            atomic_store(&s->state, PHOTO_IDLE);
            return BLE_COMMAND_INVALID;
        }
        write32(out + 2, s->id);
        write32(out + 6, s->received);
        reply->size = 10;
        atomic_store(&s->state, PHOTO_REFRESHING);
        return BLE_COMMAND_OK;
    case BLE_CMD_PHOTO_ABORT:
        if (len) return BLE_COMMAND_INVALID;
        if (!active) return BLE_COMMAND_STATE_ERROR;
        s->received = s->crc = 0;
        atomic_store(&s->state, PHOTO_IDLE);
        return BLE_COMMAND_OK;
    default:
        return BLE_COMMAND_NOT_SUPPORTED;
    }
}

bool photo_command(photo_session_t *s, const ble_frame_view_t *req, ble_command_reply_t *reply)
{
    *reply = (ble_command_reply_t){.size = 1, .payload = {BLE_COMMAND_INVALID}};
    if (req->version != BLE_PROTO_VERSION || req->payload_len > BLE_PROTO_MAX_PAYLOAD ||
        (req->payload_len && !req->payload)) return false;
    const uint32_t crc = ble_proto_crc32(req->payload, req->payload_len);
    if (s->cached && s->sequence == req->sequence) {
        if (s->command == req->type && s->length == req->payload_len && s->payload_crc == crc)
            *reply = s->reply;
        return false;
    }
    reply->payload[0] = process(s, req, reply);
    s->command = req->type;
    s->sequence = req->sequence;
    s->length = req->payload_len;
    s->payload_crc = crc;
    s->reply = *reply;
    s->cached = true;
    return req->type == BLE_CMD_PHOTO_END && reply->payload[0] == BLE_COMMAND_OK;
}
