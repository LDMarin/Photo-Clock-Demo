#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "bsp_c5_lcd.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "ui_clock_hud.h"

#define HUD_W BSP_LCD_H_RES
#define HUD_H 36

static const char *TAG = "ui_clock_hud";

static uint16_t *s_band_buf = NULL;
static esp_lcd_panel_handle_t s_panel = NULL;
static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;

static bool s_sntp_started = false;
static bool s_time_synced = false;
static ui_clock_net_state_t s_net_state = UI_CLOCK_NET_OFFLINE;

static int s_last_min = -1;
static ui_clock_net_state_t s_last_state = UI_CLOCK_NET_OFFLINE;
static bool s_last_valid_time = false;

typedef struct
{
    char ch;
    uint8_t col[6];
} glyph5x7_t;

static const glyph5x7_t s_font5x7[] = {
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {'-', {0x08, 0x08, 0x08, 0x08, 0x08, 0x00}},
    {':', {0x00, 0x36, 0x36, 0x00, 0x00, 0x00}},
    {'0', {0x3E, 0x51, 0x49, 0x45, 0x3E, 0x00}},
    {'1', {0x00, 0x42, 0x7F, 0x40, 0x00, 0x00}},
    {'2', {0x42, 0x61, 0x51, 0x49, 0x46, 0x00}},
    {'3', {0x21, 0x41, 0x45, 0x4B, 0x31, 0x00}},
    {'4', {0x18, 0x14, 0x12, 0x7F, 0x10, 0x00}},
    {'5', {0x27, 0x45, 0x45, 0x45, 0x39, 0x00}},
    {'6', {0x3C, 0x4A, 0x49, 0x49, 0x30, 0x00}},
    {'7', {0x01, 0x71, 0x09, 0x05, 0x03, 0x00}},
    {'8', {0x36, 0x49, 0x49, 0x49, 0x36, 0x00}},
    {'9', {0x06, 0x49, 0x49, 0x29, 0x1E, 0x00}},
    {'A', {0x7E, 0x11, 0x11, 0x11, 0x7E, 0x00}},
    {'D', {0x7F, 0x41, 0x41, 0x22, 0x1C, 0x00}},
    {'E', {0x7F, 0x49, 0x49, 0x49, 0x41, 0x00}},
    {'F', {0x7F, 0x09, 0x09, 0x09, 0x01, 0x00}},
    {'G', {0x3E, 0x41, 0x49, 0x49, 0x7A, 0x00}},
    {'J', {0x20, 0x40, 0x41, 0x3F, 0x01, 0x00}},
    {'L', {0x7F, 0x40, 0x40, 0x40, 0x40, 0x00}},
    {'M', {0x7F, 0x02, 0x0C, 0x02, 0x7F, 0x00}},
    {'N', {0x7F, 0x04, 0x08, 0x10, 0x7F, 0x00}},
    {'O', {0x3E, 0x41, 0x41, 0x41, 0x3E, 0x00}},
    {'P', {0x7F, 0x09, 0x09, 0x09, 0x06, 0x00}},
    {'R', {0x7F, 0x09, 0x19, 0x29, 0x46, 0x00}},
    {'S', {0x46, 0x49, 0x49, 0x49, 0x31, 0x00}},
    {'T', {0x01, 0x01, 0x7F, 0x01, 0x01, 0x00}},
    {'U', {0x3F, 0x40, 0x40, 0x40, 0x3F, 0x00}},
    {'a', {0x20, 0x54, 0x54, 0x54, 0x78, 0x00}},
    {'b', {0x7F, 0x48, 0x44, 0x44, 0x38, 0x00}},
    {'c', {0x38, 0x44, 0x44, 0x44, 0x20, 0x00}},
    {'e', {0x38, 0x54, 0x54, 0x54, 0x18, 0x00}},
    {'g', {0x18, 0xA4, 0xA4, 0xA4, 0x7C, 0x00}},
    {'l', {0x00, 0x41, 0x7F, 0x40, 0x00, 0x00}},
    {'n', {0x7C, 0x08, 0x04, 0x04, 0x78, 0x00}},
    {'o', {0x38, 0x44, 0x44, 0x44, 0x38, 0x00}},
    {'p', {0xFC, 0x24, 0x24, 0x24, 0x18, 0x00}},
    {'r', {0x7C, 0x08, 0x04, 0x04, 0x08, 0x00}},
    {'t', {0x04, 0x3F, 0x44, 0x40, 0x20, 0x00}},
    {'u', {0x3C, 0x40, 0x40, 0x20, 0x7C, 0x00}},
    {'v', {0x1C, 0x20, 0x40, 0x20, 0x1C, 0x00}},
};

