#include "bsp_c5_lcd.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_commands.h"
#include "sdmmc_cmd.h"

#define BSP_BL_LEDC_TIMER LEDC_TIMER_0
#define BSP_BL_LEDC_MODE LEDC_LOW_SPEED_MODE
#define BSP_BL_LEDC_CHANNEL LEDC_CHANNEL_0
#define BSP_BL_LEDC_DUTY_RES LEDC_TIMER_8_BIT
#define BSP_BL_LEDC_FREQ_HZ 5000

static const char *TAG = "bsp_c5_lcd";

static SemaphoreHandle_t s_spi_mutex = NULL;
static SemaphoreHandle_t s_trans_done_sem = NULL;
static esp_lcd_panel_handle_t s_panel = NULL;
static bool s_sd_mounted = false;
static bool s_bl_pwm_ready = false;

static bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t panel_io,
                                          esp_lcd_panel_io_event_data_t *edata,
                                          void *user_ctx)
{
    (void)panel_io;
    (void)edata;
    (void)user_ctx;

    BaseType_t high_task_awoken = pdFALSE;
    if (s_trans_done_sem)
    {
        xSemaphoreGiveFromISR(s_trans_done_sem, &high_task_awoken);
    }
    return (high_task_awoken == pdTRUE);
}

static esp_err_t wait_trans_done(TickType_t timeout_ticks)
{
    if (!s_trans_done_sem)
    {
        return ESP_OK;
    }
    return (xSemaphoreTake(s_trans_done_sem, timeout_ticks) == pdTRUE)
               ? ESP_OK
               : ESP_ERR_TIMEOUT;
}

esp_err_t bsp_lcd_wait_trans_done(TickType_t timeout_ticks)
{
    return wait_trans_done(timeout_ticks);
}

bool bsp_spi_lock(TickType_t timeout_ticks)
{
    if (!s_spi_mutex)
    {
        return false;
    }
    return xSemaphoreTake(s_spi_mutex, timeout_ticks) == pdTRUE;
}

void bsp_spi_unlock(void)
{
    if (s_spi_mutex)
    {
        xSemaphoreGive(s_spi_mutex);
    }
}

static esp_err_t init_spi_bus(void)
{
    if (BSP_PIN_MOSI < 0 || BSP_PIN_SCLK < 0)
    {
        ESP_LOGW(TAG, "SPI pins not configured yet (MOSI/SCLK = -1)");
        return ESP_ERR_INVALID_ARG;
    }

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = BSP_PIN_MOSI,
        .miso_io_num = BSP_PIN_MISO,
        .sclk_io_num = BSP_PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = BSP_LCD_H_RES * 40 * sizeof(uint16_t),
    };
    return spi_bus_initialize(BSP_SPI_HOST, &bus_cfg, SPI_DMA_CH_AUTO);
}

static esp_err_t init_st7789(void)
{
    if (BSP_PIN_LCD_CS < 0 || BSP_PIN_LCD_DC < 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (!s_trans_done_sem)
    {
        s_trans_done_sem = xSemaphoreCreateBinary();
        if (!s_trans_done_sem)
        {
            return ESP_ERR_NO_MEM;
        }
    }

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = BSP_PIN_LCD_DC,
        .cs_gpio_num = BSP_PIN_LCD_CS,
        .pclk_hz = 20 * 1000 * 1000,
        .spi_mode = 0,
        .trans_queue_depth = 1,
        .on_color_trans_done = on_color_trans_done,
        .user_ctx = NULL,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(
        esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BSP_SPI_HOST, &io_cfg, &io_handle),
        TAG, "panel IO init failed");

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = BSP_PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(
        esp_lcd_new_panel_st7789(io_handle, &panel_cfg, &s_panel),
        TAG, "ST7789 create failed");

    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel, true), TAG, "panel invert color failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel, 34, 0), TAG, "panel set_gap failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "panel display on failed");
    return ESP_OK;
}

static esp_err_t init_sd_card(const char *mount_point)
{
    if (BSP_PIN_SD_CS < 0)
    {
        ESP_LOGW(TAG, "SD CS pin not set; skipping SD mount");
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (!bsp_spi_lock(pdMS_TO_TICKS(2000)))
    {
        return ESP_ERR_TIMEOUT;
    }

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 4,
        .allocation_unit_size = 16 * 1024,
    };

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = BSP_SPI_HOST;

    sdspi_device_config_t slot_cfg = {
        .gpio_cs = BSP_PIN_SD_CS,
        .gpio_cd = SDSPI_SLOT_NO_CD,
        .gpio_wp = SDSPI_SLOT_NO_WP,
        .gpio_int = GPIO_NUM_NC,
        .host_id = host.slot,
    };

    sdmmc_card_t *card = NULL;
    esp_err_t err = esp_vfs_fat_sdspi_mount(mount_point, &host, &slot_cfg, &mount_cfg, &card);
    bsp_spi_unlock();

    if (err == ESP_OK)
    {
        s_sd_mounted = true;
        ESP_LOGI(TAG, "SD mounted at %s", mount_point);
    }
    else
    {
        ESP_LOGW(TAG, "SD mount failed (%s); continuing without SD", esp_err_to_name(err));
    }
    return err;
}

