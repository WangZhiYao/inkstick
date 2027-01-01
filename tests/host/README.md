# Host tests (modules/ + main/)

These tests compile the pure modules and the `App` state machine of the
self-developed `modules/` on the host (no ESP-IDF and no hardware). ESP-IDF
adapters (`modules/app/esp_platform.cpp`, `modules/ui/esp_ui_display.cpp`,
`modules/clock/esp_clock.cpp`, `modules/wifi/wifi_esp.cpp`,
`modules/portal/portal_http.cpp`, `modules/portal/captive_dns_server.cpp`,
`main/app_main.cpp`) are not
compiled here; they are covered by `idf.py build` and
must be checked on-device.

Portal HTML templates live in `modules/portal/web/portal.html` and `modules/portal/web/time_portal.html`
(embedded via `EMBED_TXTFILES`); the JS tests below read those `.html` files directly.

> 架构不变量、改动同步矩阵与提交前门禁见 [ARCHITECTURE_STANDARDS.md](../../ARCHITECTURE_STANDARDS.md)（§3/§4/§5/§10）。

## Run everything

Requires `g++` / `gcc`, `node`, `python3`, and fetched `managed_components/` (`idf.py reconfigure`
or a prior `idf.py build`).

```bash
./tests/host/run_tests.sh
```

The script:
- runs `python3 tools/check_component_boundaries.py` first: it parses
  `modules/*/CMakeLists.txt`, `main/CMakeLists.txt`, and vendored
  `components/*/CMakeLists.txt` include dirs, then fails closed if any
  `modules/**` or `main/**` quoted include uses another component's header
  without declaring `REQUIRES`/`PRIV_REQUIRES`, uses another component's
  private header, or creates a dependency cycle (public headers may only
  expose public `REQUIRES` dependencies);
- exports a writable Zig cache (`ZIG_GLOBAL_CACHE_DIR`/`ZIG_LOCAL_CACHE_DIR`) and
  disables ccache (`CCACHE_DISABLE=1`);
- is **fail-closed**: every suite is explicitly listed in `EXPECTED_SUITES` and
  invoked directly (no `if [[ -f ... ]]` skips); a missing/renamed test or a
  suite-list/count mismatch fails the run; add/remove a suite in the registry,
  the explicit run calls, and the table below together;
- builds each suite with `-std=c++17 -Wall -Wextra -Werror` and shared
  `modules/*/include` flags for convenience (component boundaries are enforced
  separately by the check above; the IDF build remains the final authority on
  ESP-IDF/managed dependencies), including the real `Canvas`/`font`, the vendored
  qrcode C sources, and the real asset files. Before compiling, it runs
  `tools/pack_assets.py` to build the same INKA `assets.bin` image the firmware
  flashes to the `assets` partition, then embeds both that image and the raw
  `modules/assets/lightday.rle` / `ui.rle` / `dashboard_glyphs.bin` blobs (the raw
  blobs remain the independent expected-frame oracle for `test_assets` /
  `test_ui_renderer`; the partition adapter itself is IDF-only and verified by
  `idf.py build` + on-device logs);
- runs the Node portal-JS state-machine tests (`portal_js_test.mjs`,
  `time_portal_js_test.mjs`);
- writes temporary objects/binaries under `BUILD_DIR` (default
  `/tmp/inkstick-host-tests`). **This environment's `/tmp` can be ephemeral
  between shell invocations, so run the script as one command**; set
  `BUILD_DIR=$PWD/build/host-tests` if you want it to persist.

Suites (14 total):

