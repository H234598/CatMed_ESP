#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
fw="$repo_root/firmware"
components="$fw/components"
test_dir="$repo_root/tests/host_runtime_metrics"
lvgl="${KATMED_HOST_LVGL_SOURCE:-$fw/build-c3/katmed-overrides/lvgl__lvgl}"
lvgl_library="${KATMED_HOST_LVGL_LIBRARY:-$repo_root/build-ci-ui/lvgl/liblvgl.a}"
lv_conf="${KATMED_HOST_LVGL_CONF:-$components/katmed_ui/host/lv_conf_34k.h}"
if [[ ! -r "$lvgl/lvgl.h" || ! -r "$lvgl_library" || ! -r "$lv_conf" ]]; then
    echo "Provide the LVGL headers and matching MEM34 host library from the UI host build." >&2
    exit 1
fi

temp_root="$(cd -- "${TMPDIR:-/tmp}" && pwd -P)"
out="$(mktemp -d "$temp_root/katmed-main-runtime-XXXXXX")"
cleanup() {
  python3 - "$out" "$temp_root" <<'PY'
import pathlib
import shutil
import sys
p = pathlib.Path(sys.argv[1])
if p.parent != pathlib.Path(sys.argv[2]) or not p.name.startswith('katmed-main-runtime-') or p.is_symlink():
    raise SystemExit('unsafe temporary test directory')
shutil.rmtree(p)
PY
}
trap cleanup EXIT

flags=(-std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -Wno-unused-variable
       -ffunction-sections -fdata-sections -include stddef.h -DCONFIG_IDF_TARGET_ESP32C3=1
       "-DLV_CONF_PATH=\"$lv_conf\"" -DLV_KCONFIG_IGNORE -DLV_LVGL_H_INCLUDE_SIMPLE
       "-I$repo_root/tests/host_store/stubs" "-I$repo_root/tests/host_main/stubs"
       "-I$fw/main" "-I$components/katmed_images" "-I$lvgl")
for headers in "$components"/*/include; do
    flags+=("-I$headers")
done

objects=()
compile() {
    local source="$1" name="${1##*/}"
    local object="$out/${name%.c}.o"
    shift
    cc "$@" "${flags[@]}" -c "$source" -o "$object"
    objects+=("$object")
}

compile "$test_dir/check_main_runtime.c"
compile "$test_dir/main_runtime_peripherals.c"
compile "$fw/main/runtime_metrics.c"
compile "$fw/main/boot_restart.c"
compile "$components/board/board_boot_gate.c"
compile "$components/katmed_config_bridge/katmed_config_bridge.c" \
    -D_POSIX_C_SOURCE=200809L -pthread "-I$repo_root/tests/host_config_bridge/stubs"
compile "$components/katmed_time/katmed_time.c"
compile "$components/katmed_reset/katmed_reset_journal.c"
compile "$components/katmed_security/katmed_source_export.c" \
    "-I$repo_root/tests/host_source_export/stubs"

python3 "$repo_root/tools/generate_firmware_catalog.py" --target c3 \
    --manifest "$repo_root/assets/generated/manifest.json" --output "$out/katmed_catalog.c"
compile "$out/katmed_catalog.c"
compile "$components/katmed_images/katmed_images_reader.c" "-I$repo_root/tests/host_source_export/stubs"

# Observe render calls while leaving the other UI entry points live.
ui="$components/katmed_ui"
compile "$ui/ui.c" -Dui_render=host_unobserved_render -Dui_current_view=host_unobserved_view \
    -Dui_touch_sample=host_unobserved_touch
for source in navigation clock_view morse i18n_catalog i18n_date \
    katmed_font_{10,12,14,26} katmed_font_i18n_{12,14}; do
    compile "$ui/$source.c"
done

for source in "$components/katmed_core/katmed_core.cpp" "$components/katmed_store/katmed_store.cpp"; do
    object="$out/$(basename "${source%.cpp}").o"
    c++ -std=c++17 -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
        "-I$components/katmed_core/include" "-I$components/katmed_store/include" \
        -c "$source" -o "$object"
    objects+=("$object")
done

c++ -Wl,--gc-sections -Wl,--wrap=katmed_runtime_metrics_collect \
    -Wl,--wrap=ui_set_services -Wl,--wrap=katmed_source_snapshot_boot \
    -Wl,--wrap=ui_set_pairing_code -Wl,--wrap=ui_clear_pairing_code \
    "${objects[@]}" "$lvgl_library" -pthread -lm -lz -o "$out/check_main_runtime"
timeout 20s "$out/check_main_runtime"
