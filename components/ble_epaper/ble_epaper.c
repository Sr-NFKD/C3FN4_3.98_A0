#include "ble_epaper.h"
#include "ble_commands.h"
#include "ble_service.h"
#include "bsp/bsp_display.h"
#include "esp_log.h"
#include "esp_system.h"
#include "firmware_update.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static photo_session_t session;
static TaskHandle_t display_task;
static QueueHandle_t inbox;
static atomic_uint epoch;
static uint8_t status[20];
static portMUX_TYPE status_lock = portMUX_INITIALIZER_UNLOCKED;

typedef struct {
    unsigned epoch;
    ble_frame_view_t req;
    uint8_t data[BLE_PROTO_MAX_PAYLOAD];
} message_t;

/* Only the display worker touches SPI. It owns the frame while state is 2. */
static void display_worker(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        esp_err_t err = bsp_display_refresh(&session.frame);
        portENTER_CRITICAL(&status_lock);
        status[1] = err == ESP_OK ? PHOTO_DONE : PHOTO_FAILED;
        status[2] = err != ESP_OK;
        atomic_store(&session.state, status[1]);
        portEXIT_CRITICAL(&status_lock);
        ESP_LOGI("photo", "refresh: %s", esp_err_to_name(err));
    }
}

static void receive(const ble_frame_view_t *req, void *ctx)
{
    static message_t msg; /* NimBLE host task only */
    msg.epoch = atomic_load(&epoch);
    msg.req = *req;
    if (req->payload_len) memcpy(msg.data, req->payload, req->payload_len);
    if (xQueueSend(inbox, &msg, 0) != pdTRUE)
        ESP_LOGW("photo", "queue full; client will retry seq %u", req->sequence);
}

static void respond(const ble_frame_view_t *req, const ble_command_reply_t *reply)
{
    const ble_frame_view_t response = {
        .version = BLE_PROTO_VERSION, .type = req->type | BLE_PROTO_RESPONSE_BIT,
        .sequence = req->sequence, .payload_len = reply->size, .payload = reply->payload,
    };
    uint8_t encoded[BLE_PROTO_HEADER_SIZE + sizeof(reply->payload) + BLE_PROTO_CRC_SIZE];
    size_t length;
    if (ble_proto_encode(&response, encoded, sizeof(encoded), &length) != BLE_PROTO_OK ||
        ble_service_notify(encoded, length) != 0)
        ESP_LOGW("photo", "missing acknowledgement for seq %u", req->sequence);
}

/* Keep erase, image verification and rollback bookkeeping off the NimBLE stack. */
static void command_worker(void *arg)
{
    static message_t msg;
    unsigned current = 0;
    bool rebooting = false;
    for (;;) {
        bool have = xQueueReceive(inbox, &msg, pdMS_TO_TICKS(250)) == pdTRUE;
        if (current != atomic_load(&epoch)) {
            current = atomic_load(&epoch);
            session.cached = false;
            firmware_update_abort(); /* Image transfers can resume; firmware must restart. */
        }
        if (!have || msg.epoch != current) continue;
        msg.req.payload = msg.data;
        ble_command_reply_t reply = {.size = 1, .payload = {BLE_COMMAND_BUSY}};
        if (!rebooting || msg.req.type == BLE_CMD_OTA_END) {
            bool refresh = photo_command(&session, &msg.req, &reply);
            portENTER_CRITICAL(&status_lock);
            photo_status(&session, status);
            portEXIT_CRITICAL(&status_lock);
            if (refresh) xTaskNotifyGive(display_task);
        }
        if (current == atomic_load(&epoch)) respond(&msg.req, &reply);
        if (msg.req.type == BLE_CMD_OTA_END && reply.payload[0] == BLE_COMMAND_OK) {
            rebooting = true;
            if (firmware_update_schedule_restart() != ESP_OK) {
                vTaskDelay(pdMS_TO_TICKS(2000));
                esp_restart();
            }
        }
    }
}

void ble_epaper_disconnected(void)
{
    atomic_fetch_add(&epoch, 1);
}

void ble_epaper_read_status(uint8_t out[20])
{
    portENTER_CRITICAL(&status_lock);
    memcpy(out, status, 20);
    portEXIT_CRITICAL(&status_lock);
}

esp_err_t ble_epaper_start(void)
{
    photo_status(&session, status);
    inbox = xQueueCreate(3, sizeof(message_t));
    if (!inbox || xTaskCreate(display_worker, "yrd_refresh", 4096, NULL, 2, &display_task) != pdPASS ||
        xTaskCreate(command_worker, "ble_commands", 6144, NULL, 4, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;
    if (ble_service_start(receive, NULL) != 0) return ESP_FAIL;
    firmware_update_confirm_boot();
    ESP_LOGI("photo", "YRD0400-Photo ready, heap %u", (unsigned)esp_get_free_heap_size());
    return ESP_OK;
}
