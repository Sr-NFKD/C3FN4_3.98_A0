#include "ui_app.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "display_driver.h"
#include "epd_panel.h"
#include "font_bitmap.h"
#include "manual_canvas.h"
#include "photo_store.h"

#define EPD_STRIP_ROWS 16
#define EPD_BYTES_PER_LINE (DISPLAY_EPD_WIDTH / 4)

static ui_app_state_t current;
static struct tm clock_history;
static bool clock_history_valid;
static uint8_t clock_old_strip[EPD_STRIP_ROWS * EPD_BYTES_PER_LINE];
typedef struct {
    const manual_canvas_t *canvas;
    display_rect_t logical;
    display_rect_t native;
    struct tm next;
    int cached_strip_y;
} clock_row_context_t;

static display_rect_t calendar_clock_rect(const manual_canvas_t *canvas);

static const char *const MONTHS_CN[] = {
    "一月", "二月", "三月", "四月", "五月", "六月",
    "七月", "八月", "九月", "十月", "十一月", "十二月",
};

static const char *const WEEKDAYS_CN[] = {
    "一", "二", "三", "四", "五", "六", "日",
};

enum {
    DAY_WORKDAY = 0,
    DAY_WEEKEND = 1,
    DAY_HOLIDAY = 2,
    DAY_WORK_SHIFT = 3,
};

typedef struct {
    int year;
    int month;
    int first_day;
    int last_day;
    const char *name;
} holiday_range_t;

static const holiday_range_t HOLIDAY_RANGES[] = {
    {2026, 1, 1, 1, "元旦"},
    {2026, 2, 15, 23, "春节"},
    {2026, 4, 4, 6, "清明"},
    {2026, 5, 1, 5, "劳动"},
    {2026, 6, 19, 21, "端午"},
    {2026, 9, 25, 27, "中秋"},
    {2026, 10, 1, 7, "国庆"},
};

static const holiday_range_t SHIFT_WORKDAYS[] = {
    {2026, 2, 14, 14, "调休"},
    {2026, 2, 28, 28, "调休"},
    {2026, 4, 26, 26, "调休"},
    {2026, 5, 9, 9, "调休"},
    {2026, 9, 20, 20, "调休"},
    {2026, 10, 10, 10, "调休"},
};

static const char *mode_name(ui_mode_t mode)
{
    switch (mode) {
    case UI_MODE_PHOTO:          return "相框";
    case UI_MODE_CALENDAR_PHOTO: return "日历+相框";
    case UI_MODE_STATUS:         return "状态";
    case UI_MODE_CALENDAR:
    default:                     return "日历";
    }
}

static void use_build_date(struct tm *date)
{
    static const char *const months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    char month[4] = {0};
    int day = 1;
    int year = 2026;
    if (sscanf(__DATE__, "%3s %d %d", month, &day, &year) != 3) return;
    for (int i = 0; i < 12; ++i) {
        if (strcmp(month, months[i]) == 0) {
            memset(date, 0, sizeof(*date));
            date->tm_mon = i;
            date->tm_mday = day;
            date->tm_year = year - 1900;
            date->tm_hour = 12;
            mktime(date);
            return;
        }
    }
}

static int month_days(const struct tm *date)
{
    static const uint8_t days[] = {31, 28, 31, 30, 31, 30,
                                   31, 31, 30, 31, 30, 31};
    if (!date || date->tm_mon < 0 || date->tm_mon > 11) return 31;
    if (date->tm_mon != 1) return days[date->tm_mon];
    const int year = date->tm_year + 1900;
    return (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) ? 29 : 28;
}

static int weekday_monday_first(const struct tm *date)
{
    struct tm first = *date;
    first.tm_mday = 1;
    first.tm_hour = 12;
    mktime(&first);
    return (first.tm_wday + 6) % 7;
}

static int weekday_index_monday_first(const struct tm *date)
{
    return (date->tm_wday + 6) % 7;
}

static bool in_range(const holiday_range_t *range, int year, int month, int day)
{
    return range->year == year && range->month == month + 1 &&
           day >= range->first_day && day <= range->last_day;
}

static int day_kind(int year, int month, int day, int monday_weekday)
{
    for (size_t i = 0; i < sizeof(SHIFT_WORKDAYS) / sizeof(SHIFT_WORKDAYS[0]); ++i) {
        if (in_range(&SHIFT_WORKDAYS[i], year, month, day)) return DAY_WORK_SHIFT;
    }
    for (size_t i = 0; i < sizeof(HOLIDAY_RANGES) / sizeof(HOLIDAY_RANGES[0]); ++i) {
        if (in_range(&HOLIDAY_RANGES[i], year, month, day)) return DAY_HOLIDAY;
    }
    return monday_weekday >= 5 ? DAY_WEEKEND : DAY_WORKDAY;
}

