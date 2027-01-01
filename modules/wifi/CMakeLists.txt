# WiFi/BLE 配网服务：WifiService port + 纯状态机 + ESP 适配器 + network_provisioning/BLE 会话
idf_component_register(
    SRCS
        "wifi_core.cpp"
        "wifi_esp.cpp"
        "ble_prov.cpp"
    INCLUDE_DIRS "include"
    REQUIRES core clock
    PRIV_REQUIRES
        espressif__network_provisioning
        protocomm
        bt
        esp_event
        esp_netif
        esp_timer
        esp_wifi
        nvs_flash
)
