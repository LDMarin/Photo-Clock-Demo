#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_log.h"
#include "bsp_c5_lcd.h"
#include "slideshow.h"

static const char *TAG = "app_main";

static slideshow_ctx_t s_slideshow_ctx = {
    .root_dir = "/sdcard/photos",
    .interval_ms = 8000,
    .shuffle = true,
};

void app_main(void)
{
    bsp_handles_t handles = {0};
    ESP_ERROR_CHECK(bsp_c5_lcd_init(&handles));

    if (!handles.sd_mounted)
    {
        ESP_LOGW(TAG, "SD card not mounted; slideshow waiting");
        return;
    }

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