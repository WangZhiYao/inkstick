#include "ui_renderer.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "assets.h"
#include "canvas.h"
#include "esp_err.h"
#include "esp_log.h"
#include "font.h"
#include "glyph_font.h"
#include "qrcode.h"
#include "ui_geometry.h"

// Deep rendering module. `App` only passes an AppView; this file owns the
// composition of pre-rendered assets and dynamic pages (MENU status strip,
// DEVICE, WIFI/QR), 2bpp layout rotation and the choice of refresh waveform.
// It deliberately has no App / ESP-IDF runtime dependencies beyond the Canvas
// and font helpers, so host tests can drive it with a FakeUiDisplay.

namespace {

constexpr char kTag[] = "ink.ui";

constexpr uint16_t kPanelWidth = 800;
constexpr uint16_t kPanelHeight = 480;
constexpr size_t kPanelStride = 200;

constexpr int kMaxWifiButtons = 3;
constexpr int kQrScale = 5;
constexpr int kQrMaxVersion = 4;

// Old main.cpp flashed the SoftAP SSID in the fallback case before the MAC was
// read; keep the same text when WifiInfo.ap_ssid has not been populated.
constexpr char kFallbackApSsid[] = "INKSTICK-SETUP";

constexpr uint8_t kStatusScale = 2;
constexpr uint8_t kWifiTitleScale = 4;
constexpr uint8_t kWifiSetupTitleScale = 3;
constexpr uint8_t kWifiBodyScale = 2;
constexpr uint8_t kWifiLabelScale = 1;
constexpr uint8_t kWifiFooterScale = 1;
constexpr uint8_t kDeviceTitleScale = 4;
constexpr uint8_t kDeviceRowScale = 2;
constexpr uint8_t kDeviceFooterScale = 1;
constexpr uint8_t kButtonTextScale = 2;
constexpr int kButtonTextInsetX = 16;

// 5x9 glyph + 1 px spacing at scale 2.
constexpr int kStatusCharAdvance = (kFontWidth + kFontSpacing) * kStatusScale;
constexpr int kMenuStatusRightLandscape = 766;
constexpr int kMenuStatusRightPortrait = 450;
constexpr int kMenuStatusYLandscape = 456;
constexpr int kMenuStatusYPortrait = 758;

constexpr int kPortraitValueOffset = 16;

bool isKnownLayout(Layout layout)
{
    return layout == Layout::Landscape || layout == Layout::Landscape180 ||
           layout == Layout::PortraitCW || layout == Layout::PortraitCCW;
}

Canvas makeLogicalCanvas(UiDisplay &display, int width, int height)
{
    return Canvas(static_cast<uint16_t>(width), static_cast<uint16_t>(height),
                  display.logicalBuffer(), kLogicalBytes);
}

// --------------------------------------------------------------- status text

const char *menuWifiText(WifiPhase phase)
{
    switch (phase) {
    case WifiPhase::Connected: return "WIFI OK";
    case WifiPhase::Connecting: return "WIFI ...";
    case WifiPhase::Setup: return "WIFI SETUP";
    case WifiPhase::Failed: return "WIFI FAIL";
    case WifiPhase::Offline:
    case WifiPhase::NotConfigured:
        return "WIFI --";
    }
    return "WIFI --";
}

const char *wifiPageStatusText(WifiPhase phase)
{
    switch (phase) {
    case WifiPhase::NotConfigured: return "NOT CONFIGURED";
    case WifiPhase::Connecting: return "CONNECTING...";
    case WifiPhase::Connected: return "CONNECTED";
    case WifiPhase::Offline: return "NOT CONNECTED";
    case WifiPhase::Setup: return "SETUP";
    case WifiPhase::Failed: return kWifiErrorConnect;
    }
    return "NOT CONFIGURED";
}

const char *wifiDeviceText(WifiPhase phase)
{
    switch (phase) {
    case WifiPhase::NotConfigured: return "NOT CONFIGURED";
    case WifiPhase::Connecting: return "CONNECTING";
    case WifiPhase::Connected: return "CONNECTED";
    case WifiPhase::Setup: return "SETUP";
    case WifiPhase::Failed: return "FAILED";
    case WifiPhase::Offline: return "OFFLINE";
    }
    return "NOT CONFIGURED";
}

// The AI button is the only way off the WIFI page: cancel the portal while the
// SoftAP is up, otherwise go back to SETTINGS. FAILED always keeps the portal
// for retry, matching the old "AI: CANCEL" hint.
const char *wifiAiHint(const WifiInfo &wifi)
{
    switch (wifi.phase) {
    case WifiPhase::Setup:
    case WifiPhase::Failed:
        return "AI: CANCEL";
    case WifiPhase::Connecting:
        return wifi.ap_active ? "AI: CANCEL" : "AI: BACK";
    case WifiPhase::NotConfigured:
    case WifiPhase::Connected:
    case WifiPhase::Offline:
        return "AI: BACK";
    }
    return "AI: BACK";
}

bool wifiShowsSsid(WifiPhase phase)
{
    // Connecting (portal or boot), Connected and Offline list the target/active
    // STA network. NOT CONFIGURED has none, SETUP shows the SoftAP instead and
    // FAILED is an error page that intentionally hides the SSID.
    return phase == WifiPhase::Connecting || phase == WifiPhase::Connected ||
           phase == WifiPhase::Offline;
}

bool wifiShowsIp(WifiPhase phase)
{
    return phase == WifiPhase::Connected;
}

// -------------------------------------------------------------- MENU status

void drawMenuStatus(Canvas &canvas, const AppView &view, bool portrait)
{
    char battery[24];
    if (view.sensors.battery_ok) {
        std::snprintf(battery, sizeof(battery), "BAT %d%%", view.sensors.battery_percent);
    } else {
        std::snprintf(battery, sizeof(battery), "BAT --");
    }

    char clock[16];
    if (view.clock.valid) {
        std::snprintf(clock, sizeof(clock), "%02d:%02d", view.clock.local.hour,
                      view.clock.local.minute);
    } else {
        std::snprintf(clock, sizeof(clock), "--:--");
    }

    char line[80];
    std::snprintf(line, sizeof(line), "%s  /  %s  /  %s", battery,
                  menuWifiText(view.wifi.phase), clock);

    const int width = static_cast<int>(std::strlen(line)) * kStatusCharAdvance;
    const int right = portrait ? kMenuStatusRightPortrait : kMenuStatusRightLandscape;
    const int y = portrait ? kMenuStatusYPortrait : kMenuStatusYLandscape;
    canvas.draw_text(right - width, y, line, kStatusScale, GrayLevel::LightGray);
}

// ---------------------------------------------------------------- DEVICE page

struct DeviceValues {
    char sht[48];
    char battery[32];
    const char *power;
    const char *wifi;
    char rtc_utc[32];
    char local[32];
    const char *ntp;
    const char *imu;
};

DeviceValues readDeviceValues(const AppView &view)
{
    DeviceValues values{};

    if (view.sensors.sht_ok) {
        std::snprintf(values.sht, sizeof(values.sht), "%.1f C  %d %%RH",
                      static_cast<double>(view.sensors.temperature_c),
                      static_cast<int>(view.sensors.humidity_percent + 0.5F));
    } else {
        std::snprintf(values.sht, sizeof(values.sht), "N/A");
    }

    if (view.sensors.battery_ok) {
        std::snprintf(values.battery, sizeof(values.battery), "%d %%",
                      view.sensors.battery_percent);
    } else {
        std::snprintf(values.battery, sizeof(values.battery), "N/A");
    }

    values.power =
        view.sensors.charger_ok ? (view.sensors.external_power ? "USB" : "battery") : "N/A";
    values.wifi = wifiDeviceText(view.wifi.phase);

    // An invalid RTC (sentinel / unreadable) must never display a plausible
    // date: show "--" for both RTC UTC and LOCAL, like the other N/A sensors.
    if (view.clock.valid) {
        std::snprintf(values.rtc_utc, sizeof(values.rtc_utc), "%04d-%02d-%02d %02d:%02d",
                      view.clock.utc.year, view.clock.utc.month, view.clock.utc.day,
                      view.clock.utc.hour, view.clock.utc.minute);
        std::snprintf(values.local, sizeof(values.local), "%04d-%02d-%02d %02d:%02d",
                      view.clock.local.year, view.clock.local.month, view.clock.local.day,
                      view.clock.local.hour, view.clock.local.minute);
    } else {
        std::snprintf(values.rtc_utc, sizeof(values.rtc_utc), "--");
        std::snprintf(values.local, sizeof(values.local), "--");
    }

    values.ntp = view.clock.sntp_synced ? "SYNCED" : "NOT SYNCED";
    values.imu = view.sensors.imu_ok ? orientationName(view.sensors.orientation) : "N/A";
    return values;
}

void drawDevicePage(Canvas &canvas, const AppView &view, bool portrait)
{
    static constexpr const char *kLabels[8] = {
        "SHT40", "BATTERY", "POWER", "WIFI", "RTC UTC", "LOCAL", "NTP", "IMU",
    };
    const DeviceValues values = readDeviceValues(view);
    const char *rows[8] = {
        values.sht,     values.battery, values.power, values.wifi,
        values.rtc_utc, values.local,   values.ntp,   values.imu,
    };

    canvas.clear(GrayLevel::White);
    if (portrait) {
        canvas.draw_text(40, 40, "DEVICE", kDeviceTitleScale, GrayLevel::Black);
        canvas.draw_line(40, 98, 440, 98, GrayLevel::Black);
        for (int i = 0; i < 8; ++i) {
            const int y = 118 + i * 64;
            canvas.draw_text(40, y, kLabels[i], kDeviceRowScale, GrayLevel::DarkGray);
            canvas.draw_text(40, y + 24, rows[i], kDeviceRowScale, GrayLevel::Black);
        }
        canvas.draw_text(40, 668, "AI: BACK", kDeviceRowScale, GrayLevel::Black);
        canvas.draw_text(250, 668, "AI 2s: POWER", kDeviceRowScale, GrayLevel::Black);
        canvas.draw_text(40, 730, "A LIGHT-DAY OF FACTS  /  INKSTICK", kDeviceFooterScale,
                         GrayLevel::DarkGray);
    } else {
        canvas.draw_text(56, 38, "DEVICE", kDeviceTitleScale, GrayLevel::Black);
        canvas.draw_line(56, 96, 744, 96, GrayLevel::Black);
        for (int i = 0; i < 8; ++i) {
            const int y = 118 + i * 38;
            canvas.draw_text(56, y, kLabels[i], kDeviceRowScale, GrayLevel::DarkGray);
            canvas.draw_text(280, y, rows[i], kDeviceRowScale, GrayLevel::Black);
        }
        canvas.draw_text(56, 424, "AI: BACK", kDeviceRowScale, GrayLevel::Black);
        canvas.draw_text(500, 424, "AI 2s: POWER", kDeviceRowScale, GrayLevel::Black);
        canvas.draw_text(56, 456, "A LIGHT-DAY OF FACTS  /  INKSTICK", kDeviceFooterScale,
                         GrayLevel::DarkGray);
    }
}

// ----------------------------------------------------------------- DASHBOARD page

std::string formatTemperature(const SensorSnapshot &sensors, bool portrait)
{
    if (!sensors.sht_ok) return "N/A";
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), portrait ? "%.1f °C" : "%.1f°C",
                  static_cast<double>(sensors.temperature_c));
    return std::string(buffer);
}

