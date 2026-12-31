#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ble_commands.h"
#include "bsp/bsp_display.h"
#include "firmware_update.h"

/* Transport stubs. The actual ESP OTA implementation is exercised by test_ota. */
static bool updating;
static uint32_t fw_received;
esp_err_t firmware_update_begin(uint32_t size, uint32_t crc)
{
    assert(size == 1000 && crc == 42);
    updating = true;
    fw_received = 0;
    return ESP_OK;
}
esp_err_t firmware_update_write(uint32_t offset, const void *data, size_t size)
{
    assert(updating && data && fw_received == offset);
    fw_received += size;
    return ESP_OK;
}
void firmware_update_identity(uint8_t out[9]) { out[0] = 1; out[1] = 42; }
bool firmware_update_active(void) { return updating; }
void firmware_update_abort(void) { updating = false; }
uint32_t firmware_update_received(void) { return fw_received; }
uint32_t firmware_update_capacity(void) { return 0x160000; }
esp_err_t firmware_update_commit(void) { return ESP_ERR_INVALID_STATE; }

static photo_session_t session;
static uint8_t image[YRD_FRAME_BYTES], expected[2][YRD_PASS_BYTES];
static uint16_t seq = 0xfff0;
static ble_command_reply_t reply;
static unsigned refresh_requests;

static void put32(uint8_t *p, uint32_t n)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = n >> (8 * i);
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void receive(const ble_frame_view_t *req, void *ctx)
{
    (void)ctx;
    if (photo_command(&session, req, &reply)) ++refresh_requests;
}

static void send_cmd(uint8_t type, const uint8_t *data, uint16_t len, uint8_t result)
{
    ble_proto_stream_t stream;
    ble_proto_stream_init(&stream, receive, NULL);
    const ble_frame_view_t req = {BLE_PROTO_VERSION, type, ++seq, len, data};
    uint8_t wire[BLE_PROTO_MAX_FRAME];
    size_t count = 0;
    assert(ble_proto_encode(&req, wire, sizeof(wire), &count) == BLE_PROTO_OK);
    assert(ble_proto_stream_feed(&stream, wire, 5) == 0);
    assert(ble_proto_stream_feed(&stream, wire + 5, count - 5) == 1);
    assert(reply.payload[0] == result && reply.size <= 10);
    const ble_command_reply_t ack = reply;
    assert(!photo_command(&session, &req, &reply));  /* lost notification */
    assert(memcmp(&ack, &reply, sizeof(reply)) == 0);
}