static uint16_t rgb565_swap(uint8_t r, uint8_t g, uint8_t b)
{
    uint16_t c = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
    /* ST7789 SPI panel writes are typically big-endian; swap if your BSP expects LE. */
    return (uint16_t)((c >> 8) | (c << 8));
}

static void fill_rect(int x, int y, int w, int h, uint16_t color)
{
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w;
    int y1 = y + h;
    if (x1 > HUD_W)
        x1 = HUD_W;
    if (y1 > HUD_H)
        y1 = HUD_H;
    for (int yy = y0; yy < y1; yy++)
    {
        uint16_t *row = &s_band_buf[yy * HUD_W];
        for (int xx = x0; xx < x1; xx++)
        {
            row[xx] = color;
        }
    }
}

static const uint8_t *find_glyph(char ch)
{
    for (size_t i = 0; i < sizeof(s_font5x7) / sizeof(s_font5x7[0]); i++)
    {
        if (s_font5x7[i].ch == ch)
        {
            return s_font5x7[i].col;
        }
    }
    return s_font5x7[0].col;
}

static void draw_text5x7(int x, int y, int scale, const char *txt, uint16_t fg)
{
    int cursor_x = x;
    for (size_t i = 0; txt[i] != '\0'; i++)
    {
        const uint8_t *col = find_glyph(txt[i]);
        for (int gx = 0; gx < 5; gx++)
        {
            uint8_t bits = col[gx];
            for (int gy = 0; gy < 7; gy++)
            {
                if (bits & (1u << gy))
                {
                    fill_rect(cursor_x + gx * scale, y + gy * scale, scale, scale, fg);
                }
            }
        }
        cursor_x += 6 * scale;
    }
}

static void draw_dot(int cx, int cy, int radius, uint16_t color)
{
    int r2 = radius * radius;
    for (int dy = -radius; dy <= radius; dy++)
    {
        int py = cy + dy;
        if (py < 0 || py >= HUD_H)
            continue;
        for (int dx = -radius; dx <= radius; dx++)
        {
            int px = cx + dx;
            if (px < 0 || px >= HUD_W)
                continue;
            if (dx * dx + dy * dy <= r2)
            {
                s_band_buf[py * HUD_W + px] = color;
            }
        }
    }
}

static void read_state_snapshot(ui_clock_net_state_t *out_state, bool *out_started, esp_lcd_panel_handle_t *out_panel)
{
    portENTER_CRITICAL(&s_state_lock);
    *out_state = s_net_state;
    *out_started = s_sntp_started;
    if (out_panel)
    {
        *out_panel = s_panel;
    }
    portEXIT_CRITICAL(&s_state_lock);
}

static void time_sync_cb(struct timeval *tv)
{
    (void)tv;
    portENTER_CRITICAL(&s_state_lock);
    s_time_synced = true;
    if (s_net_state != UI_CLOCK_NET_OFFLINE)
    {
        s_net_state = UI_CLOCK_NET_SYNCED;
    }
    portEXIT_CRITICAL(&s_state_lock);
    ESP_LOGI(TAG, "SNTP time synchronized");
}

static esp_err_t render_and_blit_locked(void)
{
    ui_clock_net_state_t net_state;
    bool unused_started;
    esp_lcd_panel_handle_t panel = NULL;
    read_state_snapshot(&net_state, &unused_started, &panel);

    if (!s_band_buf || !panel)
    {
        return ESP_ERR_INVALID_STATE;
    }

    time_t now = time(NULL);
    struct tm tm_local = {0};
    localtime_r(&now, &tm_local);

    bool valid_time = (tm_local.tm_year >= (2025 - 1900));
    char hhmm[8] = "--:--";
    char date_str[12] = "--- --";
    if (valid_time)
    {
        strftime(hhmm, sizeof(hhmm), "%H:%M", &tm_local);
        strftime(date_str, sizeof(date_str), "%b %d", &tm_local);
    }

    uint16_t bg = rgb565_swap(12, 18, 28);
    uint16_t border = rgb565_swap(65, 95, 135);
    uint16_t pill_bg = rgb565_swap(28, 42, 64);
    uint16_t fg_time = rgb565_swap(230, 237, 243);
    uint16_t fg_date = rgb565_swap(201, 209, 217);

    uint16_t dot_color = rgb565_swap(139, 148, 158); /* offline gray */
    if (net_state == UI_CLOCK_NET_SYNCED)
    {
        dot_color = rgb565_swap(63, 185, 80); /* green */
    }
    else if (net_state == UI_CLOCK_NET_SYNCING)
    {
        dot_color = rgb565_swap(210, 153, 34); /* amber */
    }

    fill_rect(0, 0, HUD_W, HUD_H - 2, bg);
    fill_rect(0, HUD_H - 2, HUD_W, 2, border);

    /* HH:MM on the left (scale 2 -> 5*12 - 2 = 58px wide, 14px tall) */
    draw_text5x7(8, 10, 2, hhmm, fg_time);

    /* Compact MMM DD pill */
    fill_rect(86, 7, 64, 21, pill_bg);
    draw_text5x7(91, 14, 1, date_str, fg_date);

    /* Status dot pinned to top-right */
    draw_dot(HUD_W - 11, HUD_H / 2 - 1, 4, dot_color);

    (void)bsp_lcd_wait_trans_done(pdMS_TO_TICKS(250));
    esp_err_t err = esp_lcd_panel_draw_bitmap(panel, 0, 0, HUD_W, HUD_H, s_band_buf);
    if (err == ESP_OK)
    {
        err = bsp_lcd_wait_trans_done(pdMS_TO_TICKS(250));
        s_last_min = valid_time ? tm_local.tm_min : -1;
        s_last_state = net_state;
        s_last_valid_time = valid_time;
    }
    return err;
}

