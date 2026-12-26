/* Compare real UI pixels before and after partial updates, using a memory panel. */
#include <assert.h>
#include <string.h>
#include <time.h>
#include "storage/photo_store.h"
#include "bsp/bsp_display.h"

static time_t now;
static time_t test_time(time_t *out) { if (out) *out = now; return now; }
#define time test_time
#include "../components/ble_epaper/ui/ui_app.c"
#undef time

static uint8_t panel[PHOTO_STORE_BYTES], snapshot[PHOTO_STORE_BYTES];
static uint8_t strip[16 * EPD_BYTES_PER_LINE], photo[PHOTO_STORE_R39_BYTES];
static size_t photo_length;
static int first_row, partial_count;

int font_store_lookup(uint32_t codepoint, const uint8_t **rows)
{ (void)codepoint; (void)rows; return 0; }
bool bsp_display_custom_supported(void) { return true; }
uint8_t *bsp_display_strip_pixels(void) { return strip; }
void bsp_display_strip_fill(uint8_t ink) { memset(strip, 0x55u * ink, sizeof(strip)); }
void bsp_display_strip_begin(int y) { first_row = y; bsp_display_strip_fill(1); }

void bsp_display_strip_pixel(int x, int y, uint8_t ink)
{
    assert(x >= 0 && x < DISPLAY_EPD_WIDTH && y >= first_row && y < first_row + 16);
    uint8_t *byte = strip + (y-first_row) * EPD_BYTES_PER_LINE + x/4;
    const int shift = 6 - 2*(x%4);
    *byte = (*byte & ~(3u << shift)) | (ink << shift);
}

esp_err_t bsp_display_render(bsp_display_render_fn render, void *ctx)
{
    for (int y = 0; y < DISPLAY_EPD_HEIGHT; y += 16) {
        bsp_display_strip_begin(y);
        if (render(ctx, y) != ESP_OK) return ESP_FAIL;
        int rows = DISPLAY_EPD_HEIGHT - y;
        memcpy(panel + y*EPD_BYTES_PER_LINE, strip, (rows < 16 ? rows : 16)*EPD_BYTES_PER_LINE);
    }
    return ESP_OK;
}

esp_err_t bsp_display_partial_bw(int x, int y, int width, int height,
                                 bsp_display_bw_row_fn render, void *ctx)
{
    assert(x>=0 && y>=0 && x+width<=DISPLAY_EPD_WIDTH && y+height<=DISPLAY_EPD_HEIGHT);
    assert(x%4==0 && width%4==0);
    uint8_t row[EPD_BYTES_PER_LINE];
    ++partial_count;
    for (int dy = height - 1; dy >= 0; --dy) {
        assert(render(ctx, y+dy, row)==ESP_OK);
        for (int dx=0; dx<width; ++dx) {
            int shift = 6-2*(dx%4);
            unsigned action = (row[dx/4] >> shift) & 3u;
            if (!action) continue;
            uint8_t *byte = panel + (y+dy)*EPD_BYTES_PER_LINE + (x+dx)/4;
            unsigned old = (*byte >> shift) & 3u;
            assert((action==1 && old==1) || (action==2 && old==0));
            *byte = (*byte & ~(3u << shift)) | ((action-1u) << shift);
        }
    }
    return ESP_OK;
}

esp_err_t photo_store_get(uint8_t slot, photo_store_info_t *info, void *buf,
                          size_t capacity, size_t *len)
{
    assert(slot==0 && !buf && !capacity);
    info->valid = true;
    *len = photo_length;
    return ESP_ERR_INVALID_SIZE;
}
esp_err_t photo_store_read(uint8_t slot, size_t offset, void *buf, size_t len)
{
    assert(slot==0 && offset+len<=photo_length);
    memcpy(buf, photo+offset, len);
    return ESP_OK;
}

void bsp_display_r39_set_recipe_mask(uint64_t mask) { (void)mask; }

esp_err_t bsp_display_r39(bsp_display_color_fn render, void *ctx, bsp_display_cancel_fn cancel)
{
    (void)cancel;
    const uint8_t recipes[] = {0,16,17,18,21,25,32,34,37,40,41,44,46,48,49,60};
    const uint8_t bases[] = {1,0,2,3};
    int dot = photo_length==PHOTO_STORE_R39_BYTES ? 1 : 4;
    for (int recipe=-1; recipe<64; ++recipe) {
        if (recipe>=0 && recipe%16==0) continue;
        for (int y=0; y<DISPLAY_EPD_HEIGHT; y+=16) {
            assert(render(ctx, y, recipe)==ESP_OK);
            for (int dy=0; dy<16 && y+dy<DISPLAY_EPD_HEIGHT; ++dy) {
                for (int x=0; x<DISPLAY_EPD_WIDTH; ++x) {
                    int index = ((x/dot) + (y+dy)/dot) % 16;
                    int expected = recipe<0 ? bases[recipes[index]/16] : recipe==recipes[index];
                    int shift = 6-2*(x%4);
                    assert(((strip[dy*EPD_BYTES_PER_LINE+x/4]>>shift)&3)==expected);
                }
            }
        }
    }
    return ESP_OK;
}

int main(void)
{
    ui_app_init();
    now = 1796030000;
    assert(ui_app_refresh_clock()==ESP_OK && partial_count==0);
    for (int mode=UI_MODE_CALENDAR_CLOCK; mode<=UI_MODE_CLOCK; ++mode) {
        for (uint8_t rotation=0; rotation<4; ++rotation) {
            ui_app_state_t state = {.mode=mode,.rotation=rotation,.clock_enabled=true,
                .clock_seconds=true,.fast_calendar_clock=true,.fast_clock_page=true};
            ui_app_set_state(&state);
            assert(ui_app_render(NULL)==ESP_OK);
            now += mode==UI_MODE_CLOCK ? 60 : 1;
            int before = partial_count;
            assert(ui_app_refresh_clock()==ESP_OK && partial_count==before+1);
            memcpy(snapshot, panel, sizeof(panel));
            assert(ui_app_render(NULL)==ESP_OK);
            assert(memcmp(snapshot,panel,sizeof(panel))==0);
        }
    }
    for (int dot=1; dot<=4; dot+=3) {
        photo_length = sizeof(photo)/(dot*dot);
        for (int y=0; y<DISPLAY_EPD_HEIGHT/dot; ++y) {
            for (int x=0; x<DISPLAY_EPD_WIDTH/dot; x+=2) {
                photo[(y*DISPLAY_EPD_WIDTH/dot+x)/2] =
                    (((x+y)%16)<<4) | ((x+y+1)%16);
            }
        }
        ui_app_state_t state = {.mode=UI_MODE_PHOTO,.experimental_color_gray=true};
        ui_app_set_state(&state);
        assert(ui_app_render(NULL)==ESP_OK);
    }
    puts("Display: four clock rotations match full refresh, native and compact R39 masks match every pixel");
    return 0;
}