std::string formatHumidity(const SensorSnapshot &sensors, bool portrait)
{
    if (!sensors.sht_ok) return "N/A";
    const int humidity = static_cast<int>(sensors.humidity_percent + 0.5F);
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), portrait ? "%d %%RH" : "%d%%RH", humidity);
    return std::string(buffer);
}

std::string formatBattery(const SensorSnapshot &sensors, bool portrait)
{
    if (!sensors.battery_ok) return "N/A";
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), portrait ? "%d %%" : "%d%%",
                  sensors.battery_percent);
    return std::string(buffer);
}

const char *formatPowerSource(const SensorSnapshot &sensors)
{
    if (!sensors.charger_ok || !sensors.external_power) return "";
    return "USB";
}

std::string formatDashboardFooter(const AppView &view)
{
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "REFRESH %d MIN  ·  %s",
                  view.time.refresh_minutes,
                  view.clock.sntp_synced ? "NTP SYNCED" : "NTP NOT SYNCED");
    return std::string(buffer);
}

std::string formatWeekDayLine(const ClockSnapshot &clock)
{
    if (!clock.valid) return "WEEK --  ·  DAY --";
    const int week = wall_clock::isoWeekNumber(clock.local.year, clock.local.month,
                                               clock.local.day);
    const int day = wall_clock::dayOfYear(clock.local.year, clock.local.month,
                                          clock.local.day);
    if (week <= 0 || day <= 0) return "WEEK --  ·  DAY --";
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "WEEK %d  ·  DAY %d", week, day);
    return std::string(buffer);
}