static const char *date_kind_label(const struct tm *date)
{
    const int weekday = weekday_index_monday_first(date);
    switch (day_kind(date->tm_year + 1900, date->tm_mon, date->tm_mday, weekday)) {
    case DAY_HOLIDAY: return "节假日";
    case DAY_WORK_SHIFT: return "调休工作日";
    case DAY_WEEKEND: return "周末休息";
    default: return "工作日";
    }
}

static void draw_clock(const manual_canvas_t *canvas, int32_t x, int32_t y,
                       const struct tm *time, bool seconds, bool ready)
{
    const uint8_t separator = current.fast_calendar_clock
        ? MANUAL_COLOR_BLACK : MANUAL_COLOR_RED;
    char hours[3], minutes[3], secs[3];
    if (ready) {
        snprintf(hours, sizeof(hours), "%02d", time->tm_hour);
        snprintf(minutes, sizeof(minutes), "%02d", time->tm_min);
        snprintf(secs, sizeof(secs), "%02d", time->tm_sec);
    } else {
        memcpy(hours, "--", sizeof(hours));
        memcpy(minutes, "--", sizeof(minutes));
        memcpy(secs, "--", sizeof(secs));
    }
    int32_t cursor = manual_canvas_number(canvas, x, y + 2, hours, 25,
                                          MANUAL_COLOR_BLACK);
    manual_canvas_rect_fill(canvas, cursor + 2, y + 10, 3, 3, separator);
    manual_canvas_rect_fill(canvas, cursor + 2, y + 21, 3, 3, separator);
    cursor = manual_canvas_number(canvas, cursor + 8, y + 2, minutes, 25,
                                  MANUAL_COLOR_BLACK);
    if (seconds) {
        manual_canvas_rect_fill(canvas, cursor + 2, y + 12, 2, 2, MANUAL_COLOR_BLACK);
        cursor = manual_canvas_number(canvas, cursor + 7, y + 12, secs, 15,
                                      MANUAL_COLOR_BLACK);
    }
    (void)cursor;
}

static void draw_calendar_clock(const manual_canvas_t *canvas, const struct tm *time, bool ready)
{
    if (!current.clock_enabled) return;
    const display_rect_t rect = calendar_clock_rect(canvas);
    draw_clock(canvas, rect.x, rect.y, time, current.clock_seconds, ready);
}

static void draw_frame(const manual_canvas_t *canvas, int32_t x, int32_t y,
                       int32_t width, int32_t height, uint8_t color)
{
    for (int thickness = 0; thickness < 2; ++thickness) {
        manual_canvas_rect(canvas, x + thickness, y + thickness,
                           width - thickness * 2, height - thickness * 2,
                           color);
    }
}

static void draw_weather_card(const manual_canvas_t *canvas, int32_t x,
                              int32_t y, int32_t width, int32_t height)
{
    draw_frame(canvas, x, y, width, height, MANUAL_COLOR_BLACK);
    manual_canvas_text_utf8(canvas, x + 10, y + 8, "天气", MANUAL_COLOR_BLACK, 1);

    uint8_t weather_kind = 0;
    const char *summary = current.weather_summary[0] ? current.weather_summary : "待更新";
    if (strstr(summary, "雨") || strstr(summary, "rain")) weather_kind = 3;
    else if (strstr(summary, "雪") || strstr(summary, "snow")) weather_kind = 4;
    else if (strstr(summary, "云") || strstr(summary, "cloud")) weather_kind = 2;
    const int icon_scale = width < 200 ? 2 : 3;
    manual_canvas_weather_icon(canvas,
                               x + width - 24 * icon_scale - 8, y + 18,
                               weather_kind,
                               current.weather_stale ? MANUAL_COLOR_YELLOW :
                                                       MANUAL_COLOR_RED,
                               icon_scale);

    char temperature[16];
    if (current.weather_summary[0]) {
        const int value = current.temperature_c10;
        const unsigned magnitude = (unsigned)(value < 0 ? -value : value);
        snprintf(temperature, sizeof(temperature), "%s%d.%d C",
                 value < 0 ? "-" : "", (int)(magnitude / 10u),
                 (int)(magnitude % 10u));
    } else {
        snprintf(temperature, sizeof(temperature), "-- C");
    }
    const int32_t temp_y = y + 52;
    const int32_t summary_y = y + 112;
    const int32_t update_y = y + height - 24;
    manual_canvas_text_utf8(canvas, x + 10, temp_y, temperature,
                            MANUAL_COLOR_RED, 1);
    manual_canvas_text_utf8(canvas, x + 10, summary_y, summary,
                            current.weather_stale ? MANUAL_COLOR_YELLOW :
                                                    MANUAL_COLOR_BLACK,
                            1);
    manual_canvas_text_compact(canvas, x + 10, update_y,
                               current.weather_stale ? "天气过期" : "每6小时更新",
                               MANUAL_COLOR_BLACK);
}

