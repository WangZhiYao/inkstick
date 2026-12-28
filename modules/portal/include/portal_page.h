#pragma once

// Accessor for the WiFi captive portal page. The page source of truth is
// modules/portal/web/portal.html, embedded into the firmware with
// EMBED_TXTFILES (see modules/portal/CMakeLists.txt) and exposed here as a
// string_view over flash .rodata.
//
// portal_http.cpp substitutes {{AP_SSID}}, {{AP_PASSWORD}} and {{PORTAL_URL}}
// before sending; nothing here logs or reveals the home Wi-Fi password. Keep
// the dark INKSTICK look and the instructions (AP name, setup password, portal
// URL) in sync with wifi_types.h / DESIGN.md.
//
// Page script state machine (covered by tests/host/portal_js_test.mjs, which
// reads modules/portal/web/portal.html directly):
//   - initial load scans networks and polls /status;
//   - setup/connecting keep polling every second, connected stops polling and
//     disables the button, failed stops polling, shows status.error and unlocks
//     the button so the user can retry;
//   - /connect errors (validation, busy, 413) are shown and clear the busy flag;
//   - scan errors are shown in the status line instead of being swallowed.

#include <cstdint>
#include <string_view>

extern "C" {
extern const char _binary_portal_html_start[];
extern const uint32_t portal_html_length;
}

inline std::string_view portalPageHtml()
{
    return {_binary_portal_html_start, portal_html_length};
}