bool drawDashboardPage(Canvas &canvas, const AppView &view, bool portrait)
{
    if (!glyph_font_ready()) {
        ESP_LOGE(kTag, "DASHBOARD glyph atlas not initialized");
        return false;
    }
    const ClockSnapshot &clock = view.clock;
    const std::string offset = time_settings::formatOffset(view.time.utc_offset_minutes);

    char time_text[16];
    if (clock.valid) {
        std::snprintf(time_text, sizeof(time_text), "%02d:%02d", clock.local.hour,
                      clock.local.minute);
    } else {
        std::snprintf(time_text, sizeof(time_text), "--:--");
    }

    std::string date_text;
    if (clock.valid) {
        const int weekday = wall_clock::weekdayIndex(clock.local.year, clock.local.month,
                                                     clock.local.day);
        char buffer[96];
        if (portrait) {
            std::snprintf(buffer, sizeof(buffer), "%s  ·  %04d-%02d-%02d",
                          wall_clock::weekdayNameUpper(weekday), clock.local.year,
                          clock.local.month, clock.local.day);
        } else {
            std::snprintf(buffer, sizeof(buffer), "%s  ·  %04d-%02d-%02d  ·  %s",
                          wall_clock::weekdayNameUpper(weekday), clock.local.year,
                          clock.local.month, clock.local.day, offset.c_str());
        }
        date_text = buffer;
    } else if (portrait) {
        date_text = "--";
    } else {
        date_text = "--  ·  " + offset;
    }

    const std::string temperature = formatTemperature(view.sensors, portrait);
    const std::string humidity = formatHumidity(view.sensors, portrait);
    const std::string battery = formatBattery(view.sensors, portrait);
    const char *power_source = formatPowerSource(view.sensors);
    const std::string footer = formatDashboardFooter(view);
    const std::string week_day = formatWeekDayLine(clock);

    if (portrait) {
        glyph_draw_text(canvas, GlyphFont::BebasTimePort, 26, 60, time_text,
                        GrayLevel::White);
        glyph_draw_text(canvas, GlyphFont::Oswald18, 30, 260, date_text.c_str(),
                        GrayLevel::White);
        glyph_draw_text(canvas, GlyphFont::Oswald16, 30, 288, week_day.c_str(),
                        GrayLevel::LightGray);
        glyph_draw_text(canvas, GlyphFont::BebasValuePort, 28, 342, temperature.c_str(),
                        GrayLevel::White);
        glyph_draw_text(canvas, GlyphFont::BebasValuePort, 28, 484, humidity.c_str(),
                        GrayLevel::White);
        glyph_draw_text(canvas, GlyphFont::BebasValuePort, 28, 628, battery.c_str(),
                        GrayLevel::White);
        if (power_source[0] != '\0') {
            const int width = glyph_text_width(GlyphFont::Oswald16, power_source);
            glyph_draw_text(canvas, GlyphFont::Oswald16, 450 - width, 617, power_source,
                            GrayLevel::LightGray);
        }
        const int footer_width = glyph_text_width(GlyphFont::Oswald12, footer.c_str());
        glyph_draw_text(canvas, GlyphFont::Oswald12, 450 - footer_width, 758,
                        footer.c_str(), GrayLevel::LightGray);
    } else {
        glyph_draw_text(canvas, GlyphFont::BebasTimeLand, 32, 46, time_text,
                        GrayLevel::White);
        glyph_draw_text(canvas, GlyphFont::Oswald16, 38, 264, date_text.c_str(),
                        GrayLevel::LightGray);
        glyph_draw_text(canvas, GlyphFont::BebasValueLand, 36, 332, temperature.c_str(),
                        GrayLevel::White);
        glyph_draw_text(canvas, GlyphFont::BebasValueLand, 300, 332, humidity.c_str(),
                        GrayLevel::White);
        glyph_draw_text(canvas, GlyphFont::BebasValueLand, 566, 332, battery.c_str(),
                        GrayLevel::White);
        if (power_source[0] != '\0') {
            const int width = glyph_text_width(GlyphFont::Oswald12, power_source);
            glyph_draw_text(canvas, GlyphFont::Oswald12, 766 - width, 320, power_source,
                            GrayLevel::LightGray);
        }
        const int footer_width = glyph_text_width(GlyphFont::Oswald12, footer.c_str());
        glyph_draw_text(canvas, GlyphFont::Oswald12, 766 - footer_width, 432,
                        footer.c_str(), GrayLevel::LightGray);
    }
    return true;
}

