#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define APP_CONFIG_TZ_MAX_LEN 48

typedef struct
{
    uint32_t interval_sec;
    bool clock_24h;
    bool show_clock;
    bool shuffle;
    char tz_posix[APP_CONFIG_TZ_MAX_LEN];
} app_config_t;

esp_err_t app_config_init(void);
esp_err_t app_config_load(app_config_t *out_cfg);
esp_err_t app_config_save(const app_config_t *cfg);
void app_config_apply_tz(const app_config_t *cfg);