static void upload(void)
{
    assert(YRD_FRAME_BYTES == 211968 && YRD_PASS_BYTES == 105984);
    const uint8_t inks[] = {0, 1, 2, 3, 5, 6};
    /* Independent conversion directly from the two manufacturer maps. */
    const uint8_t maps[][7] = {{1,1,2,3,0,1,0}, {0,1,1,3,1,2,1}};
    uint32_t random = 1234;
    for (size_t i = 0; i < YRD_FRAME_BYTES * 2; ++i) {
        random = random * 1664525u + 1013904223u;
        unsigned code = inks[i < 6 ? i : (random >> 8) % 6];
        image[i / 2] |= code << (4 - 4 * (i % 2));
        for (int pass = 0; pass < 2; ++pass)
            expected[pass][i / 4] |= maps[pass][code] << (6 - 2 * (i % 4));
    }
    assert(image[0] == 1 && image[1] == 0x23 && image[2] == 0x56);
    assert(expected[0][0] == 0x5b && expected[1][0] == 0x17);
    uint8_t begin[13] = {42}, chunk[502] = {0}, status[20];
    photo_status(&session, status);
    assert(status[1] == PHOTO_IDLE && status[3] == 6 && get32(status + 8) == sizeof(image));
    assert(get32(status + 12) == (768u | 552u << 16));
    assert(ble_proto_crc32((const uint8_t *)"123456789", 9) == 0xcbf43926u);
    send_cmd(3, NULL, 0, BLE_COMMAND_NOT_SUPPORTED);
    send_cmd(0x24, NULL, 0, 0);
    assert(reply.size == 10 && reply.payload[1] == 1 && reply.payload[2] == 42);
    send_cmd(0x20, NULL, 0, BLE_COMMAND_INVALID);
    uint8_t ota[8];
    put32(ota, 1000); put32(ota + 4, 42);
    send_cmd(0x20, ota, 8, 0);
    assert(reply.size == 9 && get32(reply.payload + 5) == 0x160000);
    send_cmd(0x21, chunk, 502, 0);
    assert(get32(reply.payload + 1) == 498 && fw_received == 498);
    send_cmd(10, begin, 13, BLE_COMMAND_BUSY);
    send_cmd(0x22, NULL, 0, BLE_COMMAND_STATE_ERROR);
    send_cmd(0x23, NULL, 0, 0);
    put32(begin + 5, 105984);
    send_cmd(10, begin, 13, BLE_COMMAND_INVALID);
    put32(begin + 5, sizeof(image));
    put32(begin + 9, ble_proto_crc32(image, sizeof(image)));
    send_cmd(10, begin, 13, 0);
    send_cmd(0x20, ota, 8, BLE_COMMAND_BUSY);
    send_cmd(12, begin + 9, 4, BLE_COMMAND_STATE_ERROR);
    chunk[4] = 0x04;
    send_cmd(11, chunk, 5, BLE_COMMAND_INVALID);
    chunk[4] = 0xf1;
    send_cmd(11, chunk, 5, BLE_COMMAND_INVALID);
    chunk[0] = 1; chunk[4] = 0x56;
    send_cmd(11, chunk, 5, BLE_COMMAND_INVALID);
    send_cmd(13, NULL, 0, 0);

    for (int corrupt = 1; corrupt >= 0; --corrupt) {
        send_cmd(10, begin, 13, 0);
        assert(reply.size == 10 && !get32(reply.payload + 2));
        size_t pos = 0;
        while (pos < sizeof(image)) {
            size_t n = pos ? 497 : 1; /* force odd offsets and split pixel groups */
            if (n > sizeof(image) - pos) n = sizeof(image) - pos;
            put32(chunk, pos);
            memcpy(chunk + 4, image + pos, n);
            if (corrupt && !pos) chunk[4] = 0x66;
            send_cmd(11, chunk, 4 + n, 0);
            pos += n;
            assert(reply.size == 5 && get32(reply.payload + 1) == pos);
            if (pos == 1) {
                session.cached = false;
                send_cmd(1, NULL, 0, 0);
                assert(reply.size == 7 && reply.payload[1] == 2 && reply.payload[2] && get32(reply.payload + 3) == 42);
                send_cmd(10, begin, 13, 0);
                assert(get32(reply.payload + 2) == pos);
            }
        }
        send_cmd(12, begin + 9, 4, corrupt ? BLE_COMMAND_INVALID : 0);
        assert(refresh_requests == (corrupt ? 0u : 1u));
    }
    photo_status(&session, status);
    assert(status[1] == PHOTO_REFRESHING && get32(status + 16) == get32(begin + 9));
    send_cmd(10, begin, 13, BLE_COMMAND_BUSY);
    send_cmd(13, NULL, 0, BLE_COMMAND_BUSY);
    puts("BLE: frame CRCs, replay, resume, ink validation, abort, failed and successful commits OK");
}

static int dc, busy, fault;
static int64_t now;
static uint8_t cmd, temperature, commands[40], bands[2];
static unsigned command_count, pass, resets;
static size_t bytes;

int gpio_config(const gpio_config_t *cfg) { (void)cfg; return 0; }
int gpio_set_level(int pin, int level)
{
    if (pin == 6) dc = level;
    else { assert(pin == 7); if (!level) ++resets; }
    return 0;
}
int gpio_get_level(int pin)
{
    assert(pin == 10);
    if (fault == 1) return 0;
    if (busy) { --busy; return 0; }
    return 1;
}
int64_t esp_timer_get_time(void) { return now; }
void vTaskDelay(unsigned ticks) { now += ticks * 10000; }

