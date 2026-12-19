#!/usr/bin/env bash
set -euo pipefail
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
temp_root="$(cd -- "${TMPDIR:-/tmp}" && pwd -P)"
out="$(mktemp -d "$temp_root/katmed-store-XXXXXX")"
cleanup() {
  python3 - "$out" "$temp_root" <<'PY'
import pathlib
import shutil
import sys
p = pathlib.Path(sys.argv[1])
if p.parent != pathlib.Path(sys.argv[2]) or not p.name.startswith('katmed-store-') or p.is_symlink():
    raise SystemExit('unsafe temporary test directory')
shutil.rmtree(p)
PY
}
trap cleanup EXIT
flags=(-std=c11 -Wall -Wextra -Werror -Wno-error=cpp -Wno-unused-variable -ffunction-sections -fdata-sections
    -DKATMED_FULL_STACK=1 -DKATMED_WITH_CORE=1
    "-DCONFIG_IDF_TARGET_ESP32C${KATMED_TEST_CHIP:-3}=1"
    "-DLV_CONF_PATH=\"${repo_root}/firmware/components/katmed_images/host/lv_conf.h\""
    -DLV_KCONFIG_IGNORE -DLV_LVGL_H_INCLUDE_SIMPLE
    "-I${repo_root}/tests/host_store/stubs"
    "-I${repo_root}/tests/host_main/stubs"
    "-I${repo_root}/firmware/components/board/include"
    "-I${repo_root}/firmware/components/katmed_ui/include"
    "-I${repo_root}/firmware/components/katmed_core/include"
    "-I${repo_root}/firmware/components/katmed_config_bridge/include"
    "-I${repo_root}/firmware/components/katmed_reset/include"
    "-I${repo_root}/firmware/components/katmed_acme/include"
    "-I${repo_root}/firmware/components/katmed_security/include"
    "-I${repo_root}/firmware/components/katmed_import/include"
    "-I${repo_root}/firmware/components/katmed_web/include"
    "-I${repo_root}/firmware/components/katmed_images/include"
    "-I${repo_root}/firmware/components/katmed_store/include"
    "-I${repo_root}/firmware/components/katmed_mesh/include"
    "-I${repo_root}/firmware/components/katmed_time/include"
    "-I${repo_root}/firmware/main"
    "-I${KATMED_HOST_LVGL_INCLUDE:-${repo_root}/firmware/managed_components/lvgl__lvgl}")
if [[ -n "${KATMED_TEST_MAIN_SOURCE:-}" ]]; then
    flags+=("-DKATMED_TEST_MAIN_SOURCE=\"${KATMED_TEST_MAIN_SOURCE}\"")
fi
if [[ "${KATMED_TEST_PRE_COHERENCE:-0}" == 1 ]]; then
    flags+=(-DKATMED_TEST_PRE_COHERENCE)
fi
if [[ "${KATMED_TEST_LEGACY_LANGUAGE_API:-0}" == 1 ]]; then
    flags+=(-DKATMED_TEST_LEGACY_LANGUAGE_API -Wno-incompatible-pointer-types)
fi
cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -pthread \
    -I"$repo_root/tests/host_config_bridge/stubs" \
    -I"$repo_root/firmware/components/katmed_config_bridge/include" \
    -I"$repo_root/firmware/components/katmed_core/include" \
    -c "$repo_root/firmware/components/katmed_config_bridge/katmed_config_bridge.c" -o "$out/bridge.o"
extra_objects=()
if [[ -n "${KATMED_TEST_EMERGENCY_UI_SOURCE:-}" ]]; then
    flags+=(-DKATMED_TEST_EMERGENCY_UI)
    cc "${flags[@]}" -c "$KATMED_TEST_EMERGENCY_UI_SOURCE" -o "$out/emergency_ui.o"
    extra_objects+=("$out/emergency_ui.o")
fi
cc "${flags[@]}" -c "$repo_root/tests/host_store/check_main_submit.c" -o "$out/main.o"
cc "${flags[@]}" -c "$repo_root/firmware/components/katmed_ui/navigation.c" -o "$out/navigation.o"
cc "${flags[@]}" -c "$repo_root/firmware/components/katmed_ui/i18n_catalog.c" -o "$out/i18n_catalog.o"
cc "${flags[@]}" -c "$repo_root/firmware/components/katmed_reset/katmed_reset_journal.c" -o "$out/reset_journal.o"
cc "${flags[@]}" -c "$repo_root/firmware/components/katmed_time/katmed_time.c" -o "$out/time.o"
c++ -std=c++17 -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
    -I"$repo_root/firmware/components/katmed_core/include" \
    -I"$repo_root/firmware/components/katmed_store/include" \
    -c "$repo_root/firmware/components/katmed_core/katmed_core.cpp" -o "$out/core.o"
c++ -std=c++17 -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
    -I"$repo_root/firmware/components/katmed_core/include" \
    -I"$repo_root/firmware/components/katmed_store/include" \
    -c "$repo_root/firmware/components/katmed_store/katmed_store.cpp" -o "$out/store.o"
c++ -Wl,--gc-sections "$out/main.o" "$out/navigation.o" "$out/i18n_catalog.o" "$out/reset_journal.o" "$out/time.o" "$out/core.o" "$out/store.o" "$out/bridge.o" "${extra_objects[@]}" -pthread -lz -o "$out/check_main_submit"
if [[ $# -eq 0 ]]; then "$out/check_main_submit" night; "$out/check_main_submit" night_bridge; "$out/check_main_submit" language_owner; "$out/check_main_submit" language_http_owner; "$out/check_main_submit" language_clock_owner; "$out/check_main_submit" physical_owners; "$out/check_main_submit" wifi_owner; "$out/check_main_submit" owner_snapshot; "$out/check_main_submit" owner_completion; "$out/check_main_submit" setup_save_clock; "$out/check_main_submit" system_datetime; fi
"$out/check_main_submit" "$@"