| Suite | What it pins down |
| --- | --- |
| `test_app_event` | HAL input gate: Tap coords travel with the event, busy drops Tap/Refresh/nav during a refresh, coalescing, deep-sleep priority, `cancel_sleep` clears only the flag (queued orientation survives), `complete` safety net, `app_event_set_busy` epoch guard (queued input invalidated, new input dropped, orientation/clock/sleep survive), and `EnterDeepSleep` invalidating older queued Tap/Refresh/nav so they cannot replay on the POWER menu. Compiles the production `components/sticky_hal/app_event.cpp` against tiny FreeRTOS stubs. |
| `test_app` | Deep `App` with fake `AppPlatform`/`WifiService`/`Clock`: boot straight to DASHBOARD (input guard held during first paint), AI short → MENU, MENU/SETTINGS/WIFI/DEVICE/ABOUT navigation, **ABOUT `THE DECK` tap entry into A LIGHT-DAY and its `AI` back → ABOUT**, **DASHBOARD page refresh (valid minute bucket / invalid uptime bucket / NTP+offset changes)**, **unified setup portal entry (TIME default tab / WIFI default tab), time apply hook, cancel, saved grace → DASHBOARD, timeout, AP failure, WiFi-tab success from TIME setup, sleep cleanup**, sound toggle, hit boxes, arrival lock + unified bell, swipe/layout mapping, POWER menu/confirm defaults, POWER OFF/SLEEP ordering, sleep-page failure, stale-display input drop, orientation sync, WiFi actions, refresh retry/bookkeeping. |
| `test_ui_geometry` | Single-source geometry: MENU/SETTINGS(landscape 4-slot / portrait 6-slot)/POWER/POWER OFF?/WIFI hit boxes, `settingsVisibleRows()` + `settingsWindowStart()` (landscape 4-row / portrait 6-row bottom-anchored window), gap splitting, borders, panel↔logical mapping, 2bpp rotations, layout/orientation/swipe mapping. |
| `test_frame_store` | INKF header/offset/RLE validation, count up to 64 (including the old `offsets[64]` overflow), failure leaves previous store intact, malformed frames rejected. |
| `test_assets` | INKA image packing/parsing (index, bounds, CRC32, missing entry, bad magic/version, truncated entries), `assets_init_from_image()` atomic re-init and failure-preserves-loaded-frames, `assets_manifest.h` index mapping vs the real 52/52-frame blobs, DASHBOARD static shell (50/51), SLEEP footer gray-level readability invariant and semantic `assets_*()` APIs. |
| `test_ui_renderer` | `UiRenderer` with a fake `UiDisplay`: all screens/layouts, gray4 vs mono refresh modes, status strip, DEVICE valid/invalid time (`--`), **DASHBOARD golden frame (portrait 200px clock/date/`WEEK · DAY`, landscape 222px clock/date/timezone; sensors/battery/USB/refresh/NTP + invalid/N/A)**, **TIME SETUP QR/steps/error page**, WIFI Setup QR/`ap_ssid`, Connecting/Connected/Failed/Offline SSID/IP rules, non-Failed error rows, static asset composition. |
| `test_glyph_font` | `dashboard_glyphs.bin` parse via `glyph_font_init_from_atlas()`, idempotent re-init, invalid atlas keeps prior state, font widths, UTF-8 middle-dot/degree lookup, white/gray glyph drawing, unknown-glyph fallback, invalid font/text handling. |
| `test_time_settings` | TimeConfig defaults/validation (offset 15-min grid, NTP host rules, refresh options), `formatOffset`/`formatRefresh`, form parsing (missing/invalid/overflow/trim/optional NTP2). |
| `test_wall_clock` | Validity (RTC read, 2000-01-01 sentinel, legacy 2026-01-01..07 window, trust flag), configurable minute offsets (half-hour/west/rollovers), weekday + day-of-year + ISO week number (year-boundary cases), arrival lock, power-off day/night, MENU 5-min bucket + DASHBOARD configurable refresh bucket and invalid-time uptime fallback, offline-sentinel stays invalid. |
| `test_wifi_core` | Pure WiFi state machine: stored/pending/active credentials, boot/reconnect/post-drop 3 attempts, portal failure/save failure/start failure, cancel vs Connected race, stale GOT_IP/disconnect, connect-generation filtering, `ApplyStaConfig` failure retry, 180 s idle + 600 s hard cap, 20 s timeout, 1.5 s reconnect-ack fallback, reconnect/forget/shutdown transitions. |
| `test_portal_form` | Strict form parsing (exact keys, percent decoding, NUL/malformed rejection), SSID 1..32 / password 0 or 8..64, JSON escaping/status output. |
| `test_captive_dns` | DNS reply builder: A answer 192.168.4.1, AAAA/HTTPS NODATA, EDNS/NS/AR dropped, RD copy/RA, compression pointers, malformed/QR/opcode/QDCOUNT rejection. |
| `portal_js_test` | Extracts the `<script>` from `modules/portal/web/portal.html` and runs it in Node `vm` with fake DOM/fetch/clock: setup/connecting polling, connected stops, failed clears busy + retry, `/connect` error handling, scan error visibility, portal-gone, transient `/status` retries, tab links/placeholders/safety. |
| `time_portal_js_test` | Extracts the `<script>` from `modules/portal/web/time_portal.html` and runs it in Node `vm`: template placeholders/tabs/safety, custom `.pick` dropdown open/select/close, save → poll `/time/status` → `SAVED` locks form, apply error unlocks retry, POST/network errors, local NTP1 validation, optional NTP2, timeout/closed states, transient `/time/status` retries. |