// --------------------------------------------------------------- WIFI page

struct QrContext {
    Canvas *canvas;
    int x;
    int y;
    int scale;
};

void qrDisplayCallback(esp_qrcode_handle_t qr, void *user_data)
{
    auto *ctx = static_cast<QrContext *>(user_data);
    const int size = esp_qrcode_get_size(qr);
    const int side = (size + 4) * ctx->scale;
    ctx->canvas->fill_rect(ctx->x, ctx->y, side, side, GrayLevel::White);
    for (int my = 0; my < size; ++my) {
        for (int mx = 0; mx < size; ++mx) {
            if (esp_qrcode_get_module(qr, mx, my)) {
                ctx->canvas->fill_rect(ctx->x + (mx + 2) * ctx->scale,
                                       ctx->y + (my + 2) * ctx->scale, ctx->scale,
                                       ctx->scale, GrayLevel::Black);
            }
        }
    }
}

bool drawQr(Canvas &canvas, int x, int y, int scale, const char *text)
{
    QrContext ctx{&canvas, x, y, scale};
    // Equivalent to ESP_QRCODE_CONFIG_DEFAULT() but avoids the C-only
    // designated initializer so this file stays clean C++17 on host clang.
    esp_qrcode_config_t cfg{};
    cfg.max_qrcode_version = kQrMaxVersion;
    cfg.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
    cfg.display_func_with_cb = qrDisplayCallback;
    cfg.user_data = &ctx;
    const esp_err_t err = esp_qrcode_generate(&cfg, text);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "QR generation failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

// All positions on the dynamic WIFI page; one drawing path handles both
// orientations so geometry and status formatting cannot drift apart.
struct WifiMetrics {
    bool portrait;
    int margin;
    int title_y;
    int line_y;
    int line_right;
    int status_y;
    int setup_title_y;
    int qr_x;
    int qr_y;
    int step_x;
    int step1_y;
    int step2_y;
    int step3_y;
    int password_y;
    int list_ssid_y;
    int list_ip_y;
    int error_y;
    int fail_body_y;
    int fail_line_step;
    int ai_y;
    int footer_y;
};

constexpr WifiMetrics makeWifiMetrics(bool portrait)
{
    WifiMetrics m{};
    m.portrait = portrait;
    if (portrait) {
        m.margin = 40;
        m.title_y = 40;
        m.line_y = 98;
        m.line_right = 440;
        m.status_y = 118;
        m.setup_title_y = 110;
        m.qr_x = 140;
        m.qr_y = 150;
        m.step_x = 40;
        m.step1_y = 380;
        m.step2_y = 418;
        m.step3_y = 456;
        m.password_y = 512;
        m.list_ssid_y = 164;
        m.list_ip_y = 220;
        m.error_y = 290;
        m.fail_body_y = 300;
        m.fail_line_step = 40;
        m.ai_y = 690;
        m.footer_y = 742;
    } else {
        m.margin = 56;
        m.title_y = 38;
        m.line_y = 96;
        m.line_right = 744;
        m.status_y = 116;
        m.setup_title_y = 104;
        m.qr_x = 56;
        m.qr_y = 136;
        m.step_x = 300;
        m.step1_y = 150;
        m.step2_y = 190;
        m.step3_y = 230;
        m.password_y = 292;
        m.list_ssid_y = 158;
        m.list_ip_y = 194;
        m.error_y = 212;
        m.fail_body_y = 260;
        m.fail_line_step = 40;
        m.ai_y = 428;
        m.footer_y = 456;
    }
    return m;
}

constexpr WifiMetrics kWifiLandscape = makeWifiMetrics(false);
constexpr WifiMetrics kWifiPortrait = makeWifiMetrics(true);

// --------------------------------------------------------------- TIME SETUP

bool drawTimeSetupPage(Canvas &canvas, const AppView &view, bool portrait)
{
    const WifiMetrics &metrics = portrait ? kWifiPortrait : kWifiLandscape;
    canvas.clear(GrayLevel::White);
    canvas.draw_text(metrics.margin, metrics.title_y, "TIME", kWifiTitleScale,
                     GrayLevel::Black);
    canvas.draw_line(metrics.margin, metrics.line_y, metrics.line_right, metrics.line_y,
                     GrayLevel::Black);

    if (!view.time_setup.active) {
        const std::string &error = view.time_setup.error;
        const char *status = error.empty() ? kWifiErrorSetup : error.c_str();
        canvas.draw_text(metrics.margin, metrics.status_y, status, kWifiBodyScale,
                         GrayLevel::DarkGray);
        canvas.draw_text(metrics.margin, metrics.ai_y, "AI: BACK", kWifiBodyScale,
                         GrayLevel::Black);
        canvas.draw_text(metrics.margin, metrics.footer_y, "INKSTICK / TIME",
                         kWifiFooterScale, GrayLevel::DarkGray);
        return true;
    }

    canvas.draw_text(metrics.margin, metrics.setup_title_y, "TIME SETUP",
                     kWifiSetupTitleScale, GrayLevel::Black);
    const char *ap_ssid =
        view.time_setup.ap_ssid.empty() ? kFallbackApSsid : view.time_setup.ap_ssid.c_str();
    char qr_text[96];
    std::snprintf(qr_text, sizeof(qr_text), "WIFI:T:WPA;S:%s;P:%s;;", ap_ssid,
                  kWifiSetupPassword);
    if (!drawQr(canvas, metrics.qr_x, metrics.qr_y, kQrScale, qr_text)) {
        return false;
    }

    char join_line[64];
    std::snprintf(join_line, sizeof(join_line), "1  JOIN  %s", ap_ssid);
    char open_line[64];
    std::snprintf(open_line, sizeof(open_line), "2  OPEN  %s", kWifiSetupHost);
    char password_line[48];
    std::snprintf(password_line, sizeof(password_line), "PASSWORD  %s",
                  kWifiSetupPassword);

    canvas.draw_text(metrics.step_x, metrics.step1_y, join_line, kWifiBodyScale,
                     GrayLevel::Black);
    canvas.draw_text(metrics.step_x, metrics.step2_y, open_line, kWifiBodyScale,
                     GrayLevel::Black);
    canvas.draw_text(metrics.step_x, metrics.step3_y, "3  SET TIME", kWifiBodyScale,
                     GrayLevel::Black);
    canvas.draw_text(metrics.step_x, metrics.password_y, password_line, kWifiBodyScale,
                     GrayLevel::DarkGray);
    canvas.draw_text(metrics.margin, metrics.ai_y, "AI: CANCEL", kWifiBodyScale,
                     GrayLevel::Black);
    canvas.draw_text(metrics.margin, metrics.footer_y, "INKSTICK / TIME",
                     kWifiFooterScale, GrayLevel::DarkGray);
    return true;
}

void drawWifiListRow(Canvas &canvas, const WifiMetrics &metrics, const char *label,
                     int label_y, const char *value)
{
    if (metrics.portrait) {
        canvas.draw_text(metrics.margin, label_y, label, kWifiLabelScale,
                         GrayLevel::DarkGray);
        canvas.draw_text(metrics.margin, label_y + kPortraitValueOffset, value,
                         kWifiBodyScale, GrayLevel::Black);
    } else {
        // Left-align landscape values at column 6 ("SSID  x" / "IP    x"),
        // matching the old utility page layout.
        char line[96];
        std::snprintf(line, sizeof(line), "%-6s%s", label, value);
        canvas.draw_text(metrics.margin, label_y, line, kWifiBodyScale, GrayLevel::Black);
    }
}

void drawWifiButton(Canvas &canvas, const Rect &rect, const char *label)
{
    canvas.fill_rect(rect.x, rect.y, rect.w, rect.h, GrayLevel::Black);
    const int text_height = static_cast<int>(kFontHeight) * kButtonTextScale;
    const int text_y = rect.y + (rect.h - text_height) / 2;
    canvas.draw_text(rect.x + kButtonTextInsetX, text_y, label, kButtonTextScale,
                     GrayLevel::White);
}

bool drawWifiPage(Canvas &canvas, const AppView &view, bool portrait)
{
    const WifiMetrics &metrics = portrait ? kWifiPortrait : kWifiLandscape;
    const WifiInfo &wifi = view.wifi;

    canvas.clear(GrayLevel::White);
    canvas.draw_text(metrics.margin, metrics.title_y, "WIFI", kWifiTitleScale,
                     GrayLevel::Black);
    canvas.draw_line(metrics.margin, metrics.line_y, metrics.line_right, metrics.line_y,
                     GrayLevel::Black);

    if (wifi.phase == WifiPhase::Setup) {
        // SoftAP/portal is active: QR to join the AP, then the three steps on
        // the phone. ap_ssid is the SoftAP SSID (never the STA target SSID).
        canvas.draw_text(metrics.margin, metrics.setup_title_y, "WIFI SETUP",
                         kWifiSetupTitleScale, GrayLevel::Black);
        const char *ap_ssid = wifi.ap_ssid.empty() ? kFallbackApSsid : wifi.ap_ssid.c_str();
        char qr_text[96];
        std::snprintf(qr_text, sizeof(qr_text), "WIFI:T:WPA;S:%s;P:%s;;", ap_ssid,
                      kWifiSetupPassword);
        if (!drawQr(canvas, metrics.qr_x, metrics.qr_y, kQrScale, qr_text)) {
            return false;
        }

        char join_line[64];
        std::snprintf(join_line, sizeof(join_line), "1  JOIN  %s", ap_ssid);
        char open_line[64];
        std::snprintf(open_line, sizeof(open_line), "2  OPEN  %s", kWifiSetupHost);
        char password_line[48];
        std::snprintf(password_line, sizeof(password_line), "PASSWORD  %s",
                      kWifiSetupPassword);

        canvas.draw_text(metrics.step_x, metrics.step1_y, join_line, kWifiBodyScale,
                         GrayLevel::Black);
        canvas.draw_text(metrics.step_x, metrics.step2_y, open_line, kWifiBodyScale,
                         GrayLevel::Black);
        canvas.draw_text(metrics.step_x, metrics.step3_y, "3  PICK YOUR NETWORK",
                         kWifiBodyScale, GrayLevel::Black);
        canvas.draw_text(metrics.step_x, metrics.password_y, password_line, kWifiBodyScale,
                         GrayLevel::DarkGray);
    } else if (wifi.phase == WifiPhase::Failed) {
        // Error page: no SSID, no IP, no buttons. Normalize the generic connect
        // failure to "COULD NOT CONNECT" + "CHECK PASSWORD"; other errors are
        // already short user-facing strings from the portal/state machine.
        const std::string &error = wifi.error;
        const bool connect_failure = error.empty() || error == kWifiErrorConnect;
        const char *status = connect_failure ? kWifiErrorConnect : error.c_str();
        canvas.draw_text(metrics.margin, metrics.status_y, status, kWifiBodyScale,
                         GrayLevel::DarkGray);

        char retry_line[64];
        std::snprintf(retry_line, sizeof(retry_line), "OPEN  %s", kWifiSetupHost);
        int y = metrics.fail_body_y;
        if (connect_failure) {
            canvas.draw_text(metrics.margin, y, "CHECK PASSWORD", kWifiBodyScale,
                             GrayLevel::Black);
            y += metrics.fail_line_step;
        }
        if (metrics.portrait) {
            canvas.draw_text(metrics.margin, y, retry_line, kWifiBodyScale,
                             GrayLevel::Black);
            canvas.draw_text(metrics.margin, y + metrics.fail_line_step, "TO RETRY",
                             kWifiBodyScale, GrayLevel::Black);
        } else {
            char retry_full[80];
            std::snprintf(retry_full, sizeof(retry_full), "OPEN  %s TO RETRY",
                          kWifiSetupHost);
            canvas.draw_text(metrics.margin, y, retry_full, kWifiBodyScale,
                             GrayLevel::Black);
        }
    } else {
        canvas.draw_text(metrics.margin, metrics.status_y,
                         wifiPageStatusText(wifi.phase), kWifiBodyScale,
                         GrayLevel::DarkGray);

        if (wifiShowsSsid(wifi.phase) && !wifi.ssid.empty()) {
            drawWifiListRow(canvas, metrics, "SSID", metrics.list_ssid_y,
                            wifi.ssid.c_str());
        }
        if (wifiShowsIp(wifi.phase) && !wifi.ip.empty()) {
            drawWifiListRow(canvas, metrics, "IP", metrics.list_ip_y, wifi.ip.c_str());
        }
        // Non-Failed phases carry user-visible errors too (e.g. NVS erase
        // failure after FORGET, or SET UP failing because the AP could not
        // start); show them below the list rows, above the buttons.
        if (!wifi.error.empty()) {
            canvas.draw_text(metrics.margin, metrics.error_y, wifi.error.c_str(),
                             kWifiBodyScale, GrayLevel::Black);
        }

        // The renderer and hit-testing share wifiButtonRect(); inactive slots
        // (label == nullptr) are neither drawn nor tappable.
        for (int slot = 0; slot < kMaxWifiButtons; ++slot) {
            const char *label = wifiButtonLabel(wifi.phase, slot);
            if (label == nullptr) {
                continue;
            }
            drawWifiButton(canvas, wifiButtonRect(view.layout, slot), label);
        }
    }

    canvas.draw_text(metrics.margin, metrics.ai_y, wifiAiHint(wifi), kWifiBodyScale,
                     GrayLevel::Black);
    canvas.draw_text(metrics.margin, metrics.footer_y, "INKSTICK / WIFI",
                     kWifiFooterScale, GrayLevel::DarkGray);
    return true;
}

// --------------------------------------------------------------- refresh mode

bool screenUsesGray4(Screen screen)
{
    switch (screen) {
    case Screen::Wifi:
    case Screen::Device:
    case Screen::TimeSetup:
        return false;
    case Screen::Menu:
    case Screen::LightDay:
    case Screen::Dashboard:
    case Screen::Settings:
    case Screen::About:
    case Screen::PowerMenu:
    case Screen::PowerOffConfirm:
    case Screen::Sleeping:
    case Screen::PoweredOff:
        return true;
    }
    return true;
}

}  // namespace