static void draw_status_footer(const manual_canvas_t *canvas, int32_t x,
                               int32_t y)
{
    manual_canvas_wifi_icon(canvas, x, y + 1, current.wifi_connected,
                            current.wifi_connected ? MANUAL_COLOR_BLACK :
                                                     MANUAL_COLOR_RED,
                            1);
    manual_canvas_text_compact(canvas, x + 20, y,
                               current.wifi_connected ? "在线" : "配网中",
                               current.wifi_connected ? MANUAL_COLOR_BLACK :
                                                        MANUAL_COLOR_RED);
    manual_canvas_text_compact(canvas, x + 78, y,
                               current.ntp_synced ? "已同步" : "未同步",
                               current.ntp_synced ? MANUAL_COLOR_BLACK :
                                                    MANUAL_COLOR_YELLOW);
}

static void draw_calendar_grid(const manual_canvas_t *canvas,
                               const struct tm *date, int32_t x, int32_t y,
                               int32_t cell_width, int32_t cell_height)
{
    const int days = month_days(date);
    const int first = weekday_monday_first(date);
    const int year = date->tm_year + 1900;
    const int32_t grid_width = cell_width * 7;
    const int32_t grid_height = cell_height * 6;
    const int32_t body_y = y + 28;

    for (int col = 0; col < 7; ++col) {
        manual_canvas_text_utf8(canvas, x + col * cell_width + cell_width / 2 - 16,
                                y - 8, WEEKDAYS_CN[col],
                                col >= 5 ? MANUAL_COLOR_RED : MANUAL_COLOR_BLACK,
                                1);
    }
    manual_canvas_rect(canvas, x, body_y, grid_width, grid_height,
                       MANUAL_COLOR_BLACK);
    for (int col = 1; col < 7; ++col) {
        manual_canvas_line(canvas, x + col * cell_width, body_y,
                           x + col * cell_width, body_y + grid_height - 1,
                           MANUAL_COLOR_BLACK);
    }
    for (int row = 1; row < 6; ++row) {
        manual_canvas_line(canvas, x, body_y + row * cell_height,
                           x + grid_width - 1, body_y + row * cell_height,
                           MANUAL_COLOR_BLACK);
    }

    char cell[12];
    for (int day = 1; day <= days; ++day) {
        const int position = first + day - 1;
        const int col = position % 7;
        const int row = position / 7;
        const int32_t cell_x = x + col * cell_width;
        const int32_t cell_y = body_y + row * cell_height;
        const int weekday = (first + day - 1) % 7;
        const int kind = day_kind(year, date->tm_mon, day, weekday);
        const bool today = day == date->tm_mday;
        if (today) {
            manual_canvas_rect_fill(canvas, cell_x + 2, cell_y + 2,
                                    cell_width - 3, cell_height - 3,
                                    MANUAL_COLOR_YELLOW);
        } else if (kind == DAY_HOLIDAY) {
            manual_canvas_rect_fill(canvas, cell_x + 2, cell_y + cell_height - 9,
                                    cell_width - 3, 7, MANUAL_COLOR_YELLOW);
        }
        snprintf(cell, sizeof(cell), "%d", day);
        const int digit_width = day >= 10 ? 36 : 18;
        const uint8_t digit_color = (today || kind == DAY_HOLIDAY || weekday >= 5)
                                         ? MANUAL_COLOR_RED : MANUAL_COLOR_BLACK;
        manual_canvas_text_utf8(canvas, cell_x + cell_width / 2 - digit_width / 2,
                                cell_y + 8, cell, digit_color, 1);
        if (kind == DAY_HOLIDAY || kind == DAY_WORK_SHIFT) {
            manual_canvas_text_utf8(canvas, cell_x + cell_width - 36,
                                    cell_y + cell_height - 33,
                                    kind == DAY_HOLIDAY ? "休" : "班",
                                    kind == DAY_HOLIDAY ? MANUAL_COLOR_RED :
                                                          MANUAL_COLOR_BLACK,
                                    1);
        }
    }
}

