idf_component_register(SRCS "slideshow.c" "main.c"
                    INCLUDE_DIRS "."
                    REQUIRES app_config bsp_c5_lcd media_store net_web ui_lvgl)