#!/usr/bin/env bash
# Host test runner for the pure/host-compilable parts of modules/ + main/.
# Does NOT require ESP-IDF; see tests/host/README.md for the compile model.
# Fail-closed: every suite is explicitly registered below and checked against
# EXPECTED_SUITES; deleting/renaming a test aborts instead of silently skipping.
set -euo pipefail

cd "$(dirname "$0")/../.."

# Component boundary check (fail-closed): parses modules/*/CMakeLists.txt and
# main/CMakeLists.txt and fails if a source/public header includes another
# component's header without declaring REQUIRES / PRIV_REQUIRES, uses another
# component's private header, or introduces a dependency cycle.
echo "== component boundaries =="
python3 tools/check_component_boundaries.py

export ZIG_GLOBAL_CACHE_DIR="${ZIG_GLOBAL_CACHE_DIR:-/tmp/zig-cache}"
export ZIG_LOCAL_CACHE_DIR="${ZIG_LOCAL_CACHE_DIR:-/tmp/zig-cache}"
export CCACHE_DISABLE=1

CXX="${CXX:-g++}"
CC="${CC:-gcc}"
BUILD_DIR="${BUILD_DIR:-/tmp/inkstick-host-tests}"
mkdir -p "$BUILD_DIR"
rm -f "$BUILD_DIR"/*.o "$BUILD_DIR"/*.out 2>/dev/null || true

BASE_FLAGS=(
    -std=c++17 -Wall -Wextra -Werror
    -I tests/host/stubs
    -I modules/core/include
    -I modules/clock/include
    -I modules/portal/include
    -I modules/wifi/include
    -I modules/assets/include
    -I modules/ui/include
    -I modules/sound/include
    -I modules/app/include
)
UI_INCLUDES=(-I components/sticky_hal/ui)
ASSET_DIR="$BUILD_DIR/assets"
mkdir -p "$ASSET_DIR"
cp modules/assets/lightday.rle modules/assets/ui.rle \
    modules/assets/dashboard_glyphs.bin "$ASSET_DIR/"
python3 tools/pack_assets.py \
    --output "$ASSET_DIR/assets.bin" \
    --max-size 0x1000000 \
    --deck modules/assets/lightday.rle \
    --ui modules/assets/ui.rle \
    --glyphs modules/assets/dashboard_glyphs.bin
(
    cd "$ASSET_DIR"
    ld -r -b binary -o lightday_blob.o lightday.rle
    ld -r -b binary -o ui_blob.o ui.rle
    ld -r -b binary -o dashboard_glyphs_blob.o dashboard_glyphs.bin
    ld -r -b binary -o assets_blob.o assets.bin
)
ASSET_OBJS=("$ASSET_DIR/lightday_blob.o" "$ASSET_DIR/ui_blob.o")
ASSETS_BLOB_OBJ="$ASSET_DIR/assets_blob.o"
GLYPH_BLOB_OBJ="$ASSET_DIR/dashboard_glyphs_blob.o"

QRCODE_INCLUDE=(-I managed_components/espressif__qrcode/include)
QRCODE_DIR="managed_components/espressif__qrcode"
QRCODE_SRCS=(
    "$QRCODE_DIR/qrcodegen.c"
    "$QRCODE_DIR/esp_qrcode_wrapper.c"
    "$QRCODE_DIR/esp_qrcode_main.c"
)
for src in "${QRCODE_SRCS[@]}"; do
    if [[ ! -f "$src" ]]; then
        echo "error: missing $src" >&2
        echo "hint: run 'idf.py reconfigure' (or 'idf.py build') once to fetch managed_components" >&2
        exit 1
    fi
done
QRCODE_OBJS=()
mkdir -p "$BUILD_DIR/qrcode"
for src in "${QRCODE_SRCS[@]}"; do
    # Vendored qrcode is C; compile separately. -include stdlib.h works
    # around esp_qrcode_main.c missing <stdlib.h> on GCC 16.
    obj="$BUILD_DIR/qrcode/$(basename "${src%.c}").o"
    "$CC" -std=c11 -Wall -Wextra -Werror -include stdlib.h \
        -I tests/host/stubs -I "$QRCODE_DIR/include" \
        -I "$QRCODE_DIR" -c "$src" -o "$obj"
    QRCODE_OBJS+=("$obj")
done
CANVAS_SRCS=(components/sticky_hal/ui/canvas.cpp components/sticky_hal/ui/font.cpp)

# Explicit registry: add/remove a suite here, in the run calls below, and in
# tests/host/README.md. Order does not matter; the executed set must match.
EXPECTED_SUITES=(
    test_app_event
    test_wall_clock
    test_ui_geometry
    test_app
    test_frame_store
    test_assets
    test_ui_renderer
    test_glyph_font
    test_time_settings
    test_wifi_core
    test_portal_form
    test_captive_dns
    portal_js_test
    time_portal_js_test
)
SUITES_RUN=()

run_case() {
    local name="$1"
    shift
    echo "== $name =="
    "$CXX" "${BASE_FLAGS[@]}" "$@" -o "$BUILD_DIR/$name.out"
    "$BUILD_DIR/$name.out"
    SUITES_RUN+=("$name")
}

run_node_case() {
    local name="$1"
    local script="$2"
    echo "== $name =="
    node "$script"
    SUITES_RUN+=("$name")
}

run_case test_app_event \
    tests/host/test_app_event.cpp components/sticky_hal/app_event.cpp \
    -I components/sticky_hal

run_case test_wall_clock tests/host/test_wall_clock.cpp modules/clock/wall_clock.cpp

run_case test_ui_geometry tests/host/test_ui_geometry.cpp modules/ui/ui_geometry.cpp

run_case test_app tests/host/test_app.cpp modules/app/app.cpp \
    modules/ui/ui_geometry.cpp modules/clock/wall_clock.cpp \
    modules/clock/time_settings.cpp modules/core/portal_form.cpp

run_case test_frame_store "${UI_INCLUDES[@]}" \
    tests/host/test_frame_store.cpp modules/assets/frame_store.cpp \
    "${CANVAS_SRCS[@]}" "${ASSET_OBJS[@]}"

run_case test_assets "${UI_INCLUDES[@]}" \
    tests/host/test_assets.cpp modules/assets/assets.cpp \
    modules/assets/assets_image.cpp \
    modules/assets/glyph_font.cpp \
    modules/assets/frame_store.cpp \
    "${CANVAS_SRCS[@]}" "${ASSET_OBJS[@]}" "$ASSETS_BLOB_OBJ"

run_case test_ui_renderer "${UI_INCLUDES[@]}" "${QRCODE_INCLUDE[@]}" \
    tests/host/test_ui_renderer.cpp modules/ui/ui_renderer.cpp \
    modules/ui/ui_geometry.cpp modules/assets/assets.cpp \
    modules/assets/assets_image.cpp \
    modules/assets/frame_store.cpp modules/assets/glyph_font.cpp \
    modules/clock/wall_clock.cpp modules/clock/time_settings.cpp \
    modules/core/portal_form.cpp \
    "${CANVAS_SRCS[@]}" "${QRCODE_OBJS[@]}" "${ASSET_OBJS[@]}" "$ASSETS_BLOB_OBJ"

run_case test_glyph_font "${UI_INCLUDES[@]}" \
    tests/host/test_glyph_font.cpp modules/assets/glyph_font.cpp \
    "${CANVAS_SRCS[@]}" "$GLYPH_BLOB_OBJ"

run_case test_time_settings tests/host/test_time_settings.cpp \
    modules/clock/time_settings.cpp modules/core/portal_form.cpp

run_case test_wifi_core tests/host/test_wifi_core.cpp modules/wifi/wifi_core.cpp

run_case test_portal_form tests/host/test_portal_form.cpp \
    modules/core/portal_form.cpp

run_case test_captive_dns tests/host/test_captive_dns.cpp \
    modules/portal/captive_dns.cpp

run_node_case portal_js_test tests/host/portal_js_test.mjs
run_node_case time_portal_js_test tests/host/time_portal_js_test.mjs

# Fail closed: verify the exact suite set and count, not just a running total.
exp_count="${#EXPECTED_SUITES[@]}"
got_count="${#SUITES_RUN[@]}"
expected_list="$(printf '%s\n' "${EXPECTED_SUITES[@]}" | sort)"
actual_list="$(printf '%s\n' "${SUITES_RUN[@]}" | sort)"
if [[ "$exp_count" -ne "$got_count" || "$expected_list" != "$actual_list" ]]; then
    echo "ERROR: host test suite registry mismatch." >&2
    echo "  expected ($exp_count): ${EXPECTED_SUITES[*]}" >&2
    echo "  ran      ($got_count): ${SUITES_RUN[*]}" >&2
    echo "  Update EXPECTED_SUITES and the explicit run calls together." >&2
    exit 1
fi

echo "All host tests passed (${got_count} suites)."
