#pragma once

// Accessor for the TIME settings captive portal page. The page source of truth
// is modules/portal/web/time_portal.html, embedded into the firmware with
// EMBED_TXTFILES (see modules/portal/CMakeLists.txt) and exposed here as a
// string_view over flash
// .rodata.
//
// The unified setup portal adapter (portal_http.cpp) substitutes {{AP_SSID}},
// {{AP_PASSWORD}}, {{PORTAL_URL}}, {{OFFSET_VALUE}}, {{OFFSET_LABEL}},
// {{OFFSET_OPTIONS}}, {{REFRESH_VALUE}}, {{REFRESH_LABEL}},
// {{REFRESH_OPTIONS}}, {{NTP1}}, {{NTP2}}. The *_OPTIONS placeholders receive
// custom .pick-item buttons (not native <option>s).
//
// Page script state machine (covered by tests/host/time_portal_js_test.mjs,
// which reads modules/portal/web/time_portal.html directly):
//   - SAVE posts /time/save and then polls /time/status;
//   - saved stops polling, locks the form and shows SAVED;
//   - save_pending keeps polling with SAVING…;
//   - error/timed_out stop polling, show the message and unlock SAVE;
//   - POST/network errors are shown and unlock SAVE for retry.

#include <cstdint>
#include <string_view>

extern "C" {
extern const char _binary_time_portal_html_start[];
extern const uint32_t time_portal_html_length;
}

inline std::string_view timePortalPageHtml()
{
    return {_binary_time_portal_html_start, time_portal_html_length};
}