static void draw_calendar_landscape(const manual_canvas_t *canvas,
                                    const struct tm *date, bool with_photo)
{
    const int32_t margin = 16;
    const int32_t side_x = margin;
    const int32_t side_width = 242;
    const int32_t grid_x = side_x + side_width + 16;
    const int32_t grid_width = canvas->width - grid_x - margin;
    const int32_t cell_width = grid_width / 7;

    draw_frame(canvas, 4, 4, canvas->width - 8, canvas->height - 8,
               MANUAL_COLOR_BLACK);
    draw_frame(canvas, side_x, margin, side_width, canvas->height - margin * 2,
               MANUAL_COLOR_BLACK);

    char title[32];
    snprintf(title, sizeof(title), "%04d", date->tm_year + 1900);
    manual_canvas_text_utf8(canvas, side_x + 16, margin + 8, title,
                            MANUAL_COLOR_BLACK, 1);
    manual_canvas_text_utf8(canvas, side_x + 108, margin + 4,
                            MONTHS_CN[date->tm_mon], MANUAL_COLOR_RED, 1);
    char day[8];
    snprintf(day, sizeof(day), "%d", date->tm_mday);
    manual_canvas_date_digits(canvas, side_x + 16, margin + 50, day,
                              MANUAL_COLOR_RED);
    char weekday[32];
    snprintf(weekday, sizeof(weekday), "星期%s",
             WEEKDAYS_CN[weekday_index_monday_first(date)]);
    manual_canvas_text_utf8(canvas, side_x + 18, margin + 142, weekday,
                            MANUAL_COLOR_BLACK, 1);
    manual_canvas_text_utf8(canvas, side_x + 18, margin + 194,
                            date_kind_label(date), MANUAL_COLOR_RED, 1);

    draw_weather_card(canvas, side_x + 16, margin + 230, side_width - 32, 218);
    if (with_photo) {
        char photo[24];
        snprintf(photo, sizeof(photo), "相框 %u", current.photo_slot + 1u);
        manual_canvas_text_compact(canvas, side_x + 18, canvas->height - 66,
                                   photo, MANUAL_COLOR_RED);
    }
    draw_status_footer(canvas, side_x + 18, canvas->height - 44);

    manual_canvas_text_utf8(canvas, grid_x, margin + 4, "月历",
                            MANUAL_COLOR_BLACK, 1);
    draw_calendar_grid(canvas, date, grid_x, margin + 62, cell_width, 64);
    char plan[64];
    snprintf(plan, sizeof(plan), "今日计划:%s",
             current.today_plan[0] ? current.today_plan : "无");
    manual_canvas_text_medium(canvas, grid_x, canvas->height - 42, plan,
                              MANUAL_COLOR_BLACK);
}

static void draw_calendar_portrait(const manual_canvas_t *canvas,
                                   const struct tm *date, bool with_photo)
{
    const int32_t margin = 14;
    const int32_t top_right = canvas->width - 208;
    const int32_t grid_width = canvas->width - margin * 2;
    const int32_t cell_width = grid_width / 7;

    draw_frame(canvas, 4, 4, canvas->width - 8, canvas->height - 8,
               MANUAL_COLOR_BLACK);
    char title[32];
    snprintf(title, sizeof(title), "%04d", date->tm_year + 1900);
    manual_canvas_text_utf8(canvas, margin, 18, title, MANUAL_COLOR_BLACK, 1);
    manual_canvas_text_utf8(canvas, margin + 108, 14, MONTHS_CN[date->tm_mon],
                            MANUAL_COLOR_RED, 1);
    char day[8];
    snprintf(day, sizeof(day), "%d", date->tm_mday);
    manual_canvas_date_digits(canvas, margin, 58, day, MANUAL_COLOR_RED);
    char weekday[32];
    snprintf(weekday, sizeof(weekday), "星期%s",
             WEEKDAYS_CN[weekday_index_monday_first(date)]);
    manual_canvas_text_utf8(canvas, margin, 142, weekday, MANUAL_COLOR_BLACK, 1);
    manual_canvas_text_utf8(canvas, margin, 194, date_kind_label(date),
                            MANUAL_COLOR_RED, 1);

    draw_weather_card(canvas, top_right, 16, 194, 208);
    draw_calendar_grid(canvas, date, margin, 282, cell_width, 64);
    char plan[64];
    snprintf(plan, sizeof(plan), "今日计划:%s",
             current.today_plan[0] ? current.today_plan : "无");
    manual_canvas_text_medium(canvas, margin, canvas->height - 72, plan,
                              MANUAL_COLOR_BLACK);
    if (with_photo) {
        char photo[24];
        snprintf(photo, sizeof(photo), "相框 %u", current.photo_slot + 1u);
        manual_canvas_text_compact(canvas, top_right, 232, photo,
                                   MANUAL_COLOR_RED);
    }
    draw_status_footer(canvas, margin, canvas->height - 44);
}

