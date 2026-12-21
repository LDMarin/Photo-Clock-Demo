#include "bsp_c5_lcd.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "media_store.h"

static const char *TAG = "APP";

static esp_err_t lcd_strip_cb(int x,
                              int y,
                              int width,
                              int height,
                              const uint16_t *pixels,
                              void *user_ctx)
{
    esp_lcd_panel_handle_t panel = (esp_lcd_panel_handle_t)user_ctx;
    if (!panel || !pixels)
    {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bsp_spi_lock(pdMS_TO_TICKS(2000)))
    {
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t err = esp_lcd_panel_draw_bitmap(panel, x, y, x + width, y + height, pixels);
    if (err == ESP_OK)
    {
        err = bsp_lcd_wait_trans_done(pdMS_TO_TICKS(1000));
    }

    bsp_spi_unlock();
    return err;
}

void app_main(void)
{
    bsp_handles_t handles = {0};
    ESP_ERROR_CHECK(bsp_c5_lcd_init(&handles));

    if (!handles.sd_mounted || !handles.panel)
    {
        ESP_LOGW(TAG, "SD or panel not ready; skipping test_01.jpg decode");
        return;
    }

    media_playlist_t playlist = {0};
    esp_err_t err = media_store_scan("/sdcard/photos", 64, &playlist);
    if (err != ESP_OK || playlist.count == 0)
    {
        ESP_LOGW(TAG, "No JPEGs found in /sdcard/photos (%s)", esp_err_to_name(err));
        media_store_free_playlist(&playlist);
        return;
    }

    const char *first_photo = playlist.paths[0];
    media_image_info_t info = {0};
    if (media_store_probe_jpeg(first_photo, &info) == ESP_OK)
    {
        ESP_LOGI(TAG, "Probed %s: %dx%d", first_photo, info.width, info.height);
    }

    size_t free_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);

    err = media_store_decode_jpeg_strips(first_photo,
                                         BSP_LCD_H_RES, /* 172 */
                                         BSP_LCD_V_RES, /* 320 */
                                         16,
                                         true, /* RISC-V SPI RGB565 wire byte-swap */
                                         lcd_strip_cb,
                                         handles.panel);

    size_t free_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    ESP_LOGI(TAG, "Decode %s: %s (heap internal: %u -> %u bytes)",
             first_photo,
             esp_err_to_name(err),
             (unsigned)free_before,
             (unsigned)free_after);

    media_store_free_playlist(&playlist);
}