esp_err_t bsp_c5_lcd_init(bsp_handles_t *out_handles)
{
    if (!s_spi_mutex)
    {
        s_spi_mutex = xSemaphoreCreateMutex();
        if (!s_spi_mutex)
        {
            return ESP_ERR_NO_MEM;
        }
    }

    bsp_lcd_set_backlight(0);

    esp_err_t err = init_spi_bus();
    if (err == ESP_OK)
    {
        err = init_st7789();
        if (err == ESP_OK)
        {
            bsp_lcd_set_backlight(30);
        }
        init_sd_card("/sdcard");
    }

    if (out_handles)
    {
        out_handles->panel = s_panel;
        out_handles->sd_mounted = s_sd_mounted;
        out_handles->sd_mount_point = "/sdcard";
    }
    return err;
}

static esp_err_t init_backlight_pwm(void)
{
#if BSP_PIN_LCD_BL >= 0
    ledc_timer_config_t timer_cfg = {
        .speed_mode = BSP_BL_LEDC_MODE,
        .duty_resolution = BSP_BL_LEDC_DUTY_RES,
        .timer_num = BSP_BL_LEDC_TIMER,
        .freq_hz = BSP_BL_LEDC_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer_cfg), TAG, "BL timer config failed");

    ledc_channel_config_t ch_cfg = {
        .speed_mode = BSP_BL_LEDC_MODE,
        .channel = BSP_BL_LEDC_CHANNEL,
        .timer_sel = BSP_BL_LEDC_TIMER,
        .intr_type = LEDC_INTR_DISABLE,
        .gpio_num = BSP_PIN_LCD_BL,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ch_cfg), TAG, "BL channel config failed");
    s_bl_pwm_ready = true;
    return ESP_OK;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t bsp_lcd_set_backlight(uint8_t duty_percent)
{
#if BSP_PIN_LCD_BL < 0
    (void)duty_percent;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!s_bl_pwm_ready)
    {
        ESP_RETURN_ON_ERROR(init_backlight_pwm(), TAG, "BL PWM init failed");
    }

    uint8_t clamped = duty_percent;
    if (clamped > BSP_LCD_BL_MAX_DUTY_PERCENT)
    {
        clamped = BSP_LCD_BL_MAX_DUTY_PERCENT;
    }

    uint32_t max_duty = (1U << BSP_BL_LEDC_DUTY_RES) - 1U;
    uint32_t duty = (max_duty * clamped) / 100U;

    ESP_RETURN_ON_ERROR(
        ledc_set_duty(BSP_BL_LEDC_MODE, BSP_BL_LEDC_CHANNEL, duty),
        TAG, "BL set duty failed");
    return ledc_update_duty(BSP_BL_LEDC_MODE, BSP_BL_LEDC_CHANNEL);
#endif
}

static uint16_t rgb565_wire(uint8_t r, uint8_t g, uint8_t b)
{
    uint16_t px = (uint16_t)(((r & 0xF8U) << 8) |
                             ((g & 0xFCU) << 3) |
                             (b >> 3));
#if CONFIG_IDF_TARGET_ARCH_RISCV
    return __builtin_bswap16(px);
#else
    return px;
#endif
}

