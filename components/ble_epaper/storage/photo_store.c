#include "photo_store.h"

#include <stdlib.h>
#include <string.h>

#include "../ble/ble_protocol.h"

#ifdef ESP_PLATFORM
#include "esp_partition.h"
#include "esp_log.h"
#endif

#ifdef ESP_PLATFORM
/* Dynamic upload bitmaps are owned by this small registry rather than by the
 * four persistent slot objects. At boot this costs only eight pointers; an
 * active upload allocates its bitmap on demand. */
static photo_store_upload_t *s_bitmap_owners[PHOTO_STORE_SLOT_COUNT];
static uint8_t *s_upload_bitmaps[PHOTO_STORE_SLOT_COUNT];
#endif

static void upload_bitmap_release(photo_store_upload_t *upload)
{
#ifdef ESP_PLATFORM
    if (!upload) return;
    for (size_t i = 0; i < PHOTO_STORE_SLOT_COUNT; ++i) {
        if (s_bitmap_owners[i] == upload) {
            free(s_upload_bitmaps[i]);
            s_bitmap_owners[i] = NULL;
            s_upload_bitmaps[i] = NULL;
            upload->received = NULL;
            return;
        }
    }
#else
    (void)upload;
#endif
}

#ifdef ESP_PLATFORM
static uint8_t *upload_bitmap(photo_store_upload_t *upload)
{
    for (size_t i = 0; i < PHOTO_STORE_SLOT_COUNT; ++i) {
        if (s_bitmap_owners[i] == upload) return s_upload_bitmaps[i];
    }
    return NULL;
}

static bool upload_bitmap_take(photo_store_upload_t *upload, uint8_t *bitmap)
{
    for (size_t i = 0; i < PHOTO_STORE_SLOT_COUNT; ++i) {
        if (!s_bitmap_owners[i]) {
            s_bitmap_owners[i] = upload;
            s_upload_bitmaps[i] = bitmap;
            return true;
        }
    }
    return false;
}
#endif

void photo_store_upload_reset(photo_store_upload_t *upload)
{
    if (!upload) return;
    upload_bitmap_release(upload);
    memset(upload, 0, sizeof(*upload));
}

photo_store_status_t photo_store_upload_begin(photo_store_upload_t *upload,
                                              const photo_store_begin_t *begin)
{
    if (!upload || !begin) return PHOTO_STORE_ERR_ARG;
    if (begin->slot >= PHOTO_STORE_SLOT_COUNT || begin->total_len == 0 ||
        begin->total_len > PHOTO_STORE_MAX_SIZE) return PHOTO_STORE_ERR_RANGE;
    /* The ownership registry makes reset safe for both an uninitialised
     * stack object and a live upload that is being restarted. */
    photo_store_upload_reset(upload);
    upload->active = true;
    upload->photo_id = begin->photo_id;
    upload->slot = begin->slot;
    upload->total_len = begin->total_len;
    upload->expected_crc32 = begin->crc32;
    upload->chunk_count = (uint16_t)((begin->total_len + PHOTO_STORE_CHUNK_SIZE - 1u) /
                                     PHOTO_STORE_CHUNK_SIZE);
    return PHOTO_STORE_OK;
}

