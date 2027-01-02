#!/usr/bin/env bash
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
build="${KATMED_P7_BUILD_DIR:-$repo/build-p7-touch-store}"
lvgl_source="${KATMED_HOST_LVGL_SOURCE:-$repo/firmware/build-a61-c3/katmed-overrides/lvgl__lvgl}"
tools="$(bash "$repo/tools/idf_env.sh" --tools-dir)"
"$tools/bootstrap/bin/cmake" -S "$repo/firmware/components/katmed_ui/host" \
    -B "$build" -G Ninja -DCMAKE_MAKE_PROGRAM="$tools/bootstrap/bin/ninja" \
    -DKATMED_UI_HOST_LVGL_SOURCE="$lvgl_source" \
    -DKATMED_UI_HOST_LVGL_ONLY=ON -DKATMED_UI_HOST_MEM34=OFF \
    -DCMAKE_C_COMPILER=/usr/bin/gcc -DCMAKE_CXX_COMPILER=/usr/bin/g++ >/dev/null
"$tools/bootstrap/bin/cmake" --build "$build" --target lvgl -j 4 >/dev/null
out="$(mktemp -d "$build/touch-store.XXXXXXXX")"
trap 'rm -rf "$out"' EXIT
flags=(-std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -Wno-unused-variable
    -ffunction-sections -fdata-sections
    "-DLV_CONF_PATH=\"$repo/firmware/components/katmed_images/host/lv_conf.h\""
    -DLV_KCONFIG_IGNORE -DLV_LVGL_H_INCLUDE_SIMPLE
    "-I$repo/tests/host_store/stubs" "-I$repo/tests/host_main/stubs"
    "-I$repo/firmware/components/board/include"
    "-I$repo/firmware/components/katmed_ui/include"
    "-I$repo/firmware/components/katmed_config_bridge/include"
    "-I$repo/firmware/components/katmed_reset/include"
    "-I$repo/firmware/components/katmed_acme/include"
    "-I$repo/firmware/components/katmed_web/include"
    "-I$repo/firmware/components/katmed_core/include"
    "-I$repo/firmware/components/katmed_store/include"
    "-I$repo/firmware/components/katmed_mesh/include"
    "-I$repo/firmware/components/katmed_time/include"
    "-I$repo/firmware/components/katmed_images/include"
    "-I$repo/firmware/components/katmed_security/include"
    "-I$repo/firmware/components/katmed_import/include"
    "-I$repo/firmware/main"
    "-I$lvgl_source")
cc "${flags[@]}" -c "$repo/tests/host_p7_integration/check_touch_store.c" -o "$out/repro.o"
cc "${flags[@]}" -c "$repo/firmware/components/board/board_touch_buffer.c" -o "$out/buffer.o"
cc "${flags[@]}" -c "$repo/firmware/components/katmed_time/katmed_time.c" -o "$out/time.o"
c++ -std=c++17 -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
    -I"$repo/firmware/components/katmed_core/include" \
    -I"$repo/firmware/components/katmed_store/include" \
    -c "$repo/firmware/components/katmed_store/katmed_store.cpp" -o "$out/store.o"
c++ -std=c++17 -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
    "-I$repo/firmware/components/katmed_core/include" \
    -c "$repo/firmware/components/katmed_core/katmed_core.cpp" -o "$out/core.o"
ui_objects=()
for source in ui navigation clock_view morse i18n_catalog i18n_date \
    katmed_font_10 katmed_font_12 katmed_font_14 katmed_font_26 katmed_font_i18n_12 katmed_font_i18n_14; do
    object="$out/$source.o"
    cc "${flags[@]}" -c "$repo/firmware/components/katmed_ui/$source.c" -o "$object"
    ui_objects+=("$object")
done
g++ -Wl,--gc-sections "$out/repro.o" "$out/buffer.o" "$out/time.o" \
    "$out/store.o" "$out/core.o" "${ui_objects[@]}" \
    "$build/lvgl/liblvgl.a" -lm -lz -o "$out/repro"
ulimit -c 0
"$out/repro"
