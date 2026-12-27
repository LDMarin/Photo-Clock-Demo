#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_random.h"
#include "bsp_c5_lcd.h"
#include "media_store.h"
#include "slideshow.h"
#include "ui_clock_hud.h"

static const char *TAG = "slideshow";

#define HUD_RESERVE_H 36

static esp_err_t lcd_strip_cb(int x,
                              int y,
                              int width,
                              int height,
                              const uint16_t *pixels,
                              void *user_ctx)
{
    esp_lcd_panel_handle_t panel = (esp_lcd_panel_handle_t)user_ctx;
    if (!panel || !pixels || width <= 0 || height <= 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    int y_draw = y;
    int h_draw = height;
    const uint16_t *px_draw = pixels;

    if (y_draw < HUD_RESERVE_H)
    {
        int skip_rows = HUD_RESERVE_H - y_draw;
        if (skip_rows >= h_draw)
        {
            /* Entire strip sits inside the clock HUD band; leave it untouched. */
            return ESP_OK;
        }
        px_draw += (size_t)skip_rows * (size_t)width;
        y_draw = HUD_RESERVE_H;
        h_draw -= skip_rows;
    }

    if (!bsp_spi_lock(pdMS_TO_TICKS(2000)))
    {
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t err = esp_lcd_panel_draw_bitmap(panel, x, y_draw, x + width, y_draw + h_draw, px_draw);
    if (err == ESP_OK)
    {
        err = bsp_lcd_wait_trans_done(pdMS_TO_TICKS(1000));
    }

    bsp_spi_unlock();
    return err;
}

static void clear_body_black(esp_lcd_panel_handle_t panel)
{
    const int strip_h = 16;
    const size_t pixels = (size_t)BSP_LCD_H_RES * (size_t)strip_h;
    uint16_t *buf = heap_caps_calloc(pixels, sizeof(uint16_t),
                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!buf)
    {
        ESP_LOGW(TAG, "clear_body_black: DMA alloc failed");
        return;
    }

    ESP_LOGI(TAG, "Clearing body y=%d..%d to black", HUD_RESERVE_H, BSP_LCD_V_RES);
    for (int y = HUD_RESERVE_H; y < BSP_LCD_V_RES; y += strip_h)
    {
        int h = (y + strip_h > BSP_LCD_V_RES) ? (BSP_LCD_V_RES - y) : strip_h;
        esp_err_t err = lcd_strip_cb(0, y, BSP_LCD_H_RES, h, buf, panel);
        if (err != ESP_OK)
        {
            ESP_LOGW(TAG, "clear_body_black strip y=%d failed: %s", y, esp_err_to_name(err));
            break;
        }
    }

    heap_caps_free(buf);
}

static bool display_jpeg_path(esp_lcd_panel_handle_t panel, const char *path)
{
    size_t heap_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    media_image_info_t info = {0};
    esp_err_t probe_err = media_store_probe_jpeg(path, &info);
    if (probe_err != ESP_OK)
    {
        ESP_LOGW(TAG, "Skip %s: probe failed (%s)", path, esp_err_to_name(probe_err));
        return false;
    }
    if (info.width != BSP_LCD_H_RES || info.height != BSP_LCD_V_RES)
    {
        ESP_LOGW(TAG, "Skip %s: expected %dx%d portrait, got %dx%d",
                 path, BSP_LCD_H_RES, BSP_LCD_V_RES, info.width, info.height);
        return false;
    }

    esp_err_t dec_err = media_store_decode_jpeg_strips(path,
                                                       BSP_LCD_H_RES, /* 172 */
                                                       BSP_LCD_V_RES, /* 320 */
                                                       16,
                                                       true,
                                                       lcd_strip_cb,
                                                       panel);
    size_t heap_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (dec_err != ESP_OK)
    {
        ESP_LOGW(TAG, "Skip %s: %s", path, esp_err_to_name(dec_err));
        return false;
    }

    ESP_LOGI(TAG, "Displayed %s (heap %u -> %u)",
             path, (unsigned)heap_before, (unsigned)heap_after);
    return true;
}

static void build_order(size_t count, bool shuffle, size_t *order, size_t *pos)
{
    for (size_t i = 0; i < count; i++)
    {
        order[i] = i;
    }
    if (shuffle && count > 1)
    {
        for (size_t i = count - 1; i > 0; i--)
        {
            size_t j = esp_random() % (i + 1);
            size_t tmp = order[i];
            order[i] = order[j];
            order[j] = tmp;
        }
    }
    *pos = 0;
}

void slideshow_request_reload(slideshow_ctx_t *ctx, uint32_t interval_ms, bool shuffle)
{
    if (!ctx || !ctx->lock)
    {
        return;
    }
    if (xSemaphoreTake(ctx->lock, pdMS_TO_TICKS(500)) == pdTRUE)
    {
        if (interval_ms >= 1000)
        {
            ctx->interval_ms = interval_ms;
        }
        ctx->shuffle = shuffle;
        ctx->reload_requested = true;
        xSemaphoreGive(ctx->lock);
    }
}

void slideshow_set_display_mode(slideshow_ctx_t *ctx,
                                net_web_display_mode_t mode,
                                const char *static_photo)
{
    if (!ctx || !ctx->lock)
    {
        return;
    }
    if (xSemaphoreTake(ctx->lock, pdMS_TO_TICKS(500)) == pdTRUE)
    {
        ctx->display_mode = mode;
        if (static_photo)
        {
            snprintf(ctx->static_photo, sizeof(ctx->static_photo), "%s", static_photo);
        }
        else
        {
            ctx->static_photo[0] = '\0';
        }
        ctx->reload_requested = true;
        xSemaphoreGive(ctx->lock);
    }
}

void slideshow_task(void *arg)
{
    slideshow_ctx_t *ctx = (slideshow_ctx_t *)arg;
    media_playlist_t playlist = {0};
    size_t *order = NULL;
    size_t order_cap = 0;
    size_t pos = 0;
    bool prev_shuffle = false;
    bool cleared_empty = false;
    net_web_display_mode_t prev_mode = NET_WEB_DISPLAY_SLIDESHOW;
    char prev_static_photo[96] = {0};

    while (true)
    {
        uint32_t interval_ms = 10000;
        bool shuffle = false;
        bool reload = false;
        net_web_display_mode_t display_mode = NET_WEB_DISPLAY_SLIDESHOW;
        char static_photo[96] = {0};

        if (xSemaphoreTake(ctx->lock, pdMS_TO_TICKS(200)) == pdTRUE)
        {
            interval_ms = ctx->interval_ms;
            shuffle = ctx->shuffle;
            display_mode = ctx->display_mode;
            snprintf(static_photo, sizeof(static_photo), "%s", ctx->static_photo);
            reload = ctx->reload_requested;
            ctx->reload_requested = false;
            xSemaphoreGive(ctx->lock);
        }

        bool display_changed = (display_mode != prev_mode) ||
                               (strcmp(static_photo, prev_static_photo) != 0);
        if (display_changed)
        {
            cleared_empty = false;
            prev_mode = display_mode;
            snprintf(prev_static_photo, sizeof(prev_static_photo), "%s", static_photo);
        }

        if (playlist.count == 0 || reload)
        {
            media_store_free_playlist(&playlist);
            memset(&playlist, 0, sizeof(playlist));

            esp_err_t scan_err = media_store_scan(ctx->root_dir, 64, &playlist);
            if (scan_err != ESP_OK || playlist.count == 0)
            {
                ESP_LOGW(TAG, "No JPEGs in %s (%s); retrying",
                         ctx->root_dir, esp_err_to_name(scan_err));
                if (!cleared_empty)
                {
                    clear_body_black(ctx->panel);
                    cleared_empty = true;
                }
                ui_clock_hud_tick();
                vTaskDelay(pdMS_TO_TICKS(3000));
                continue;
            }
            cleared_empty = false;

            if (playlist.count > order_cap)
            {
                size_t *new_order = realloc(order, playlist.count * sizeof(size_t));
                if (!new_order)
                {
                    ESP_LOGE(TAG, "Failed to allocate shuffle order");
                    vTaskDelay(pdMS_TO_TICKS(2000));
                    continue;
                }
                order = new_order;
                order_cap = playlist.count;
            }

            build_order(playlist.count, shuffle, order, &pos);
            prev_shuffle = shuffle;
            ESP_LOGI(TAG, "Playlist ready: %u photos (shuffle=%d, interval=%u ms)",
                     (unsigned)playlist.count, shuffle, (unsigned)interval_ms);
        }
        else if (shuffle != prev_shuffle)
        {
            build_order(playlist.count, shuffle, order, &pos);
            prev_shuffle = shuffle;
        }

        bool displayed = false;
        if (display_mode == NET_WEB_DISPLAY_STATIC)
        {
            if (static_photo[0] != '\0')
            {
                char static_path[256] = {0};
                snprintf(static_path, sizeof(static_path), "%s/%s", ctx->root_dir, static_photo);
                displayed = display_jpeg_path(ctx->panel, static_path);
            }

            if (!displayed && !cleared_empty)
            {
                clear_body_black(ctx->panel);
                cleared_empty = true;
            }
            else if (displayed)
            {
                cleared_empty = false;
            }
        }
        else
        {
            size_t idx = order[pos];
            const char *path = playlist.paths[idx];
            displayed = display_jpeg_path(ctx->panel, path);

            pos = (pos + 1) % playlist.count;
            if (pos == 0 && shuffle && playlist.count > 1)
            {
                build_order(playlist.count, true, order, &pos);
            }
        }

        if (!displayed)
        {
            if (display_mode == NET_WEB_DISPLAY_STATIC)
            {
                ui_clock_hud_tick();
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
            else
            {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
            continue;
        }

        /* Sleep in small chunks so reload/interval/mode changes respond quickly */
        uint32_t elapsed = 0;
        while (elapsed < interval_ms)
        {
            uint32_t step = (interval_ms - elapsed > 250) ? 250 : (interval_ms - elapsed);
            vTaskDelay(pdMS_TO_TICKS(step));
            ui_clock_hud_tick();

            bool pending_reload = false;
            if (xSemaphoreTake(ctx->lock, pdMS_TO_TICKS(50)) == pdTRUE)
            {
                pending_reload = ctx->reload_requested;
                xSemaphoreGive(ctx->lock);
            }
            if (pending_reload)
            {
                break;
            }
            elapsed += step;
        }
    }
}