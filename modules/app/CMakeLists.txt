# 深 App 状态机 + 生产 AppPlatform 适配器
idf_component_register(
    SRCS
        "app.cpp"
        "esp_platform.cpp"
    INCLUDE_DIRS "include"
    REQUIRES
        core
        ui
        clock
        wifi
        lan
    PRIV_REQUIRES
        sound
        sticky_hal
        esp_timer
)
