#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define BSP_LCD_H_RES 172
#define BSP_LCD_V_RES 320

#define BSP_SPI_HOST SPI2_HOST
#define BSP_PIN_MOSI 6
#define BSP_PIN_SCLK 7
#define BSP_PIN_MISO 5
#define BSP_PIN_LCD_CS 23
#define BSP_PIN_LCD_DC 24
#define BSP_PIN_LCD_RST 26
#define BSP_PIN_LCD_BL 10
#define BSP_PIN_SD_CS 4

#ifndef BSP_LCD_BL_MAX_DUTY_PERCENT
#define BSP_LCD_BL_MAX_DUTY_PERCENT 40
#endif

typedef struct
{
    esp_lcd_panel_handle_t panel;
    bool sd_mounted;
    const char *sd_mount_point;
} bsp_handles_t;

esp_err_t bsp_c5_lcd_init(bsp_handles_t *out_handles);
bool bsp_spi_lock(TickType_t timeout_ticks);
void bsp_spi_unlock(void);
esp_err_t bsp_lcd_set_backlight(uint8_t duty_percent);
esp_err_t bsp_lcd_wait_trans_done(TickType_t timeout_ticks);

esp_err_t bsp_lcd_draw_color_bars_test(esp_lcd_panel_handle_t panel, bool invert_colors);
esp_err_t bsp_lcd_fill_solid_test(esp_lcd_panel_handle_t panel, uint16_t color_rgb565, bool invert_colors);
esp_err_t bsp_lcd_mirror_cycle_test(esp_lcd_panel_handle_t panel, bool invert_colors);