photo_store_status_t photo_store_upload_mark_data(photo_store_upload_t *upload,
                                                  uint32_t offset, size_t len)
{
    if (!upload || !upload->active) return PHOTO_STORE_ERR_STATE;
    if (len == 0 || offset >= upload->total_len || len > upload->total_len - offset) {
        return PHOTO_STORE_ERR_RANGE;
    }
    const uint32_t end = offset + (uint32_t)len;
    if (end <= upload->next_offset) return PHOTO_STORE_OK;
    if (offset < upload->next_offset) offset = upload->next_offset;
#ifdef ESP_PLATFORM
    uint8_t *received = upload_bitmap(upload);
    /* Android and WeChat normally send in order. A contiguous prefix needs
     * just its length, even for a 211968-byte native photo on the C3. */
    if (!received && offset == upload->next_offset) {
        upload->next_offset = upload->received_bytes = end;
        return PHOTO_STORE_OK;
    }
    if (!received) {
        received = calloc((upload->total_len + 7u) / 8u, 1);
        if (!received || !upload_bitmap_take(upload, received)) {
            free(received);
            return PHOTO_STORE_ERR_NO_SPACE;
        }
        upload->received = received;
    }
#else
    uint8_t *received = upload->received;
#endif
    for (uint32_t byte = offset; byte < end; ++byte) {
        const uint32_t bitmap_byte = byte >> 3;
        const uint8_t bitmap_bit = (uint8_t)(1u << (byte & 7u));
        if ((received[bitmap_byte] & bitmap_bit) == 0) {
            received[bitmap_byte] |= bitmap_bit;
            upload->received_bytes++;
        }
    }
    while (upload->next_offset < upload->total_len &&
           (received[upload->next_offset >> 3] & (1u << (upload->next_offset & 7u)))) {
        ++upload->next_offset;
    }
    return PHOTO_STORE_OK;
}

bool photo_store_upload_complete(const photo_store_upload_t *upload)
{
    return upload && upload->active && upload->received_bytes == upload->total_len;
}

uint32_t photo_store_upload_next_offset(const photo_store_upload_t *upload)
{
    return upload && upload->active ? upload->next_offset : 0;
}

photo_store_status_t photo_store_upload_finish(photo_store_upload_t *upload,
                                               uint32_t actual_crc32,
                                               photo_store_info_t *info)
{
    if (!upload || !upload->active || !info) return PHOTO_STORE_ERR_ARG;
    if (!photo_store_upload_complete(upload)) return PHOTO_STORE_ERR_STATE;
    if (actual_crc32 != upload->expected_crc32) return PHOTO_STORE_ERR_CRC;
    memset(info, 0, sizeof(*info));
    info->valid = true;
    info->photo_id = upload->photo_id;
    info->slot = upload->slot;
    info->length = upload->total_len;
    info->crc32 = actual_crc32;
    upload_bitmap_release(upload);
    upload->active = false;
    return PHOTO_STORE_OK;
}

#ifdef ESP_PLATFORM
static const esp_partition_t *photo_partition;
static photo_store_info_t committed[PHOTO_STORE_SLOT_COUNT];
static photo_store_upload_t uploads[PHOTO_STORE_SLOT_COUNT];
#define PHOTO_BLOCK_COUNT (PHOTO_STORE_SLOT_COUNT * PHOTO_STORE_BANK_COUNT)
#define NO_BLOCK 0x0fu
typedef struct {
    uint8_t first;
    uint8_t second;
} photo_blocks_t;
static photo_blocks_t saved_blocks[PHOTO_STORE_SLOT_COUNT], staging[PHOTO_STORE_SLOT_COUNT];
static uint32_t committed_generation[PHOTO_STORE_SLOT_COUNT];

/* CRC verification intentionally uses one BLE-sized block.  It costs a few
 * more flash reads but avoids reserving a 4 KiB RAM buffer for rare commits. */
static uint8_t crc_read_buf[PHOTO_STORE_CHUNK_SIZE];

#define PHOTO_STORE_META_MAGIC 0x50534d31u
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t photo_id;
    uint32_t length;
    uint32_t crc32;
    uint32_t generation;
    uint32_t header_crc32;
} photo_store_flash_meta_t;

/* A legacy header locates a photo by its fixed pair of blocks. The new
 * header encodes the logical slot and optional second block in the low byte
 * of the magic word. Both headers occupy the same CRC-protected trailer. */
#define PHOTO_STORE_SHARED_META 0x50534e00u
_Static_assert(PHOTO_BLOCK_COUNT < NO_BLOCK, "shared header has a 4-bit block index");
_Static_assert(PHOTO_STORE_BYTES + sizeof(photo_store_flash_meta_t) <= PHOTO_STORE_SLOT_STRIDE,
               "photo trailer must fit the legacy bank");

static size_t block_offset(uint8_t block)
{
    return (size_t)block * PHOTO_STORE_SLOT_STRIDE;
}