static void draw_status_page(const manual_canvas_t *canvas)
{
    const int32_t margin = canvas->width < 600 ? 18 : 28;
    draw_frame(canvas, 4, 4, canvas->width - 8, canvas->height - 8,
               MANUAL_COLOR_BLACK);
    manual_canvas_text_utf8(canvas, margin, margin + 12, "状态",
                            MANUAL_COLOR_BLACK, 1);
    manual_canvas_text_utf8(canvas, margin, margin + 54, "网络", MANUAL_COLOR_BLACK, 1);
    manual_canvas_text_utf8(canvas, margin + 180, margin + 54,
                            current.wifi_connected ? "已连接" : "未连接",
                            current.wifi_connected ? MANUAL_COLOR_BLACK :
                                                     MANUAL_COLOR_RED,
                            1);
    manual_canvas_text_utf8(canvas, margin, margin + 88, "时间同步",
                            MANUAL_COLOR_BLACK, 1);
    manual_canvas_text_utf8(canvas, margin + 180, margin + 88,
                            current.ntp_synced ? "已同步" : "等待校时",
                            current.ntp_synced ? MANUAL_COLOR_BLACK :
                                                 MANUAL_COLOR_YELLOW,
                            1);
    manual_canvas_text_utf8(canvas, margin, margin + 122, "主页",
                            MANUAL_COLOR_BLACK, 1);
    manual_canvas_text_utf8(canvas, margin + 180, margin + 122,
                            mode_name(current.mode), MANUAL_COLOR_RED, 1);
    manual_canvas_text_utf8(canvas, margin, margin + 156, "时区",
                            MANUAL_COLOR_BLACK, 1);
    manual_canvas_text_utf8(canvas, margin + 180, margin + 156,
                            current.timezone[0] ? current.timezone : "--",
                            MANUAL_COLOR_BLACK, 1);
    draw_status_footer(canvas, margin, canvas->height - 44);
}

static display_rect_t clock_page_rect(const manual_canvas_t *canvas)
{
    const int height = canvas->width >= 600 ? 216 : 156;
    const int width = 4 * manual_canvas_digit_advance(height) + height / 3 - height / 14;
    return (display_rect_t){
        .x = (canvas->width - width) / 2,
        .y = (canvas->height - height - 80) / 2,
        .width = width,
        .height = height,
    };
}

static void draw_clock_page_time(const manual_canvas_t *canvas, const display_rect_t *rect,
                                 const struct tm *time, bool ready)
{
    const int height = rect->height;
    const int advance = manual_canvas_digit_advance(height);
    const int colon_width = height / 3;
    const int dot = height / 16;
    const int colon_x = rect->x + 2 * advance + (colon_width - dot - height / 14) / 2;
    manual_canvas_rect_fill(canvas, colon_x, rect->y + height / 3 - dot / 2,
                            dot, dot, MANUAL_COLOR_BLACK);
    manual_canvas_rect_fill(canvas, colon_x, rect->y + height * 2 / 3 - dot / 2,
                            dot, dot, MANUAL_COLOR_BLACK);
    if (ready) {
        char field[3];
        strftime(field, sizeof(field), "%H", time);
        manual_canvas_number(canvas, rect->x, rect->y, field, height, MANUAL_COLOR_BLACK);
        strftime(field, sizeof(field), "%M", time);
        manual_canvas_number(canvas, rect->x + 2 * advance + colon_width,
                             rect->y, field, height, MANUAL_COLOR_BLACK);
    } else {
        for (int i = 0; i < 4; ++i) {
            const int x = rect->x + i * advance + (i >= 2 ? colon_width : 0);
            manual_canvas_rect_fill(canvas, x + advance / 4, rect->y + height / 2 - dot / 2,
                                    advance / 2, dot, MANUAL_COLOR_BLACK);
        }
    }
}

static void draw_clock_page(const manual_canvas_t *canvas, const struct tm *time, bool ready)
{
    const display_rect_t rect = clock_page_rect(canvas);
    draw_clock_page_time(canvas, &rect, time, ready);
    const int y = rect.y + rect.height + 48;
    const int cjk_advance = MANUAL_CJK_WIDTH + 2;
    if (!ready) {
        manual_canvas_text_utf8(canvas, (canvas->width - 4 * cjk_advance) / 2, y,
                                "等待校时", MANUAL_COLOR_BLACK, 1);
        return;
    }

    char date[32], weekday[16];
    strftime(date, sizeof(date), "%Y年%m月%d日", time);
    snprintf(weekday, sizeof(weekday), "星期%s", WEEKDAYS_CN[weekday_index_monday_first(time)]);
    const int date_width = 8 * (MANUAL_ASCII_WIDTH + 2) + 3 * cjk_advance;
    const int gap = 40;
    const int x = (canvas->width - date_width - gap - 3 * cjk_advance) / 2;
    manual_canvas_text_utf8(canvas, x, y, date, MANUAL_COLOR_BLACK, 1);
    manual_canvas_rect_fill(canvas, x + date_width + gap / 2, y + 7, 1, 18, MANUAL_COLOR_BLACK);
    manual_canvas_text_utf8(canvas, x + date_width + gap, y, weekday, MANUAL_COLOR_BLACK, 1);
}

