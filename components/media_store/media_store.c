#include "media_store.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "bsp_c5_lcd.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "jpeg_decoder.h" /* espressif/esp_jpeg */

#define MEDIA_STORE_MAX_JPEG_BYTES (180 * 1024)

static const char *TAG = "media_store";

/* Persistent internal RGB565 decode buffer to avoid per-frame heap fragmentation */
static uint8_t *s_rgb_buf = NULL;
static size_t s_rgb_cap = 0;

static bool has_jpeg_ext(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot)
    {
        return false;
    }
    return (strcasecmp(dot, ".jpg") == 0) || (strcasecmp(dot, ".jpeg") == 0);
}

static int cmp_str_ptr(const void *a, const void *b)
{
    const char *const *sa = (const char *const *)a;
    const char *const *sb = (const char *const *)b;
    return strcmp(*sa, *sb);
}

void media_store_release_decode_buffer(void)
{
    if (s_rgb_buf)
    {
        heap_caps_free(s_rgb_buf);
        s_rgb_buf = NULL;
    }
    s_rgb_cap = 0;
}

esp_err_t media_store_scan(const char *root_dir,
                           size_t max_items,
                           media_playlist_t *out_playlist)
{
    ESP_RETURN_ON_FALSE(root_dir && out_playlist && max_items > 0, ESP_ERR_INVALID_ARG, TAG, "bad args");
    media_store_free_playlist(out_playlist);

    if (!bsp_spi_lock(pdMS_TO_TICKS(2000)))
    {
        return ESP_ERR_TIMEOUT;
    }

    DIR *dir = opendir(root_dir);
    if (!dir)
    {
        bsp_spi_unlock();
        ESP_LOGW(TAG, "Failed to open %s", root_dir);
        return ESP_ERR_NOT_FOUND;
    }

    char **list = calloc(max_items, sizeof(char *));
    if (!list)
    {
        closedir(dir);
        bsp_spi_unlock();
        return ESP_ERR_NO_MEM;
    }

    size_t count = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && count < max_items)
    {
        if (ent->d_name[0] == '.' || strncmp(ent->d_name, "._", 2) == 0)
        {
            continue;
        }
        if (!has_jpeg_ext(ent->d_name))
        {
            continue;
        }

        size_t len = strlen(root_dir) + 1 + strlen(ent->d_name) + 1;
        char *full_path = heap_caps_malloc(len, MALLOC_CAP_DEFAULT);
        if (!full_path)
        {
            break;
        }
        snprintf(full_path, len, "%s/%s", root_dir, ent->d_name);
        list[count++] = full_path;
    }

    closedir(dir);
    bsp_spi_unlock();

    if (count > 1)
    {
        qsort(list, count, sizeof(char *), cmp_str_ptr);
    }

    out_playlist->paths = list;
    out_playlist->count = count;
    out_playlist->capacity = max_items;
    out_playlist->current_index = 0;

    ESP_LOGI(TAG, "Indexed %u JPEG(s) in %s", (unsigned)count, root_dir);
    return ESP_OK;
}

void media_store_free_playlist(media_playlist_t *playlist)
{
    if (!playlist)
    {
        return;
    }
    if (playlist->paths)
    {
        for (size_t i = 0; i < playlist->count; i++)
        {
            free(playlist->paths[i]);
        }
        free(playlist->paths);
    }
    memset(playlist, 0, sizeof(*playlist));
}

const char *media_store_next(media_playlist_t *playlist, bool shuffle)
{
    if (!playlist || playlist->count == 0)
    {
        return NULL;
    }
    if (shuffle && playlist->count > 1)
    {
        size_t next = esp_random() % playlist->count;
        if (next == playlist->current_index)
        {
            next = (playlist->current_index + 1) % playlist->count;
        }
        playlist->current_index = next;
    }
    else
    {
        playlist->current_index = (playlist->current_index + 1) % playlist->count;
    }
    return playlist->paths[playlist->current_index];
}

const char *media_store_prev(media_playlist_t *playlist)
{
    if (!playlist || playlist->count == 0)
    {
        return NULL;
    }
    playlist->current_index = (playlist->current_index + playlist->count - 1) % playlist->count;
    return playlist->paths[playlist->current_index];
}

