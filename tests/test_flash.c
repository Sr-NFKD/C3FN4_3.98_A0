/* Exercise the actual ESP_PLATFORM storage path using NOR-flash semantics. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "esp_partition.h"
#include "storage/photo_store.h"
#include "ble/ble_protocol.h"
static uint8_t flash[PHOTO_STORE_PARTITION_SIZE], frame[PHOTO_STORE_BYTES];
static const esp_partition_t partition = {.size=sizeof(flash)};
static int fail_commit;
const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *name) {
    (void)type; (void)subtype; return !strcmp(name,"photos") ? &partition : NULL;
}
esp_err_t esp_partition_read(const esp_partition_t *p,size_t offset,void *buffer,size_t size) {
    if (offset>p->size || size>p->size-offset) return ESP_FAIL;
    memcpy(buffer,flash+offset,size); return ESP_OK;
}
esp_err_t esp_partition_write(const esp_partition_t *p,size_t offset,const void *buffer,size_t size) {
    if (offset>p->size || size>p->size-offset || (fail_commit && offset%PHOTO_STORE_SLOT_STRIDE==PHOTO_STORE_BYTES)) return ESP_FAIL;
    const uint8_t *bytes=buffer;
    for (size_t i=0;i<size;++i) {
        if ((flash[offset+i] & bytes[i])!=bytes[i]) return ESP_FAIL;
        flash[offset+i] &= bytes[i];
    }
    return ESP_OK;
}
esp_err_t esp_partition_erase_range(const esp_partition_t *p,size_t offset,size_t size) {
    if (offset%4096 || size%4096 || offset>p->size || size>p->size-offset) return ESP_FAIL;
    memset(flash+offset,255,size); return ESP_OK;
}
static photo_store_begin_t begin(uint32_t id,uint8_t color) {
    memset(frame,color,sizeof(frame));
    photo_store_begin_t b={.photo_id=id,.slot=2,.total_len=sizeof(frame),.crc32=ble_proto_crc32(frame,sizeof(frame))};
    assert(photo_store_begin(&b)==ESP_OK);
    return b;
}
static void upload(void) {
    size_t middle=sizeof(frame)/2;
    assert(photo_store_write(2,middle,frame+middle,sizeof(frame)-middle)==ESP_OK);
    assert(photo_store_write(2,0,frame,middle)==ESP_OK);
    assert(photo_store_write(2,0,frame,100)==ESP_OK); // identical retransmission
}
static void saved(uint32_t id,uint8_t color) {
    photo_store_info_t info; size_t size; uint8_t sample[128];
    assert(photo_store_get(2,&info,NULL,0,&size)==ESP_ERR_INVALID_SIZE);
    assert(info.valid && info.photo_id==id && size==PHOTO_STORE_BYTES);
    assert(photo_store_read(2,2000,sample,sizeof(sample))==ESP_OK);
    for(size_t i=0;i<sizeof(sample);++i) assert(sample[i]==color);
}
static uint8_t native[PHOTO_STORE_R39_BYTES], restored[PHOTO_STORE_R39_BYTES];

static photo_store_begin_t new_photo(uint8_t slot, uint32_t length, uint32_t id) {
    for (size_t i = 0; i < length; ++i) native[i] = (uint8_t)((i >> 9) + i + id);
    return (photo_store_begin_t){.slot = slot, .total_len = length, .photo_id = id,
                                 .crc32 = ble_proto_crc32(native, length)};
}

static void write_photo(const photo_store_begin_t *b) {
    assert(photo_store_begin(b) == ESP_OK);
    /* One write deliberately spans the metadata gap in a two-block image. */
    assert(photo_store_write(b->slot, 7, native + 7, b->total_len - 7) == ESP_OK);
    assert(photo_store_next_offset(b->slot) == 0);
    assert(photo_store_write(b->slot, 0, native, 7) == ESP_OK);
    assert(photo_store_next_offset(b->slot) == b->total_len);
}

static void check_photo(uint8_t slot, uint32_t length, uint32_t id) {
    photo_store_info_t info;
    size_t size;
    new_photo(slot, length, id);
    assert(photo_store_get(slot, &info, restored, sizeof(restored), &size) == ESP_OK);
    assert(size == length && info.photo_id == id && !memcmp(restored, native, size));
    if (length > PHOTO_STORE_BYTES) {
        assert(photo_store_read(slot, PHOTO_STORE_BYTES - 2, restored, 4) == ESP_OK);
        assert(!memcmp(restored, native + PHOTO_STORE_BYTES - 2, 4));
    }
}

