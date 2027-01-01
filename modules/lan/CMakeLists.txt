# P1 LAN API：纯协议/核心 + ESP HTTP server/mDNS 适配器
idf_component_register(
    SRCS
        "lan_protocol.cpp"
        "lan_core.cpp"
        "esp_lan.cpp"
    INCLUDE_DIRS "include"
    REQUIRES
        core
        clock
    PRIV_REQUIRES
        esp_http_server
        espressif__mdns
        nvs_flash
        esp_hw_support
        esp_app_format
)
