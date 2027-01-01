# 组合根：初始化顺序、NVS、装配 App 并运行（业务逻辑在 modules/ 内）
idf_component_register(
    SRCS "app_main.cpp"
    INCLUDE_DIRS "."
    REQUIRES
        app
        core
        ui
        assets
        clock
        wifi
        lan
        sound
        sticky_hal
    PRIV_REQUIRES
        nvs_flash
)
