idf_component_register(
    SRCS "net_web.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_wifi esp_event esp_http_server esp_netif app_config media_store main
)
