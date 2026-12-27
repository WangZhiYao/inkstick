#pragma once

#include <stdbool.h>
#include <stdio.h>

typedef enum {
    ESP_LOG_NONE = 0,
    ESP_LOG_ERROR,
    ESP_LOG_WARN,
    ESP_LOG_INFO,
    ESP_LOG_DEBUG,
    ESP_LOG_VERBOSE,
} esp_log_level_t;

static inline void esp_log_level_set(const char *tag, esp_log_level_t level)
{
    (void)tag;
    (void)level;
}

#define ESP_LOG_IMPL(level, tag, fmt, ...)                                        \
    do {                                                                          \
        (void)(tag);                                                              \
        (void)(level);                                                            \
        if (false) {                                                              \
            snprintf(NULL, 0, fmt, ##__VA_ARGS__);                                \
        }                                                                         \
    } while (0)

#define ESP_LOGE(tag, fmt, ...) ESP_LOG_IMPL(ESP_LOG_ERROR, tag, fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) ESP_LOG_IMPL(ESP_LOG_WARN, tag, fmt, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) ESP_LOG_IMPL(ESP_LOG_INFO, tag, fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) ESP_LOG_IMPL(ESP_LOG_DEBUG, tag, fmt, ##__VA_ARGS__)
#define ESP_LOGV(tag, fmt, ...) ESP_LOG_IMPL(ESP_LOG_VERBOSE, tag, fmt, ##__VA_ARGS__)
