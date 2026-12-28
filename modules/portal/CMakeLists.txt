# 手机端统一 setup portal：纯表单/DNS + HTTP 适配器 + 嵌入网页模板
idf_component_register(
    SRCS
        "portal_http.cpp"
        "captive_dns.cpp"
        "captive_dns_server.cpp"
    INCLUDE_DIRS "include"
    REQUIRES core clock
    PRIV_REQUIRES
        esp_http_server
        esp_timer
        esp_wifi
        lwip
    EMBED_TXTFILES
        "web/portal.html"
        "web/time_portal.html"
)
