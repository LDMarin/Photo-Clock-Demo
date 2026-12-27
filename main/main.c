#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "bsp_c5_lcd.h"
#include "net_web.h"
#include "slideshow.h"
#include "ui_clock_hud.h"

static const char *TAG = "app_main";

static slideshow_ctx_t s_slideshow_ctx = {
    .root_dir = "/sdcard/photos",
    .interval_ms = 8000,
    .shuffle = true,
    .display_mode = NET_WEB_DISPLAY_SLIDESHOW,
};

static void on_display_changed_cb(net_web_display_mode_t mode,
                                  const char *static_photo,
                                  void *user_ctx)
{
    slideshow_ctx_t *ctx = (slideshow_ctx_t *)user_ctx;
    if (!ctx || !ctx->lock)
    {
        return;
    }
    slideshow_set_display_mode(ctx, mode, static_photo);
}

static void on_photos_changed_cb(void *user_ctx)
{
    slideshow_ctx_t *ctx = (slideshow_ctx_t *)user_ctx;
    if (!ctx || !ctx->lock)
    {
        return;
    }

    uint32_t interval_ms = 8000;
    bool shuffle = true;
    if (xSemaphoreTake(ctx->lock, pdMS_TO_TICKS(200)) == pdTRUE)
    {
        interval_ms = ctx->interval_ms;
        shuffle = ctx->shuffle;
        xSemaphoreGive(ctx->lock);
    }
    slideshow_request_reload(ctx, interval_ms, shuffle);
}

static void on_config_changed_cb(uint32_t interval_ms, bool shuffle, void *user_ctx)
{
    slideshow_ctx_t *ctx = (slideshow_ctx_t *)user_ctx;
    if (!ctx)
    {
        return;
    }
    slideshow_request_reload(ctx, interval_ms, shuffle);
}

void app_main(void)
{
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }
    else
    {
        ESP_ERROR_CHECK(nvs_err);
    }

    bsp_handles_t handles = {0};
    ESP_ERROR_CHECK(bsp_c5_lcd_init(&handles));

    ui_clock_hud_set_panel(handles.panel);
    ESP_ERROR_CHECK(ui_clock_hud_init());

    if (!handles.sd_mounted)
    {
        ESP_LOGW(TAG, "SD card not mounted; starting web UI only");
    }
    else
    {
        s_slideshow_ctx.panel = handles.panel;
        s_slideshow_ctx.lock = xSemaphoreCreateMutex();
        configASSERT(s_slideshow_ctx.lock != NULL);

        BaseType_t ok = xTaskCreate(slideshow_task,
                                    "slideshow_task",
                                    8192,
                                    &s_slideshow_ctx,
                                    5,
                                    NULL);
        configASSERT(ok == pdPASS);
    }

    net_web_config_t web_cfg = {
        .photo_dir = "/sdcard/photos",
        .ap_ssid = "PhotoClock-C5",
        .ap_pass = "12345678",
        .default_interval_ms = s_slideshow_ctx.interval_ms,
        .default_shuffle = s_slideshow_ctx.shuffle,
        .on_config_changed = on_config_changed_cb,
        .on_photos_changed = on_photos_changed_cb,
        .on_display_changed = handles.sd_mounted ? on_display_changed_cb : NULL,
        .user_ctx = handles.sd_mounted ? &s_slideshow_ctx : NULL,
    };

    ESP_ERROR_CHECK(net_web_start(&web_cfg));
    ESP_LOGI(TAG, "net_web started with slideshow reload hook");
}