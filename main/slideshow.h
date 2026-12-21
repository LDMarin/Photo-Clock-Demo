#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C"
{
#endif

    typedef struct
    {
        esp_lcd_panel_handle_t panel;
        const char *root_dir;
        uint32_t interval_ms;
        bool shuffle;
        SemaphoreHandle_t lock;
        bool reload_requested;
    } slideshow_ctx_t;

    void slideshow_task(void *arg);
    void slideshow_request_reload(slideshow_ctx_t *ctx, uint32_t interval_ms, bool shuffle);

#ifdef __cplusplus
}
#endif