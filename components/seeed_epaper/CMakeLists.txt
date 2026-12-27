# 本地补丁 (ESP-IDF v6.1.1 适配): v6 起 driver 聚合组件不再传递
# esp_driver_gpio / esp_driver_spi 的头文件路径 (转为 PRIV_REQUIRES),
# 故显式声明两者。上游 v5.4 写法为 REQUIRES driver。
# 差异登记见 components/README.md。
idf_component_register(
    SRCS
        "epaper_panel.c"
        "driver/uc8179.c"
        "driver/ssd1677.c"
        "driver/ssd2677.c"
    INCLUDE_DIRS
        "."
    REQUIRES
        esp_driver_gpio
        esp_driver_spi
        esp_timer
        debug_logging
)
