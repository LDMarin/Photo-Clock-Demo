idf_component_register(
    SRCS "ui_clock_overlay.c" "ui_lvgl.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_timer esp_netif lwip
    PRIV_REQUIRES bsp_c5_lcd
)