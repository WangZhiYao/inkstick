#pragma once

#include "esp_err.h"

// Powers and initializes GT911, then starts the lightweight polling task.
esp_err_t sticky_touch_init();

// Pauses polling and waits for acknowledgement before deep sleep. The task is
// retained; sticky_touch_init() resumes it if sleep preparation fails.
esp_err_t sticky_touch_stop();

// Last tap position in the display's landscape panel coordinates (0..799,
// 0..479), i.e. before layout/orientation mapping. Returns false if none.
bool sticky_touch_get_last_tap(uint16_t &x, uint16_t &y);
