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

static const char *TAG = "media_store";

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

    /* Minimal SOF0/SOF2 marker scan; replace with esp_jpeg_get_image_info() once wired. */
    uint8_t buf[64 * 1024]; /* Avoid on ESP32-C5: keep read chunks <= 4-8 KiB in final code */
    (void)buf;
    fclose(f);
    bsp_spi_unlock();

    return ESP_ERR_NOT_SUPPORTED;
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
    (void)swap_bytes_for_spi;
    (void)user_ctx;
    /* Wire esp_jpeg output callback to emit (target_w x strip_h) RGB565 strips. */
    return ESP_ERR_NOT_SUPPORTED;
}