esp_err_t photo_store_init(void)
{
    photo_partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "photos");
    if (!photo_partition || photo_partition->size < PHOTO_STORE_PARTITION_SIZE) return ESP_ERR_NOT_FOUND;
    memset(committed, 0, sizeof(committed));
    memset(committed_generation, 0, sizeof(committed_generation));
    for (uint8_t slot = 0; slot < PHOTO_STORE_SLOT_COUNT; ++slot) {
        photo_store_upload_reset(&uploads[slot]);
    }
    for (uint8_t block = 0; block < PHOTO_BLOCK_COUNT; ++block) {
        photo_store_flash_meta_t meta;
        esp_err_t err = esp_partition_read(photo_partition, block_offset(block) + PHOTO_STORE_BYTES,
                                           &meta, sizeof(meta));
        if (err != ESP_OK) return err;
        uint8_t slot = block / PHOTO_STORE_BANK_COUNT;
        uint8_t second = NO_BLOCK;
        if (meta.magic != PHOTO_STORE_META_MAGIC) {
            if ((meta.magic & 0xffffff00u) != PHOTO_STORE_SHARED_META) continue;
            slot = (meta.magic >> 4) & 15u;
            second = meta.magic & 15u;
        }
        if (slot >= PHOTO_STORE_SLOT_COUNT || !meta.length || meta.length > PHOTO_STORE_MAX_SIZE ||
            (meta.length > PHOTO_STORE_BYTES ? second >= PHOTO_BLOCK_COUNT || second == block
                                            : second != NO_BLOCK) ||
            ble_proto_crc32((const uint8_t *)&meta, offsetof(photo_store_flash_meta_t, header_crc32)) !=
                meta.header_crc32) continue;
        if (!committed[slot].valid || (int32_t)(meta.generation - committed_generation[slot]) > 0) {
            saved_blocks[slot] = (photo_blocks_t){block, second};
            committed_generation[slot] = meta.generation;
            committed[slot] = (photo_store_info_t){.valid = true, .photo_id = meta.photo_id,
                .slot = slot, .length = meta.length, .crc32 = meta.crc32};
        }
    }
    return ESP_OK;
}

static void mark_blocks(bool used[], photo_blocks_t blocks)
{
    used[blocks.first] = true;
    if (blocks.second != NO_BLOCK) used[blocks.second] = true;
}

static esp_err_t reserve_blocks(uint8_t slot, uint32_t length, photo_blocks_t *out)
{
    bool used[PHOTO_BLOCK_COUNT] = {false};
    for (uint8_t i = 0; i < PHOTO_STORE_SLOT_COUNT; ++i) {
        if (committed[i].valid) mark_blocks(used, saved_blocks[i]);
        if (uploads[i].active) mark_blocks(used, staging[i]);
    }
    unsigned count = 0;
    *out = (photo_blocks_t){NO_BLOCK, NO_BLOCK};
    /* Prefer the old slot's two banks. Ordinary photos can then still be
     * read by the preceding firmware as long as they keep their home bank. */
    for (uint8_t i = 0; i < PHOTO_BLOCK_COUNT; ++i) {
        uint8_t block = (slot * PHOTO_STORE_BANK_COUNT + (i ^ 1u)) % PHOTO_BLOCK_COUNT;
        if (used[block]) continue;
        if (count == 0) out->first = block;
        if (count == 1 && length > PHOTO_STORE_BYTES) out->second = block;
        ++count;
    }
    unsigned needed = length > PHOTO_STORE_BYTES ? 2 : 1;
    /* Keep at least one spare block after commit so a full album can always
     * replace a photo with a four-colour or compact R39 image atomically. */
    if (count < needed || (count == needed && !committed[slot].valid)) return PHOTO_STORE_ERR_NO_SPACE;
    return ESP_OK;
}

