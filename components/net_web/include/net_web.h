#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    typedef enum
    {
        NET_WEB_DISPLAY_SLIDESHOW = 0,
        NET_WEB_DISPLAY_STATIC = 1,
    } net_web_display_mode_t;

    typedef void (*net_web_display_cb_t)(net_web_display_mode_t mode,
                                         const char *static_photo,
                                         void *user_ctx);

    typedef struct
    {
        const char *photo_dir;        /* e.g. "/sdcard/photos" */
        const char *ap_ssid;          /* e.g. "PhotoClock-C5" */
        const char *ap_pass;          /* >= 8 chars or "" for open AP */
        uint32_t default_interval_ms; /* e.g. 8000 */
        bool default_shuffle;
        void (*on_config_changed)(uint32_t interval_ms, bool shuffle, void *user_ctx);
        void (*on_photos_changed)(void *user_ctx);
        net_web_display_cb_t on_display_changed;
        void *user_ctx;
    } net_web_config_t;

    esp_err_t net_web_start(const net_web_config_t *cfg);
    void net_web_stop(void);
    bool net_web_is_sta_connected(void);

#ifdef __cplusplus
}
#endif