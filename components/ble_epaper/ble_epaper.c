#include "ble_epaper.h"
#include "ble_commands.h"
#include "ble_service.h"
#include "bsp/bsp_display.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static photo_session_t session;
static TaskHandle_t display_task;

/* NimBLE serializes writes, status reads and disconnects on the host task.
 * Only the display worker touches SPI. It owns the frame while state is 2. */
static void display_worker(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        esp_err_t err = bsp_display_refresh(&session.frame);
        atomic_store(&session.state, err == ESP_OK ? PHOTO_DONE : PHOTO_FAILED);
        ESP_LOGI("photo", "refresh: %s", esp_err_to_name(err));
    }
}

static void receive(const ble_frame_view_t *req, void *ctx)
{
    ble_command_reply_t reply;
    if (photo_command(&session, req, &reply)) xTaskNotifyGive(display_task);
    const ble_frame_view_t response = {
        .version = BLE_PROTO_VERSION, .type = req->type | BLE_PROTO_RESPONSE_BIT,
        .sequence = req->sequence, .payload_len = reply.size, .payload = reply.payload,
    };
    uint8_t encoded[BLE_PROTO_HEADER_SIZE + sizeof(reply.payload) + BLE_PROTO_CRC_SIZE];
    size_t length;
    if (ble_proto_encode(&response, encoded, sizeof(encoded), &length) != BLE_PROTO_OK ||
        ble_service_notify(encoded, length) != 0)
        ESP_LOGW("photo", "missing acknowledgement for seq %u", req->sequence);
}

void ble_epaper_disconnected(void)
{
    /* Discard connection-local sequence numbers but allow PHOTO_BEGIN resume. */
    session.cached = false;
}

void ble_epaper_read_status(uint8_t out[20])
{
    photo_status(&session, out);
}

esp_err_t ble_epaper_start(void)
{
    if (xTaskCreate(display_worker, "yrd_refresh", 4096, NULL, 2, &display_task) != pdPASS)
        return ESP_ERR_NO_MEM;
    if (ble_service_start(receive, NULL) != 0) return ESP_FAIL;
    ESP_LOGI("photo", "YRD0400-Photo ready, heap %u", (unsigned)esp_get_free_heap_size());
    return ESP_OK;
}