UiRenderer::UiRenderer(UiDisplay &display) : display_(display)
{
}

const char *UiRenderer::lastRefreshMode() const
{
    return display_.lastRefreshMode();
}

bool UiRenderer::render(const AppView &view)
{
    uint8_t *logical_buffer = display_.logicalBuffer();
    Canvas *panel = display_.panelCanvas();
    if (logical_buffer == nullptr) {
        ESP_LOGE(kTag, "Logical framebuffer unavailable for %s", screenName(view.screen));
        return false;
    }
    if (panel == nullptr || panel->data() == nullptr || panel->width() != kPanelWidth ||
        panel->height() != kPanelHeight || panel->stride() != kPanelStride) {
        ESP_LOGE(kTag, "Panel canvas unavailable or not 800x480/stride 200");
        return false;
    }
    if (!isKnownLayout(view.layout)) {
        ESP_LOGE(kTag, "Unknown layout for %s", screenName(view.screen));
        return false;
    }

    const bool portrait = isPortrait(view.layout);
    const int logical_width = portrait ? 480 : 800;
    const int logical_height = portrait ? 800 : 480;

    bool painted = false;
    switch (view.screen) {
    case Screen::Menu:
        painted = renderMenu(view, logical_width, logical_height, portrait);
        break;
    case Screen::LightDay:
        painted = renderLightDay(view, logical_width, logical_height, portrait);
        break;
    case Screen::Settings:
        painted = renderSettings(view, logical_width, logical_height, portrait);
        break;
    case Screen::Dashboard:
        painted = renderDashboard(view, logical_width, logical_height, portrait);
        break;
    case Screen::TimeSetup:
        painted = renderTimeSetup(view, logical_width, logical_height, portrait);
        break;
    case Screen::Wifi:
        painted = renderWifi(view, logical_width, logical_height, portrait);
        break;
    case Screen::Device:
        painted = renderDevice(view, logical_width, logical_height, portrait);
        break;
    case Screen::About:
        painted = renderAbout(view, logical_width, logical_height, portrait);
        break;
    case Screen::PowerMenu:
        painted = renderPowerMenu(view, logical_width, logical_height, portrait);
        break;
    case Screen::PowerOffConfirm:
        painted = renderPowerOffConfirm(view, logical_width, logical_height, portrait);
        break;
    case Screen::Sleeping:
        painted = renderSleepPage(view, logical_width, logical_height, portrait);
        break;
    case Screen::PoweredOff:
        painted = renderPoweredOffPage(view, logical_width, logical_height, portrait);
        break;
    default:
        ESP_LOGE(kTag, "Unknown screen %d", static_cast<int>(view.screen));
        return false;
    }
    if (!painted) {
        return false;
    }

    blitLogicalToDisplay(logical_buffer, view.layout, panel->data());

    const bool gray4 = screenUsesGray4(view.screen);
    if (!display_.refresh(gray4)) {
        ESP_LOGE(kTag, "Display refresh failed for %s / %s", screenName(view.screen),
                 layoutName(view.layout));
        return false;
    }
    return true;
}

