#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Pure application/x-www-form-urlencoded parser + credential validation shared
// by wifi_esp (credentials received over BLE) and time_settings (form helper).
// Parsing is strict: fields are split on '&' and matched by exact key (no
// substring matching), percent escapes must be well-formed, and embedded NUL
// bytes are rejected.
namespace portal_form {

using Fields = std::vector<std::pair<std::string, std::string>>;

bool parse(std::string_view body, Fields &fields);

// Returns true when the key is present; out receives its decoded value (which
// may be empty).
bool find(const Fields &fields, std::string_view key, std::string &out);

// 1..32 bytes, no NUL byte. 32-byte SSIDs are valid and must not be truncated.
bool validSsid(const std::string &ssid);

// Empty (open network) or 8..64 bytes (WPA2 passphrase or 64-char hex PSK),
// no NUL byte.
bool validPassword(const std::string &password);

}  // namespace portal_form