static esp_err_t draw_color_bars_locked(esp_lcd_panel_handle_t panel, bool invert_colors)
{
    const int strip_h = 16; /* Divides 320 evenly (20 strips) */

    const struct
    {
        uint8_t r, g, b;
    } bars[6] = {
        {255, 0, 0},     /* Red    */
        {0, 255, 0},     /* Green  */
        {0, 0, 255},     /* Blue   */
        {255, 255, 0},   /* Yellow */
        {0, 255, 255},   /* Cyan   */
        {255, 255, 255}, /* White  */
    };

    uint16_t *line_buf = heap_caps_malloc((size_t)BSP_LCD_H_RES * strip_h * sizeof(uint16_t),
                                          MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!line_buf)
    {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_lcd_panel_invert_color(panel, invert_colors);
    for (int y = 0; y < BSP_LCD_V_RES && err == ESP_OK; y += strip_h)
    {
        int h = ((y + strip_h) <= BSP_LCD_V_RES) ? strip_h : (BSP_LCD_V_RES - y);
        for (int row = 0; row < h; row++)
        {
            int bar = ((y + row) * 6) / BSP_LCD_V_RES;
            if (bar > 5)
            {
                bar = 5;
            }
            uint16_t px = rgb565_wire(bars[bar].r, bars[bar].g, bars[bar].b);
            for (int x = 0; x < BSP_LCD_H_RES; x++)
            {
                line_buf[(size_t)row * BSP_LCD_H_RES + (size_t)x] = px;
            }
        }
        err = esp_lcd_panel_draw_bitmap(panel, 0, y, BSP_LCD_H_RES, y + h, line_buf);
        if (err == ESP_OK)
        {
            err = wait_trans_done(pdMS_TO_TICKS(1000));
        }
    }

    heap_caps_free(line_buf);
    return err;
}

esp_err_t bsp_lcd_draw_color_bars_test(esp_lcd_panel_handle_t panel, bool invert_colors)
{
    if (!panel)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (!bsp_spi_lock(pdMS_TO_TICKS(2000)))
    {
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t err = draw_color_bars_locked(panel, invert_colors);
    bsp_spi_unlock();
    return err;
}

esp_err_t bsp_lcd_fill_solid_test(esp_lcd_panel_handle_t panel, uint16_t color_rgb565, bool invert_colors)
{
    if (!panel)
    {
        return ESP_ERR_INVALID_ARG;
    }

    const int strip_h = 16; /* 320 is evenly divisible by 16 (20 strips) */
    const size_t strip_pixels = (size_t)BSP_LCD_H_RES * (size_t)strip_h;

    uint16_t *buf = heap_caps_malloc(strip_pixels * sizeof(uint16_t),
                                     MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf)
    {
        return ESP_ERR_NO_MEM;
    }

    uint16_t px = color_rgb565;
#if CONFIG_IDF_TARGET_ARCH_RISCV
    px = __builtin_bswap16(px);
#endif
    for (size_t i = 0; i < strip_pixels; i++)
    {
        buf[i] = px;
    }

    if (!bsp_spi_lock(pdMS_TO_TICKS(2000)))
    {
        heap_caps_free(buf);
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t err = esp_lcd_panel_invert_color(panel, invert_colors);
    for (int y = 0; y < BSP_LCD_V_RES && err == ESP_OK; y += strip_h)
    {
        int y_end = y + strip_h;
        if (y_end > BSP_LCD_V_RES)
        {
            y_end = BSP_LCD_V_RES;
        }
        err = esp_lcd_panel_draw_bitmap(panel, 0, y, BSP_LCD_H_RES, y_end, buf);
        if (err == ESP_OK)
        {
            err = wait_trans_done(pdMS_TO_TICKS(1000));
        }
    }

    bsp_spi_unlock();
    heap_caps_free(buf);
    return err;
}

static esp_err_t apply_mirror_and_draw(esp_lcd_panel_handle_t panel,
                                       bool mirror_x,
                                       bool mirror_y,
                                       bool invert_colors)
{
    if (!bsp_spi_lock(pdMS_TO_TICKS(2000)))
    {
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t err = esp_lcd_panel_mirror(panel, mirror_x, mirror_y);
    if (err == ESP_OK)
    {
        err = draw_color_bars_locked(panel, invert_colors);
    }

    bsp_spi_unlock();
    return err;
}

esp_err_t bsp_lcd_mirror_cycle_test(esp_lcd_panel_handle_t panel, bool invert_colors)
{
    if (!panel)
    {
        return ESP_ERR_INVALID_ARG;
    }

    const TickType_t hold_ticks = pdMS_TO_TICKS(2000);

    /* 1. Normal */
    ESP_RETURN_ON_ERROR(apply_mirror_and_draw(panel, false, false, invert_colors),
                        TAG, "normal mirror step failed");
    vTaskDelay(hold_ticks);

    /* 2. Mirror X (2s) */
    ESP_RETURN_ON_ERROR(apply_mirror_and_draw(panel, true, false, invert_colors),
                        TAG, "mirror X step failed");
    vTaskDelay(hold_ticks);

    /* 3. Mirror Y (2s) */
    ESP_RETURN_ON_ERROR(apply_mirror_and_draw(panel, false, true, invert_colors),
                        TAG, "mirror Y step failed");
    vTaskDelay(hold_ticks);

    /* 4. Back to normal (2s) */
    ESP_RETURN_ON_ERROR(apply_mirror_and_draw(panel, false, false, invert_colors),
                        TAG, "restore mirror step failed");
    vTaskDelay(hold_ticks);

    return ESP_OK;
}