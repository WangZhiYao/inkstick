# 视图契约（AppView/Layout/Screen）、几何、渲染器与 PSRAM 逻辑帧适配器
idf_component_register(
    SRCS
        "ui_geometry.cpp"
        "ui_renderer.cpp"
        "esp_ui_display.cpp"
    INCLUDE_DIRS "include"
    REQUIRES
        core
        clock
        assets
        sticky_hal
    PRIV_REQUIRES
        espressif__qrcode
)
