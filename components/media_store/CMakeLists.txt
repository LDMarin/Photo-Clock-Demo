idf_component_register(
    SRCS "media_store.c"
    INCLUDE_DIRS "include"
    REQUIRES bsp_c5_lcd fatfs vfs esp_mm
)
