#include "esp_log.h"
#include "app_config.h"
#include "bsp_c5_lcd.h"

void app_main(void)
{
    app_config_t cfg;
    ESP_ERROR_CHECK(app_config_init());
    ESP_ERROR_CHECK(app_config_load(&cfg));
    app_config_apply_tz(&cfg);

    ESP_LOGI("APP", "Config loaded: interval=%lu s, 24h=%d, clock=%d, shuffle=%d, tz=%s",
             (unsigned long)cfg.interval_sec, cfg.clock_24h, cfg.show_clock, cfg.shuffle, cfg.tz_posix);

    bsp_handles_t bsp = {0};
    esp_err_t bsp_err = bsp_c5_lcd_init(&bsp);
    ESP_LOGI("APP", "BSP init: %s (panel=%p, sd_mounted=%d, mount=%s)",
             esp_err_to_name(bsp_err),
             (void *)bsp.panel,
             bsp.sd_mounted,
             bsp.sd_mount_point ? bsp.sd_mount_point : "none");
    if (bsp.panel)
    {
        ESP_ERROR_CHECK(bsp_lcd_set_backlight(30));
        ESP_ERROR_CHECK(bsp_lcd_draw_color_bars_test(bsp.panel, true));
    }
}