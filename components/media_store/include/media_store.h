#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    typedef struct
    {
        char **paths;
        size_t count;
        size_t capacity;
        size_t current_index;
    } media_playlist_t;

    typedef struct
    {
        int width;
        int height;
        bool is_wire_rgb565; /* true if bytes are already swapped for SPI RGB565 */
    } media_image_info_t;

    /**
     * Callback invoked once per decoded horizontal strip (y .. y + height - 1).
     * pixels points to (width * height) uint16_t RGB565 values.
     */
    typedef esp_err_t (*media_strip_cb_t)(int x,
                                          int y,
                                          int width,
                                          int height,
                                          const uint16_t *pixels,
                                          void *user_ctx);

    /**
     * Scan root_dir (e.g. "/sdcard" or "/sdcard/photos") for .jpg/.jpeg files.
     * Skips hidden/AppleDouble files ("._*").
     */
    esp_err_t media_store_scan(const char *root_dir,
                               size_t max_items,
                               media_playlist_t *out_playlist);

    void media_store_free_playlist(media_playlist_t *playlist);

    /**
     * Advance or retreat the active index (supports shuffle/wrap).
     */
    const char *media_store_next(media_playlist_t *playlist, bool shuffle);
    const char *media_store_prev(media_playlist_t *playlist);

    /**
     * Probe JPEG dimensions without allocating a full-frame buffer.
     */
    esp_err_t media_store_probe_jpeg(const char *path, media_image_info_t *out_info);

    /**
     * Stream-decode a JPEG from SD into strip_h-tall RGB565 strips (172 px wide),
     * fitting/scaling or cropping to target_w x target_h (172 x 320).
     */
    esp_err_t media_store_decode_jpeg_strips(const char *path,
                                             int target_w,
                                             int target_h,
                                             int strip_h,
                                             bool swap_bytes_for_spi,
                                             media_strip_cb_t on_strip,
                                             void *user_ctx);

#ifdef __cplusplus
}
#endif