typedef struct {
    manual_canvas_t canvas;
    struct tm local;
    bool time_valid;
    size_t photo_length;
    uint8_t r39[16];
} ui_render_ctx_t;

static uint8_t s_r39_table[16] = {0,16,17,18,21,25,32,34,37,40,41,44,46,48,49,60};
static uint8_t s_r39_flags;

void ui_app_set_r39_table(const uint8_t table[16], uint8_t flags)
{
    for (unsigned i = 0; i < 16; ++i) s_r39_table[i] = table[i] & 63u;
    s_r39_flags = flags;
}

void ui_app_get_r39_table(uint8_t table[16], uint8_t *flags)
{
    memcpy(table, s_r39_table, sizeof(s_r39_table));
    if (flags) *flags = s_r39_flags;
}

/* Recipes referenced by the stored photo, as a 64-bit pass mask. */
static uint64_t r39_used_mask(const ui_render_ctx_t *uc)
{
    uint16_t used = 0;
    uint8_t buf[256];
    for (size_t off = 0; off < uc->photo_length && used != 0xffffu; off += sizeof(buf)) {
        size_t n = uc->photo_length - off;
        if (n > sizeof(buf)) n = sizeof(buf);
        if (photo_store_read(current.photo_slot, off, buf, n) != ESP_OK) return UINT64_MAX;
        for (size_t i = 0; i < n; ++i) used |= (uint16_t)((1u << (buf[i] >> 4)) | (1u << (buf[i] & 15u)));
    }
    uint64_t mask = 0;
    for (unsigned i = 0; i < 16; ++i) {
        if (used & (1u << i)) mask |= 1ull << uc->r39[i];
    }
    return mask;
}

/* Refresh worker holds the photo mutex until all R39 passes have completed. */
static esp_err_t draw_r39_strip(void *ctx, int y0, int recipe)
{
    static const uint8_t family_ink[] = {1,0,2,3};
    _Static_assert(EPD_STRIP_ROWS % 4 == 0, "R39 strips must start at a dot boundary");
    const ui_render_ctx_t *uc = ctx;
    const uint8_t *recipes = uc->r39;
    const int dot = uc->photo_length == PHOTO_STORE_R39_BYTES ? 1 : 4;
    const size_t stride = DISPLAY_EPD_WIDTH / (dot * 2);
    uint8_t indices[DISPLAY_EPD_WIDTH / 2];
    uint8_t wires[16];
    for (unsigned i = 0; i < 16; ++i) {
        wires[i] = recipe < 0 ? family_ink[recipes[i] / 16] : recipes[i] == recipe;
    }
    int rows = DISPLAY_EPD_HEIGHT - y0;
    if (rows > (int)EPD_STRIP_ROWS) rows = EPD_STRIP_ROWS;
    uint8_t *pixels = bsp_display_strip_pixels();
    for (int y = 0; y < rows; y += dot) {
        const size_t offset = (size_t)(y0 + y) / dot * stride;
        const esp_err_t err = photo_store_read(current.photo_slot, offset, indices, stride);
        if (err != ESP_OK) return err;
        uint8_t *row = pixels + (size_t)y * EPD_BYTES_PER_LINE;
        if (dot == 1) {
            for (int x = 0; x < EPD_BYTES_PER_LINE; ++x) {
                const uint8_t a = indices[2 * x], b = indices[2 * x + 1];
                row[x] = (wires[a >> 4] << 6) | (wires[a & 15] << 4) |
                         (wires[b >> 4] << 2) | wires[b & 15];
            }
        } else {
            for (int x = 0; x < EPD_BYTES_PER_LINE; ++x) {
                const uint8_t packed = indices[x / 2];
                row[x] = 0x55u * wires[x & 1 ? packed & 15 : packed >> 4];
            }
            for (int repeat = 1; repeat < dot; ++repeat) {
                memcpy(row + repeat * EPD_BYTES_PER_LINE, row, EPD_BYTES_PER_LINE);
            }
        }
    }
    return ESP_OK;
}

