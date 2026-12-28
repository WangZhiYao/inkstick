# 时间子系统：纯 wall_clock / time_settings + Clock port + ESP 适配器
idf_component_register(
    SRCS
        "wall_clock.cpp"
        "time_settings.cpp"
        "esp_clock.cpp"
    INCLUDE_DIRS "include"
    REQUIRES core
    PRIV_REQUIRES
        esp_netif
        esp_timer
        nvs_flash
        sticky_hal
)