## Manual pure-module compile

```bash
export ZIG_GLOBAL_CACHE_DIR=/tmp/zig-cache ZIG_LOCAL_CACHE_DIR=/tmp/zig-cache CCACHE_DISABLE=1
g++ -std=c++17 -Wall -Wextra -Werror -I tests/host/stubs -I modules/clock/include \
  tests/host/test_wall_clock.cpp modules/clock/wall_clock.cpp -o /tmp/test_wall_clock && /tmp/test_wall_clock
```

`tests/host/stubs/` contains C/C++ dual-compatible `esp_err.h` / `esp_log.h` and
tiny FreeRTOS stubs for `app_event`. `/tmp` is ephemeral per bash invocation in
this environment, so compile + run in one command.

## Renderer / assets / qrcode manual build

`assets.cpp` expects the RLE blobs as linker symbols and `glyph_font.cpp`
expects `dashboard_glyphs.bin`. Create objects from copies named exactly
`lightday.rle`, `ui.rle` and `dashboard_glyphs.bin`:

```bash
mkdir -p /tmp/inkstick-host-assets
cp modules/assets/lightday.rle modules/assets/ui.rle modules/assets/dashboard_glyphs.bin /tmp/inkstick-host-assets/
(cd /tmp/inkstick-host-assets && ld -r -b binary -o lightday_blob.o lightday.rle && ld -r -b binary -o ui_blob.o ui.rle && ld -r -b binary -o dashboard_glyphs_blob.o dashboard_glyphs.bin)
```

The vendored qrcode is C and `esp_qrcode_main.c` lacks `<stdlib.h>` on GCC 16, so
compile it separately with `-include stdlib.h` (as `run_tests.sh` does):

```bash
for f in qrcodegen esp_qrcode_wrapper esp_qrcode_main; do
  gcc -std=c11 -Wall -Wextra -Werror -include stdlib.h -I tests/host/stubs \
    -I managed_components/espressif__qrcode/include -I managed_components/espressif__qrcode \
    -c managed_components/espressif__qrcode/$f.c -o /tmp/$f.o
done
g++ -std=c++17 -Wall -Wextra -Werror -I tests/host/stubs \
  -I components/sticky_hal/ui -I managed_components/espressif__qrcode/include \
  -I modules/core/include -I modules/clock/include \
  -I modules/assets/include -I modules/ui/include \
  tests/host/test_ui_renderer.cpp modules/ui/ui_renderer.cpp modules/ui/ui_geometry.cpp \
  modules/assets/assets.cpp modules/assets/frame_store.cpp modules/assets/glyph_font.cpp \
  modules/clock/wall_clock.cpp modules/clock/time_settings.cpp \
  modules/core/portal_form.cpp \
  components/sticky_hal/ui/canvas.cpp components/sticky_hal/ui/font.cpp \
  /tmp/qrcodegen.o /tmp/esp_qrcode_wrapper.o /tmp/esp_qrcode_main.o \
  /tmp/inkstick-host-assets/lightday_blob.o /tmp/inkstick-host-assets/ui_blob.o \
  /tmp/inkstick-host-assets/dashboard_glyphs_blob.o \
  -o /tmp/test_ui_renderer && /tmp/test_ui_renderer
```

## Portal JS test

```bash
node tests/host/portal_js_test.mjs
node tests/host/time_portal_js_test.mjs
```

The templates are `modules/portal/web/portal.html` / `modules/portal/web/time_portal.html`; embedding and
placeholder rules are in [modules/portal/web/README.md](../../modules/portal/web/README.md). The
`EMBED_TXTFILES` linker symbols are covered by `idf.py build` (host tests do not link
the HTML blobs).

## Not covered here

- Real I2C/SPI/GT911/IMU/PCF8563/BQ27220 timing and electrical behavior.
- Real ESP-IDF WiFi association, SoftAP/DHCP, captive DNS socket, SNTP/RTC/NVS
  flash persistence, deep sleep / power latch sequencing.
- ESP-only adapter wiring: `wifi_esp.cpp` (`pending_connects` / `event_generation`
  lockstep with `WifiCore`, queue-full submit, `config_failed` mapping) and the
  `/scan` + `/connect` HTTP handlers are covered by `idf.py build` and code
  review, not by host tests (the pure `wifi_core` behavior and the portal JS are
  tested). Likewise the App↔`app_event` seam is tested separately (HAL epoch
  tests + App fake tests) rather than in one end-to-end host harness.
- The final `idf.py build` (run separately; it must stay green).