static esp_err_t draw_photo_page(ui_render_ctx_t *uc, int y0)
{
    if (uc->photo_length == PHOTO_STORE_BYTES) {
        const int remaining = DISPLAY_EPD_HEIGHT - y0;
        const int rows = remaining < EPD_STRIP_ROWS ? remaining : EPD_STRIP_ROWS;
        return photo_store_read(current.photo_slot, (size_t)y0 * EPD_BYTES_PER_LINE,
                                bsp_display_strip_pixels(), (size_t)rows * EPD_BYTES_PER_LINE);
    }
    if (uc->photo_length) return draw_r39_strip(uc, y0, -1);
    const manual_canvas_t *canvas = &uc->canvas;
    draw_frame(canvas, 12, 12, canvas->width - 24, canvas->height - 24,
               MANUAL_COLOR_BLACK);
    manual_canvas_text_utf8(canvas, 28, 38, "相框", MANUAL_COLOR_BLACK, 1);
    char label[24];
    snprintf(label, sizeof(label), "槽位 %u 空", current.photo_slot + 1u);
    manual_canvas_text_utf8(canvas, 28, 82, label, MANUAL_COLOR_RED, 1);
    manual_canvas_text_utf8(canvas, 28, 124, "上传 2bpp 图片", MANUAL_COLOR_BLACK, 1);
    return ESP_OK;
}

void ui_app_init(void)
{
    memset(&current, 0, sizeof(current));
    current.mode = UI_MODE_CALENDAR;
    clock_history_valid = false;
}

void ui_app_set_state(const ui_app_state_t *state)
{
    if (state) current = *state;
}

ui_mode_t ui_app_mode(void)
{
    return current.mode;
}

static display_rect_t calendar_clock_rect(const manual_canvas_t *canvas)
{
    return (display_rect_t){
        .x = canvas->width >= 600 ? 142 : 146,
        .y = 156,
        .width = 112,
        .height = 32,
    };
}

static void draw_clock_target(const manual_canvas_t *canvas,
                              const display_rect_t *rect,
                              int strip_y, const struct tm *time)
{
    bsp_display_strip_begin(strip_y);
    manual_canvas_t clipped = *canvas;
    manual_canvas_clip_rows(&clipped, strip_y, EPD_STRIP_ROWS);
    manual_canvas_clip_rect(&clipped, rect->x, rect->y, rect->width, rect->height);
    if (current.mode == UI_MODE_CLOCK) {
        draw_clock_page_time(&clipped, rect, time, true);
    } else {
        draw_clock(&clipped, rect->x, rect->y, time, current.clock_seconds, true);
    }
}

static esp_err_t clock_action_row(void *ctx, int native_y, uint8_t *actions)
{
    clock_row_context_t *clock = ctx;
    const int count = clock->native.width;
    const int strip_y = native_y / (int)EPD_STRIP_ROWS * (int)EPD_STRIP_ROWS;
    if (clock->cached_strip_y != strip_y) {
        draw_clock_target(clock->canvas, &clock->logical, strip_y, &clock_history);
        memcpy(clock_old_strip, bsp_display_strip_pixels(), sizeof(clock_old_strip));
        draw_clock_target(clock->canvas, &clock->logical, strip_y, &clock->next);
        clock->cached_strip_y = strip_y;
    }

    const size_t offset = (size_t)(native_y - strip_y) * EPD_BYTES_PER_LINE + clock->native.x / 4;
    const uint8_t *old_pixels = clock_old_strip + offset;
    const uint8_t *new_pixels = bsp_display_strip_pixels() + offset;
    for (int group = 0; group < count / 4; ++group) {
        if (old_pixels[group] == new_pixels[group]) {
            actions[group] = 0;
            continue;
        }
        uint8_t packed = 0;
        for (int pixel = 0; pixel < 4; ++pixel) {
            const int shift = 6 - 2 * pixel;
            const bool was_black = ((old_pixels[group] >> shift) & 3u) == MANUAL_COLOR_BLACK;
            const bool is_black = ((new_pixels[group] >> shift) & 3u) == MANUAL_COLOR_BLACK;
            const uint8_t action = was_black == is_black ? 0u : is_black ? 1u : 2u;
            packed |= (uint8_t)(action << shift);
        }
        actions[group] = packed;
    }
    return ESP_OK;
}

static esp_err_t refresh_clock_region(const manual_canvas_t *canvas, const struct tm *next)
{
    const display_rect_t logical = current.mode == UI_MODE_CLOCK
        ? clock_page_rect(canvas) : calendar_clock_rect(canvas);
    display_rect_t native;
    if (!display_rotation_map_rect(canvas->rotation, DISPLAY_EPD_WIDTH, DISPLAY_EPD_HEIGHT,
                                   &logical, &native)) return ESP_ERR_INVALID_ARG;
    const int32_t left = native.x & ~3;
    const int32_t right = (native.x + native.width + 3) & ~3;
    native.x = left;
    native.width = right - left;
    clock_row_context_t context = {
        .canvas = canvas, .logical = logical, .native = native, .next = *next,
        .cached_strip_y = -1,
    };
    return bsp_display_partial_bw(native.x, native.y, native.width, native.height,
                                  clock_action_row, &context);
}