// ----------------------------------------------------------------- menu / assets

bool UiRenderer::renderMenu(const AppView &view, int logical_width, int logical_height,
                            bool portrait)
{
    Canvas logical = makeLogicalCanvas(display_, logical_width, logical_height);
    const esp_err_t err = assets_menu(logical, view.menu_index, portrait);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "MENU frame failed: %s", esp_err_to_name(err));
        return false;
    }
    drawMenuStatus(logical, view, portrait);
    return true;
}

bool UiRenderer::renderLightDay(const AppView &view, int logical_width, int logical_height,
                                bool portrait)
{
    Canvas logical = makeLogicalCanvas(display_, logical_width, logical_height);
    const esp_err_t err =
        assets_deck(logical, view.deck_page, portrait, view.arrival_locked);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "A LIGHT-DAY frame failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool UiRenderer::renderSettings(const AppView &view, int logical_width, int logical_height,
                                bool portrait)
{
    Canvas logical = makeLogicalCanvas(display_, logical_width, logical_height);
    const esp_err_t err =
        assets_settings(logical, view.settings_index, portrait, view.sound_enabled);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "SETTINGS frame failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool UiRenderer::renderDashboard(const AppView &view, int logical_width,
                                 int logical_height, bool portrait)
{
    Canvas logical = makeLogicalCanvas(display_, logical_width, logical_height);
    const esp_err_t err = assets_dashboard(logical, portrait);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "DASHBOARD frame failed: %s", esp_err_to_name(err));
        return false;
    }
    if (!drawDashboardPage(logical, view, portrait)) {
        return false;
    }
    return true;
}

