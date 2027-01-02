#!/usr/bin/env bash
set -euo pipefail
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
temp_root="$(cd -- "${TMPDIR:-/tmp}" && pwd -P)"
out="$(mktemp -d "$temp_root/katmed-persistence-review-XXXXXX")"
cleanup() {
  python3 - "$out" "$temp_root" <<'PY'
import pathlib
import shutil
import sys
p = pathlib.Path(sys.argv[1])
if p.parent != pathlib.Path(sys.argv[2]) or not p.name.startswith('katmed-persistence-review-') or p.is_symlink():
    raise SystemExit('unsafe temporary test directory')
shutil.rmtree(p)
PY
}
trap cleanup EXIT
flags=(-std=c11 -Wall -Wextra -Werror -Wno-unused-variable -ffunction-sections -fdata-sections
    -DKATMED_FULL_STACK=1 -DKATMED_WITH_CORE=1
    "-DLV_CONF_PATH=\"${repo_root}/firmware/components/katmed_images/host/lv_conf.h\""
    -DLV_KCONFIG_IGNORE -DLV_LVGL_H_INCLUDE_SIMPLE
    "-I${repo_root}/tests/host_store/stubs"
    "-I${repo_root}/tests/host_main/stubs"
    "-I${repo_root}/firmware/components/board/include"
    "-I${repo_root}/firmware/components/katmed_ui/include"
    "-I${repo_root}/firmware/components/katmed_core/include"
    "-I${repo_root}/firmware/components/katmed_images/include"
    "-I${repo_root}/firmware/components/katmed_store/include"
    "-I${repo_root}/firmware/main"
    "-I${repo_root}/firmware/managed_components/lvgl__lvgl")
cc "${flags[@]}" -c "$repo_root/tests/host_persistence_review/check_uncertain_ui.c" -o "$out/main.o"
cc "${flags[@]}" -c "$repo_root/firmware/components/katmed_ui/navigation.c" -o "$out/navigation.o"
c++ -std=c++17 -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
  -I"$repo_root/firmware/components/katmed_core/include" \
  -I"$repo_root/firmware/components/katmed_store/include" \
  -c "$repo_root/firmware/components/katmed_core/katmed_core.cpp" -o "$out/core.o"
c++ -std=c++17 -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
  -I"$repo_root/firmware/components/katmed_core/include" \
  -I"$repo_root/firmware/components/katmed_store/include" \
  -c "$repo_root/firmware/components/katmed_store/katmed_store.cpp" -o "$out/store.o"
c++ -Wl,--gc-sections "$out/main.o" "$out/navigation.o" "$out/core.o" "$out/store.o" -lz -o "$out/check_uncertain_ui"
"$out/check_uncertain_ui"