static void check_shared_pool(void) {
    /* Slot 2 contains a committed legacy-format header from the original tests. */
    const uint8_t slots[] = {0, 1, 3};
    for (unsigned i = 0; i < sizeof(slots); ++i) {
        photo_store_begin_t b = new_photo(slots[i], PHOTO_STORE_R39_BYTES, 10 + i);
        write_photo(&b);
        if (i == 1) {
            fail_commit = 1;
            assert(photo_store_end(&b, b.crc32) != ESP_OK);
            fail_commit = 0;
            assert(photo_store_init() == ESP_OK);
            check_photo(0, PHOTO_STORE_R39_BYTES, 10);
            saved(5, 0x1b);
            new_photo(slots[i], b.total_len, b.photo_id);
            write_photo(&b);
        }
        assert(photo_store_end(&b, b.crc32) == ESP_OK);
        assert(photo_store_init() == ESP_OK);
        saved(5, 0x1b);
        for (unsigned j = 0; j <= i; ++j) check_photo(slots[j], PHOTO_STORE_R39_BYTES, 10 + j);
    }
    photo_store_begin_t b = new_photo(2, PHOTO_STORE_R39_BYTES, 50);
    assert(photo_store_begin(&b) == PHOTO_STORE_ERR_NO_SPACE);
    saved(5, 0x1b);
    b = new_photo(1, PHOTO_STORE_R39_LEGACY_BYTES, 51);
    write_photo(&b);
    assert(photo_store_end(&b, b.crc32) == ESP_OK);
    b = new_photo(2, PHOTO_STORE_R39_BYTES, 52);
    write_photo(&b);
    assert(photo_store_end(&b, b.crc32) == ESP_OK);
    assert(photo_store_init() == ESP_OK);
    check_photo(0, PHOTO_STORE_R39_BYTES, 10);
    check_photo(1, PHOTO_STORE_R39_LEGACY_BYTES, 51);
    check_photo(2, PHOTO_STORE_R39_BYTES, 52);
    check_photo(3, PHOTO_STORE_R39_BYTES, 12);
}
static void check_sequential_resume(void) {
    photo_store_upload_t upload = {0};
    photo_store_begin_t b = {.slot = 0, .total_len = PHOTO_STORE_R39_BYTES};
    assert(photo_store_upload_begin(&upload, &b) == PHOTO_STORE_OK && !upload.received);
    assert(photo_store_upload_mark_data(&upload, 0, 4000) == PHOTO_STORE_OK && !upload.received);
    assert(photo_store_upload_mark_data(&upload, 3990, 20) == PHOTO_STORE_OK && !upload.received);
    assert(photo_store_upload_mark_data(&upload, 8000, b.total_len - 8000) == PHOTO_STORE_OK);
    assert(upload.received && photo_store_upload_next_offset(&upload) == 4010);
    assert(photo_store_upload_mark_data(&upload, 4000, 4100) == PHOTO_STORE_OK);
    assert(photo_store_upload_complete(&upload) && photo_store_upload_next_offset(&upload) == b.total_len);
    photo_store_upload_reset(&upload);
}
int main(void) {
    memset(flash,255,sizeof(flash)); assert(photo_store_init()==ESP_OK);
    photo_store_begin_t b=begin(1,0x55); upload(); assert(photo_store_end(&b,b.crc32)==ESP_OK); saved(1,0x55);
    b=begin(2,0xaa); assert(photo_store_write(2,0,frame,1000)==ESP_OK); saved(1,0x55);
    assert(photo_store_abort(2)==ESP_OK); assert(photo_store_init()==ESP_OK); saved(1,0x55);
    b=begin(3,0xaa); upload(); fail_commit=1;
    assert(photo_store_end(&b,b.crc32)!=ESP_OK); fail_commit=0;
    assert(photo_store_init()==ESP_OK); saved(1,0x55);
    b=begin(4,0xaa); upload();
    // Simulate a damaged data byte before final read-back CRC verification.
    size_t other=2*PHOTO_STORE_BANK_COUNT*PHOTO_STORE_SLOT_STRIDE;
    flash[other] &= 0x80;
    assert(photo_store_end(&b,b.crc32)==ESP_ERR_INVALID_CRC);
    assert(photo_store_init()==ESP_OK); saved(1,0x55);
    b=begin(5,0x1b); upload(); assert(photo_store_end(&b,b.crc32)==ESP_OK);
    assert(photo_store_init()==ESP_OK); saved(5,0x1b);
    check_shared_pool();
    check_sequential_resume();
    puts("Flash storage: legacy and R39 photos, capacity, interrupted commits and reboot passed");
    return 0;
}