bool UiRenderer::renderTimeSetup(const AppView &view, int logical_width, int logical_height,
                                 bool portrait)
{
    Canvas logical = makeLogicalCanvas(display_, logical_width, logical_height);
    return drawTimeSetupPage(logical, view, portrait);
}

bool UiRenderer::renderWifi(const AppView &view, int logical_width, int logical_height,
                            bool portrait)
{
    Canvas logical = makeLogicalCanvas(display_, logical_width, logical_height);
    return drawWifiPage(logical, view, portrait);
}

bool UiRenderer::renderDevice(const AppView &view, int logical_width, int logical_height,
                              bool portrait)
{
    Canvas logical = makeLogicalCanvas(display_, logical_width, logical_height);
    drawDevicePage(logical, view, portrait);
    return true;
}

bool UiRenderer::renderAbout(const AppView &view, int logical_width, int logical_height,
                             bool portrait)
{
    (void)view;
    Canvas logical = makeLogicalCanvas(display_, logical_width, logical_height);
    const esp_err_t err = assets_about(logical, portrait);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "ABOUT frame failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool UiRenderer::renderPowerMenu(const AppView &view, int logical_width, int logical_height,
                                 bool portrait)
{
    Canvas logical = makeLogicalCanvas(display_, logical_width, logical_height);
    const esp_err_t err =
        assets_power_menu(logical, view.power_menu_index, portrait);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "POWER menu frame failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool UiRenderer::renderPowerOffConfirm(const AppView &view, int logical_width,
                                       int logical_height, bool portrait)
{
    Canvas logical = makeLogicalCanvas(display_, logical_width, logical_height);
    const esp_err_t err = assets_poweroff(logical, view.poweroff_index, portrait);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "POWER OFF? frame failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool UiRenderer::renderSleepPage(const AppView &view, int logical_width, int logical_height,
                                 bool portrait)
{
    (void)view;
    Canvas logical = makeLogicalCanvas(display_, logical_width, logical_height);
    const esp_err_t err = assets_sleep_page(logical, portrait);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "SLEEP page failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool UiRenderer::renderPoweredOffPage(const AppView &view, int logical_width,
                                      int logical_height, bool portrait)
{
    Canvas logical = makeLogicalCanvas(display_, logical_width, logical_height);
    const esp_err_t err =
        assets_poweroff_page(logical, view.poweroff_day, view.poweroff_variant, portrait);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "POWER OFF page failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}
