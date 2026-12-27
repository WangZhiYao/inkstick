idf_component_register(
    SRCS
        "app_main.cpp"
        "app.cpp"
        "esp_platform.cpp"
        "ui_geometry.cpp"
        "ui_renderer.cpp"
        "esp_ui_display.cpp"
        "frame_store.cpp"
        "assets.cpp"
        "glyph_font.cpp"
        "wall_clock.cpp"
        "time_settings.cpp"
        "esp_clock.cpp"
        "wifi_core.cpp"
        "wifi_esp.cpp"
        "portal_http.cpp"
        "portal_form.cpp"
        "captive_dns.cpp"
        "captive_dns_server.cpp"
        "sound.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES
        sticky_hal
        esp_hw_support
        esp_timer
        esp_wifi
        esp_netif
        esp_event
        esp_http_server
        nvs_flash
        lwip
        espressif__qrcode
    EMBED_FILES "lightday.rle" "ui.rle" "dashboard_glyphs.bin"
    EMBED_TXTFILES "web/portal.html" "web/time_portal.html"
)