/* Skip the metadata trailer at the end of each independently erased block. */
static esp_err_t transfer(photo_blocks_t blocks, size_t offset, size_t length,
                          uint8_t *read_to, const uint8_t *write_from)
{
    while (length) {
        size_t within = offset % PHOTO_STORE_BYTES;
        size_t take = PHOTO_STORE_BYTES - within;
        if (take > length) take = length;
        uint8_t block = offset < PHOTO_STORE_BYTES ? blocks.first : blocks.second;
        if (block >= PHOTO_BLOCK_COUNT) return ESP_ERR_INVALID_SIZE;
        size_t physical = block_offset(block) + within;
        esp_err_t err;
        if (read_to) {
            err = esp_partition_read(photo_partition, physical, read_to, take);
            read_to += take;
        } else {
            err = esp_partition_write(photo_partition, physical, write_from, take);
            write_from += take;
        }
        if (err != ESP_OK) return err;
        offset += take;
        length -= take;
    }
    return ESP_OK;
}

esp_err_t photo_store_get(uint8_t slot, photo_store_info_t *info,
                          void *buffer, size_t capacity, size_t *out_len)
{
    if (!photo_partition || slot >= PHOTO_STORE_SLOT_COUNT || !info) return ESP_ERR_INVALID_ARG;
    *info = committed[slot];
    if (out_len) *out_len = info->valid ? info->length : 0;
    if (!info->valid) return ESP_ERR_NOT_FOUND;
    if (!buffer || capacity < info->length) return ESP_ERR_INVALID_SIZE;
    return transfer(saved_blocks[slot], 0, info->length, buffer, NULL);
}

