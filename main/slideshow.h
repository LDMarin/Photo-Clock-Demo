#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_lcd_panel_ops.h"
#include "net_web.h"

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
        net_web_display_mode_t display_mode;
        char static_photo[96];
        SemaphoreHandle_t lock;
        bool reload_requested;
    } slideshow_ctx_t;

    void slideshow_task(void *arg);
    void slideshow_request_reload(slideshow_ctx_t *ctx, uint32_t interval_ms, bool shuffle);
    void slideshow_set_display_mode(slideshow_ctx_t *ctx,
                                    net_web_display_mode_t mode,
                                    const char *static_photo);

#ifdef __cplusplus
}
#endif