static esp_err_t ui_draw_strip(void *ctx, int y0)
{
    ui_render_ctx_t *uc = ctx;
    manual_canvas_t *canvas = &uc->canvas;
    manual_canvas_clip_rows(canvas, y0, EPD_STRIP_ROWS);
    if (current.mode == UI_MODE_PHOTO) return draw_photo_page(uc, y0);
    if (current.mode == UI_MODE_STATUS) {
        draw_status_page(canvas);
    } else if (current.mode == UI_MODE_CLOCK) {
        draw_clock_page(canvas, &uc->local, uc->time_valid);
    } else {
        if (canvas->width >= 600) {
            draw_calendar_landscape(canvas, &uc->local, current.mode == UI_MODE_CALENDAR_PHOTO);
        } else {
            draw_calendar_portrait(canvas, &uc->local, current.mode == UI_MODE_CALENDAR_PHOTO);
        }
        if (current.mode == UI_MODE_CALENDAR_CLOCK) {
            draw_calendar_clock(canvas, &uc->local, uc->time_valid);
        }
    }
    return ESP_OK;
}

esp_err_t ui_app_render(bsp_display_cancel_fn cancel)
{
    clock_history_valid = false;
    ui_render_ctx_t uc = {0};
    const display_rotation_t rotation = (display_rotation_t)((current.rotation & 3u) * 90u);
    if (!manual_canvas_init(&uc.canvas, rotation)) return ESP_ERR_INVALID_ARG;
    if (current.mode == UI_MODE_PHOTO) {
        photo_store_info_t info = {0};
        esp_err_t err = photo_store_get(current.photo_slot, &info, NULL, 0, &uc.photo_length);
        if (err != ESP_ERR_NOT_FOUND && err != ESP_ERR_INVALID_SIZE) return err;
        if (uc.photo_length && uc.photo_length != PHOTO_STORE_BYTES &&
            uc.photo_length != PHOTO_STORE_R39_BYTES &&
            uc.photo_length != PHOTO_STORE_R39_LEGACY_BYTES) return ESP_ERR_INVALID_SIZE;
    }
    time_t timestamp = time(NULL);
    uc.time_valid = timestamp >= 1000000000 && localtime_r(&timestamp, &uc.local) != NULL;
    if (!uc.time_valid) use_build_date(&uc.local);
    const bool use_r39 = uc.photo_length && uc.photo_length != PHOTO_STORE_BYTES &&
                         current.experimental_color_gray && bsp_display_custom_supported();
    memcpy(uc.r39, s_r39_table, sizeof(uc.r39));
    if (use_r39) bsp_display_r39_set_recipe_mask((s_r39_flags & UI_R39_SKIP_EMPTY) ? r39_used_mask(&uc) : UINT64_MAX);
    esp_err_t err = use_r39 ? bsp_display_r39(draw_r39_strip, &uc, cancel)
                            : epd_display(ui_draw_strip, &uc);
    if (err == ESP_OK && uc.time_valid &&
        (current.mode == UI_MODE_CLOCK ||
         (current.mode == UI_MODE_CALENDAR_CLOCK && current.clock_enabled))) {
        clock_history = uc.local;
        clock_history_valid = true;
    }
    return err;
}

esp_err_t ui_app_refresh_clock(void)
{
    if (!clock_history_valid) return ESP_OK;
    const time_t timestamp = time(NULL);
    struct tm next;
    if (timestamp < 1000000000 || !localtime_r(&timestamp, &next)) return ESP_OK;
    if (clock_history.tm_year != next.tm_year || clock_history.tm_yday != next.tm_yday) {
        return ui_app_render(NULL);
    }
    const bool fast = current.mode == UI_MODE_CLOCK ? current.fast_clock_page : current.fast_calendar_clock;
    if (!fast || !bsp_display_custom_supported()) return ESP_OK;
    if (next.tm_min == clock_history.tm_min && next.tm_hour == clock_history.tm_hour &&
        (current.mode == UI_MODE_CLOCK || !current.clock_seconds ||
         next.tm_sec == clock_history.tm_sec)) return ESP_OK;
    manual_canvas_t canvas;
    if (!manual_canvas_init(&canvas, (display_rotation_t)((current.rotation & 3u) * 90u))) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t err = refresh_clock_region(&canvas, &next);
    if (err == ESP_OK) clock_history = next;
    else clock_history_valid = false; /* A full refresh must restore a known base. */
    return err;
}