int spi_bus_initialize(int bus, const spi_bus_config_t *cfg, int dma)
{
    assert(bus == SPI2_HOST && dma == SPI_DMA_CH_AUTO);
    assert(cfg->sclk_io_num == 4 && cfg->mosi_io_num == 3 && cfg->miso_io_num == GPIO_NUM_NC);
    return 0;
}
int spi_bus_add_device(int bus, const spi_device_interface_config_t *cfg, spi_device_handle_t *spi)
{
    assert(bus == SPI2_HOST && cfg->spics_io_num == 5 && cfg->clock_speed_hz == 2000000);
    assert(cfg->mode == 0 && (cfg->flags & SPI_DEVICE_3WIRE) && (cfg->flags & SPI_DEVICE_HALFDUPLEX));
    *spi = &session;
    return 0;
}
int spi_device_transmit(spi_device_handle_t spi, spi_transaction_t *t)
{
    assert(spi && !busy);
    const uint8_t *p = t->tx_buffer;
    size_t n = t->length / 8;
    if (!dc) {
        assert(n == 1 && command_count < sizeof(commands));
        commands[command_count++] = cmd = p[0];
    } else if (t->rxlength) {
        assert(cmd == 0x40 && t->rxlength == 8 && t->flags == SPI_TRANS_USE_RXDATA);
        t->rx_data[0] = temperature;
    } else if (cmd == 0x00) {
        assert(n == 2 && p[0] == 0x27 && p[1] == 0x29);
    } else if (cmd == 0x83) {
        const uint8_t window[] = {0,0,2,255,0,48,2,87,1};
        assert(n == 9 && !memcmp(p, window, n));
    } else if (cmd == 0xe6) {
        assert(pass < 2 && n == 1);
        bands[pass] = p[0];
    } else if (cmd == 0x10) {
        if (fault == 2) return ESP_FAIL;
        assert(pass < 2 && bytes + n <= YRD_PASS_BYTES);
        assert(!memcmp(p, expected[pass] + bytes, n));
        bytes += n;
    } else if (cmd == 0x17) {
        assert(n == 1 && *p == 0xa5 && bytes == YRD_PASS_BYTES);
        bytes = 0;
        ++pass;
        busy = fault == 3 ? 0 : fault == 4 ? 12000 : 4;
    } else if (cmd == 0x07) {
        assert(pass == 2 && n == 1 && *p == 0xa5);
    }
    return ESP_OK;
}

static void check_panel(int failure, uint8_t temp, int result)
{
    command_count = pass = resets = bytes = busy = 0;
    temperature = temp;
    fault = failure;
    assert(bsp_display_refresh(&session.frame) == result);
    assert(resets == 1);
    if (!result) {
        const uint8_t order[] = {0,1,3,6,0x30,0x41,0x50,0x62,0x83,0xe7,0xe3,0xe9,0xe1,0x41,0x40,
                                 0xe0,0xe6,0x10,0x17,0xe0,0xe6,0x10,0x17,7};
        assert(command_count == sizeof(order) && !memcmp(commands, order, sizeof(order)));
        assert(pass == 2 && bands[0] == yrd_temperature_band(temp) && bands[1] == bands[0] + 5);
    } else assert(pass < 2);
}

int main(void)
{
    upload();
    assert(bsp_display_init() == ESP_OK && !command_count && !resets);
    const uint8_t temps[] = {0, 5, 6, 10, 11, 20, 21, 30, 31, 50};
    for (unsigned i = 0; i < sizeof(temps); ++i) {
        assert(yrd_temperature_band(temps[i]) == 2 + 10 * (i / 2));
        check_panel(0, temps[i], ESP_OK);
    }
    puts("YRD0400: all 211968 SPI data bytes match both vendor maps, 10 temperature boundaries OK");
    check_panel(0, 255, ESP_ERR_INVALID_RESPONSE);
    check_panel(1, 25, ESP_ERR_TIMEOUT);
    check_panel(2, 25, ESP_FAIL);
    check_panel(3, 25, ESP_ERR_TIMEOUT);
    check_panel(4, 25, ESP_ERR_TIMEOUT);
    puts("Panel errors: invalid temperature, reset timeout, SPI failure, missing/stuck BUSYN OK");
    return 0;
}
