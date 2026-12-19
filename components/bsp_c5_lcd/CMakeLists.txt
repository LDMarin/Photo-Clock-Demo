idf_component_register(
    SRCS "bsp_c5_lcd.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_gpio esp_driver_ledc esp_driver_spi esp_lcd fatfs sdmmc freertos log
)