esp_err_t media_store_probe_jpeg(const char *path, media_image_info_t *out_info)
{
    ESP_RETURN_ON_FALSE(path && out_info, ESP_ERR_INVALID_ARG, TAG, "bad args");
    memset(out_info, 0, sizeof(*out_info));

    const size_t header_cap = 4096;
    uint8_t *header = heap_caps_malloc(header_cap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(header != NULL, ESP_ERR_NO_MEM, TAG, "header alloc failed");

    if (!bsp_spi_lock(pdMS_TO_TICKS(2000)))
    {
        heap_caps_free(header);
        return ESP_ERR_TIMEOUT;
    }

    FILE *f = fopen(path, "rb");
    if (!f)
    {
        bsp_spi_unlock();
        heap_caps_free(header);
        return ESP_ERR_NOT_FOUND;
    }

    size_t n = fread(header, 1, header_cap, f);
    fclose(f);
    bsp_spi_unlock();

    if (n < 16)
    {
        heap_caps_free(header);
        return ESP_ERR_INVALID_SIZE;
    }

    esp_jpeg_image_cfg_t cfg = {
        .indata = header,
        .indata_size = (int)n,
        .out_format = JPEG_IMAGE_FORMAT_RGB565,
        .out_scale = JPEG_IMAGE_SCALE_0,
        .flags = {.swap_color_bytes = 0},
    };
    esp_jpeg_image_output_t out = {0};
    esp_err_t err = esp_jpeg_get_image_info(&cfg, &out);
    if (err == ESP_OK)
    {
        out_info->width = (int)out.width;
        out_info->height = (int)out.height;
    }

    heap_caps_free(header);
    return err;
}

esp_err_t media_store_decode_jpeg_strips(const char *path,
                                         int target_w,
                                         int target_h,
                                         int strip_h,
                                         bool swap_bytes_for_spi,
                                         media_strip_cb_t on_strip,
                                         void *user_ctx)
{
    ESP_RETURN_ON_FALSE(path && on_strip && target_w > 0 && target_h > 0 && strip_h > 0,
                        ESP_ERR_INVALID_ARG, TAG, "bad args");

    if (!bsp_spi_lock(pdMS_TO_TICKS(2000)))
    {
        return ESP_ERR_TIMEOUT;
    }

    FILE *f = fopen(path, "rb");
    if (!f)
    {
        bsp_spi_unlock();
        return ESP_ERR_NOT_FOUND;
    }

    if (fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        bsp_spi_unlock();
        return ESP_FAIL;
    }
    long file_sz = ftell(f);
    rewind(f);

    if (file_sz <= 0 || file_sz > MEDIA_STORE_MAX_JPEG_BYTES)
    {
        fclose(f);
        bsp_spi_unlock();
        ESP_LOGW(TAG, "JPEG size %ld out of bounds for %s", file_sz, path);
        return ESP_ERR_INVALID_SIZE;
    }

    size_t largest_before_jpg = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if ((size_t)file_sz + 4096 > largest_before_jpg)
    {
        fclose(f);
        bsp_spi_unlock();
        ESP_LOGW(TAG, "Skip %s: jpg %ld B exceeds largest block %u B",
                 path, file_sz, (unsigned)largest_before_jpg);
        return ESP_ERR_NO_MEM;
    }

    uint8_t *jpg_buf = heap_caps_malloc((size_t)file_sz, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!jpg_buf)
    {
        fclose(f);
        bsp_spi_unlock();
        return ESP_ERR_NO_MEM;
    }

    size_t read_sz = fread(jpg_buf, 1, (size_t)file_sz, f);
    fclose(f);
    bsp_spi_unlock();

    if (read_sz != (size_t)file_sz)
    {
        heap_caps_free(jpg_buf);
        return ESP_FAIL;
    }

    esp_jpeg_image_cfg_t cfg = {
        .indata = jpg_buf,
        .indata_size = (int)read_sz,
        .out_format = JPEG_IMAGE_FORMAT_RGB565,
        .out_scale = JPEG_IMAGE_SCALE_0,
        .flags = {.swap_color_bytes = swap_bytes_for_spi ? 1 : 0},
    };
    esp_jpeg_image_output_t out = {0};

    esp_err_t err = esp_jpeg_get_image_info(&cfg, &out);
    if (err != ESP_OK)
    {
        heap_caps_free(jpg_buf);
        return err;
    }

    size_t needed = out.output_len;
    if (needed > s_rgb_cap)
    {
        size_t free_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (needed > free_internal || (s_rgb_buf == NULL && needed > largest))
        {
            ESP_LOGW(TAG, "Skip decode: need %u B, free %u B, largest %u B",
                     (unsigned)needed, (unsigned)free_internal, (unsigned)largest);
            heap_caps_free(jpg_buf);
            return ESP_ERR_NO_MEM;
        }

        uint8_t *grown = heap_caps_realloc(s_rgb_buf, needed,
                                           MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!grown)
        {
            ESP_LOGW(TAG, "Realloc failed for %u B (largest %u B)",
                     (unsigned)needed, (unsigned)largest);
            heap_caps_free(jpg_buf);
            return ESP_ERR_NO_MEM;
        }
        s_rgb_buf = grown;
        s_rgb_cap = needed;
    }

    cfg.outbuf = s_rgb_buf;
    cfg.outbuf_size = (int)needed;

    err = esp_jpeg_decode(&cfg, &out);
    heap_caps_free(jpg_buf);
    if (err != ESP_OK)
    {
        return err;
    }

    uint16_t *strip_buf = heap_caps_malloc((size_t)target_w * (size_t)strip_h * sizeof(uint16_t),
                                           MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!strip_buf)
    {
        return ESP_ERR_NO_MEM;
    }

    const uint16_t *src = (const uint16_t *)s_rgb_buf;
    int src_w = (int)out.width;
    int src_h = (int)out.height;

    for (int y = 0; y < target_h && err == ESP_OK; y += strip_h)
    {
        int h = ((y + strip_h) <= target_h) ? strip_h : (target_h - y);

        for (int row = 0; row < h; row++)
        {
            int dy = y + row;
            int sy = (src_h == target_h) ? dy : ((dy * src_h) / target_h);
            const uint16_t *src_row = src + ((size_t)sy * (size_t)src_w);
            uint16_t *dst_row = strip_buf + ((size_t)row * (size_t)target_w);

            if (src_w == target_w)
            {
                memcpy(dst_row, src_row, (size_t)target_w * sizeof(uint16_t));
            }
            else
            {
                for (int x = 0; x < target_w; x++)
                {
                    int sx = (x * src_w) / target_w;
                    dst_row[x] = src_row[sx];
                }
            }
        }

        err = on_strip(0, y, target_w, h, strip_buf, user_ctx);
    }

    heap_caps_free(strip_buf);
    return err;
}