void ui_clock_hud_set_panel(esp_lcd_panel_handle_t panel)
{
    portENTER_CRITICAL(&s_state_lock);
    s_panel = panel;
    portEXIT_CRITICAL(&s_state_lock);
}

esp_err_t ui_clock_hud_init(void)
{
    setenv("TZ", "CST6", 1);
    tzset();

    if (!s_band_buf)
    {
        s_band_buf = heap_caps_aligned_calloc(
            64,
            1,
            HUD_W * HUD_H * sizeof(uint16_t),
            MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        ESP_RETURN_ON_FALSE(s_band_buf != NULL, ESP_ERR_NO_MEM, TAG, "No RAM for clock HUD");
    }

    if (!bsp_spi_lock(pdMS_TO_TICKS(2000)))
    {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = render_and_blit_locked();
    bsp_spi_unlock();
    return err;
}

void ui_clock_hud_start_sntp_if_needed(void)
{
    bool already_started = false;
    portENTER_CRITICAL(&s_state_lock);
    already_started = s_sntp_started;
    portEXIT_CRITICAL(&s_state_lock);

    if (already_started)
    {
        return;
    }

#if defined(CONFIG_LWIP_SNTP_MAX_SERVERS) && (CONFIG_LWIP_SNTP_MAX_SERVERS >= 2)
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        2,
        ESP_SNTP_SERVER_LIST("pool.ntp.org", "time.google.com"));
#else
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
#endif
    cfg.sync_cb = time_sync_cb;

    if (esp_netif_sntp_init(&cfg) == ESP_OK)
    {
        portENTER_CRITICAL(&s_state_lock);
        s_sntp_started = true;
        if (s_net_state == UI_CLOCK_NET_OFFLINE)
        {
            s_net_state = UI_CLOCK_NET_SYNCING;
        }
        portEXIT_CRITICAL(&s_state_lock);
    }
}

void ui_clock_hud_set_net_state(ui_clock_net_state_t state)
{
    portENTER_CRITICAL(&s_state_lock);
    if (state == UI_CLOCK_NET_OFFLINE)
    {
        s_time_synced = false;
        s_net_state = UI_CLOCK_NET_OFFLINE;
    }
    else
    {
        s_net_state = s_time_synced ? UI_CLOCK_NET_SYNCED : UI_CLOCK_NET_SYNCING;
    }
    portEXIT_CRITICAL(&s_state_lock);
}

void ui_clock_hud_tick(void)
{
    if (!s_band_buf)
    {
        return;
    }

    ui_clock_net_state_t net_state;
    bool unused_started;
    esp_lcd_panel_handle_t panel = NULL;
    read_state_snapshot(&net_state, &unused_started, &panel);
    if (!panel)
    {
        return;
    }

    time_t now = time(NULL);
    struct tm tm_local = {0};
    localtime_r(&now, &tm_local);
    bool valid_time = (tm_local.tm_year >= (2025 - 1900));
    int cur_min = valid_time ? tm_local.tm_min : -1;

    if (cur_min != s_last_min || net_state != s_last_state || valid_time != s_last_valid_time)
    {
        if (!bsp_spi_lock(pdMS_TO_TICKS(1000)))
        {
            return;
        }
        render_and_blit_locked();
        bsp_spi_unlock();
    }
}

void ui_clock_hud_raise_or_redraw(void)
{
    if (!s_band_buf)
    {
        return;
    }
    if (!bsp_spi_lock(pdMS_TO_TICKS(1000)))
    {
        return;
    }
    render_and_blit_locked();
    bsp_spi_unlock();
}