esp_err_t photo_store_read(uint8_t slot, size_t offset, void *buffer, size_t len)
{
    if (!photo_partition || slot >= PHOTO_STORE_SLOT_COUNT || !buffer || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const photo_store_info_t *info = &committed[slot];
    if (!info->valid || offset > info->length || len > info->length - offset) {
        return ESP_ERR_INVALID_SIZE;
    }
    return transfer(saved_blocks[slot], offset, len, buffer, NULL);
}

esp_err_t photo_store_begin(const photo_store_begin_t *begin)
{
    if (!photo_partition || !begin || begin->slot >= PHOTO_STORE_SLOT_COUNT) return ESP_ERR_INVALID_ARG;
    if (!begin->total_len || begin->total_len > PHOTO_STORE_MAX_SIZE) return ESP_ERR_INVALID_SIZE;
    uint8_t slot = begin->slot;
    photo_store_upload_reset(&uploads[slot]);
    esp_err_t err = reserve_blocks(slot, begin->total_len, &staging[slot]);
    if (err != ESP_OK) return err;
    if (photo_store_upload_begin(&uploads[slot], begin) != PHOTO_STORE_OK) return ESP_ERR_NO_MEM;
    err = esp_partition_erase_range(photo_partition, block_offset(staging[slot].first), PHOTO_STORE_SLOT_STRIDE);
    if (err == ESP_OK && staging[slot].second != NO_BLOCK) {
        err = esp_partition_erase_range(photo_partition, block_offset(staging[slot].second), PHOTO_STORE_SLOT_STRIDE);
    }
    if (err != ESP_OK) photo_store_upload_reset(&uploads[slot]);
    return err;
}

uint32_t photo_store_next_offset(uint8_t slot)
{
    return slot < PHOTO_STORE_SLOT_COUNT ? photo_store_upload_next_offset(&uploads[slot]) : 0;
}

esp_err_t photo_store_write(uint8_t slot, uint32_t offset, const void *data, size_t len)
{
    if (!photo_partition || slot >= PHOTO_STORE_SLOT_COUNT || !data) return ESP_ERR_INVALID_ARG;
    if (!uploads[slot].active || len == 0 || offset >= uploads[slot].total_len ||
        len > uploads[slot].total_len - offset) return ESP_ERR_INVALID_SIZE;
    esp_err_t err = transfer(staging[slot], offset, len, NULL, data);
    if (err == ESP_OK) {
        photo_store_status_t status = photo_store_upload_mark_data(&uploads[slot], offset, len);
        if (status == PHOTO_STORE_ERR_NO_SPACE) return ESP_ERR_NO_MEM;
        if (status != PHOTO_STORE_OK) return ESP_ERR_INVALID_STATE;
    }
    return err;
}

esp_err_t photo_store_end(const photo_store_begin_t *begin, uint32_t actual_crc32)
{
    if (!begin || begin->slot >= PHOTO_STORE_SLOT_COUNT) return ESP_ERR_INVALID_ARG;
    photo_store_upload_t *upload = &uploads[begin->slot];
    if (!photo_store_upload_complete(upload) || begin->total_len != upload->total_len ||
        begin->photo_id != upload->photo_id) return ESP_ERR_INVALID_STATE;
    if (actual_crc32 != upload->expected_crc32 || begin->crc32 != actual_crc32) return ESP_ERR_INVALID_CRC;
    /* The inactive bank is committed only after a complete read-back CRC. */
    const photo_blocks_t blocks = staging[begin->slot];
    uint32_t crc = 0xffffffffu;
    uint32_t remaining = upload->total_len;
    size_t offset = 0;
    while (remaining) {
        const size_t take = remaining < sizeof(crc_read_buf) ? remaining : sizeof(crc_read_buf);
        esp_err_t err = transfer(blocks, offset, take, crc_read_buf, NULL);
        if (err != ESP_OK) return err;
        for (size_t i = 0; i < take; ++i) {
            crc ^= crc_read_buf[i];
            for (unsigned bit = 0; bit < 8; ++bit) {
                crc = (crc >> 1) ^ (0xedb88320u & (uint32_t)-(int32_t)(crc & 1u));
            }
        }
        offset += take;
        remaining -= (uint32_t)take;
    }
    if ((~crc) != actual_crc32) return ESP_ERR_INVALID_CRC;
    photo_store_flash_meta_t meta = {
        .magic = (blocks.first / PHOTO_STORE_BANK_COUNT == begin->slot && upload->total_len == PHOTO_STORE_BYTES)
                   ? PHOTO_STORE_META_MAGIC
                   : PHOTO_STORE_SHARED_META | ((uint32_t)begin->slot << 4) | blocks.second,
        .photo_id = upload->photo_id,
        .length = upload->total_len,
        .crc32 = actual_crc32,
        .generation = committed_generation[begin->slot] + 1u,
    };
    meta.header_crc32 = ble_proto_crc32((const uint8_t *)&meta,
                                        sizeof(meta) - sizeof(meta.header_crc32));
    esp_err_t meta_err = esp_partition_write(photo_partition,
                                             block_offset(blocks.first) + PHOTO_STORE_BYTES,
                                             &meta, sizeof(meta));
    if (meta_err != ESP_OK) return meta_err;
    committed_generation[begin->slot] = meta.generation;
    saved_blocks[begin->slot] = blocks;
    photo_store_upload_finish(upload, actual_crc32, &committed[begin->slot]);
    return ESP_OK;
}

esp_err_t photo_store_abort(uint8_t slot)
{
    if (slot >= PHOTO_STORE_SLOT_COUNT) return ESP_ERR_INVALID_ARG;
    photo_store_upload_reset(&uploads[slot]);
    return ESP_OK;
}
#else
esp_err_t photo_store_init(void) { return ESP_OK; }
esp_err_t photo_store_get(uint8_t slot, photo_store_info_t *info, void *buffer, size_t capacity, size_t *out_len)
{ (void)slot; (void)info; (void)buffer; (void)capacity; if (out_len) *out_len = 0; return -1; }
esp_err_t photo_store_read(uint8_t slot, size_t offset, void *buffer, size_t len)
{ (void)slot; (void)offset; (void)buffer; (void)len; return -1; }
esp_err_t photo_store_begin(const photo_store_begin_t *begin) { (void)begin; return -1; }
esp_err_t photo_store_write(uint8_t slot, uint32_t offset, const void *data, size_t len)
{ (void)slot; (void)offset; (void)data; (void)len; return -1; }
esp_err_t photo_store_end(const photo_store_begin_t *begin, uint32_t actual_crc32)
{ (void)begin; (void)actual_crc32; return -1; }
esp_err_t photo_store_abort(uint8_t slot) { (void)slot; return ESP_OK; }
#endif
