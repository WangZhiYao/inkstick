# WiFi 配网服务：WifiService port + 纯状态机 + ESP 适配器
idf_component_register(
    SRCS
        "wifi_core.cpp"
        "wifi_esp.cpp"
    INCLUDE_DIRS "include"
    REQUIRES core clock
    PRIV_REQUIRES
        portal
        esp_event
        esp_netif
        esp_timer
        esp_wifi
        lwip
        nvs_flash
)
