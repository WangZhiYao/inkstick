#pragma once

#include <string>
#include <string_view>

#include "wifi_types.h"

// Pure JSON helpers for the captive portal responses. Implemented in
// portal_form.cpp so the host tests keep compiling a single pure translation
// unit; the output is always valid JSON text.
namespace portal_json {

// Escapes `text` for embedding inside a JSON string literal (no surrounding
// quotes). Quote, backslash and control bytes are escaped; valid UTF-8
// sequences pass through unchanged; invalid bytes >= 0x80 are emitted as
// \u00XX so the result is always valid JSON and never leaks raw control bytes.
std::string escape(std::string_view text);

// Builds the /status response:
//   {"phase":..,"ap_active":..,"ap_ssid":..,"ssid":..,"ip":..,"error":..}
std::string status(const WifiInfo &info);

}  // namespace portal_json
