#include "app_config.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "app_config";
static const char *NVS_NAMESPACE = "photo_clock";

static void set_defaults(app_config_t *cfg)
{
    cfg->interval_sec = 10;
    cfg->clock_24h = true;
    cfg->show_clock = true;
    cfg->shuffle = false;
    strlcpy(cfg->tz_posix, "CST6", sizeof(cfg->tz_posix));
}

esp_err_t app_config_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    return err;
}

esp_err_t app_config_load(app_config_t *out_cfg)
{
    if (!out_cfg)
    {
        return ESP_ERR_INVALID_ARG;
    }

    set_defaults(out_cfg);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND)
    {
        ESP_LOGI(TAG, "No saved config yet; using defaults");
        return ESP_OK;
    }
    if (err != ESP_OK)
    {
        return err;
    }

    uint32_t interval = out_cfg->interval_sec;
    uint8_t u8 = 0;
    size_t tz_len = sizeof(out_cfg->tz_posix);

    if (nvs_get_u32(handle, "interval", &interval) == ESP_OK)
    {
        out_cfg->interval_sec = (interval == 0) ? 1 : interval;
    }
    if (nvs_get_u8(handle, "clock_24h", &u8) == ESP_OK)
    {
        out_cfg->clock_24h = (u8 != 0);
    }
    if (nvs_get_u8(handle, "show_clock", &u8) == ESP_OK)
    {
        out_cfg->show_clock = (u8 != 0);
    }
    if (nvs_get_u8(handle, "shuffle", &u8) == ESP_OK)
    {
        out_cfg->shuffle = (u8 != 0);
    }
    if (nvs_get_str(handle, "tz_posix", out_cfg->tz_posix, &tz_len) != ESP_OK ||
        out_cfg->tz_posix[0] == '\0')
    {
        strlcpy(out_cfg->tz_posix, "CST6", sizeof(out_cfg->tz_posix));
    }

    nvs_close(handle);
    return ESP_OK;
}

esp_err_t app_config_save(const app_config_t *cfg)
{
    if (!cfg)
    {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK)
    {
        return err;
    }

    uint32_t interval = (cfg->interval_sec == 0) ? 1 : cfg->interval_sec;
    err = nvs_set_u32(handle, "interval", interval);
    if (err == ESP_OK)
        err = nvs_set_u8(handle, "clock_24h", cfg->clock_24h ? 1 : 0);
    if (err == ESP_OK)
        err = nvs_set_u8(handle, "show_clock", cfg->show_clock ? 1 : 0);
    if (err == ESP_OK)
        err = nvs_set_u8(handle, "shuffle", cfg->shuffle ? 1 : 0);
    if (err == ESP_OK)
    {
        const char *tz = (cfg->tz_posix[0] != '\0') ? cfg->tz_posix : "CST6";
        err = nvs_set_str(handle, "tz_posix", tz);
    }
    if (err == ESP_OK)
    {
        err = nvs_commit(handle);
    }

    nvs_close(handle);
    return err;
}

void app_config_apply_tz(const app_config_t *cfg)
{
    if (!cfg || cfg->tz_posix[0] == '\0')
    {
        return;
    }
    setenv("TZ", cfg->tz_posix, 1);
    tzset();
}