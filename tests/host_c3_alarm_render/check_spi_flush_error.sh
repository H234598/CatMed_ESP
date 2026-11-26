#!/usr/bin/env bash
set -euo pipefail

repo_dir="$(cd -- "$(dirname -- "$0")/../.." && pwd)"
prepared="$(realpath -- "${1:?pinned-prepared-port-directory-required}")"
scratch="$(realpath -- "${2:?private-test-scratch-required}")"
test_dir="${repo_dir}/tests/host_c3_alarm_render"
export TMPDIR="${scratch}"
export PYTHONDONTWRITEBYTECODE=1
test -d "${prepared}"
if [[ -e "${scratch}/normal" || -e "${scratch}/diagnostic" ]]; then
    echo "A fresh task-private host scratch is required" >&2
    exit 2
fi
mkdir -m 700 -- "${scratch}/normal" "${scratch}/diagnostic"
cp -a -- "${prepared}/." "${scratch}/normal/"
cp -a -- "${prepared}/." "${scratch}/diagnostic/"

python3 - "${repo_dir}" "${prepared}" "${scratch}" <<'PY'
from pathlib import Path
from types import SimpleNamespace
import hashlib
import os
import subprocess
import sys
import yaml
repo, prepared, scratch = map(Path, sys.argv[1:])
sys.path.insert(0, str(repo / "tools"))
import prepare_iot_bridge_compat as compat
recipe, patch = compat._spi_port_manifest()
if compat._inventory_hash(prepared) != recipe["prepared_inventory_sha256"]:
    raise ValueError("CI input is not the pinned prepared normal port")
for target in recipe["targets"]:
    lock_path = repo / "firmware" / f"dependencies.{target}.lock"
    if hashlib.sha256(lock_path.read_bytes()).hexdigest() != compat.ORIGINAL_LOCK_HASHES[target]:
        raise ValueError(f"Original {target} lock bytes differ")
    lock = yaml.safe_load(lock_path.read_text())
    port = lock["dependencies"][recipe["component"]]
    if port["version"] != recipe["version"] or port["component_hash"] != recipe["registry_component_hash"]:
        raise ValueError(f"Original {target} registry port pin differs")
component = SimpleNamespace(version=recipe["version"], component_hash=recipe["registry_component_hash"])
env = {key: value for key, value in os.environ.items() if not key.startswith("GIT_")}
env["GIT_CEILING_DIRECTORIES"] = str(scratch)
for name, diagnostic in (("normal", False), ("diagnostic", True)):
    path = scratch / name
    subprocess.run([compat._git_executable(), "apply", "--reverse", "--whitespace=nowarn", "-"],
                   cwd=path, input=patch.read_bytes(), env=env, check=True)
    if compat._inventory_hash(path) != recipe["registry_inventory_sha256"]:
        raise ValueError("Reverse materialization differs from pinned registry original")
    compat._prepare_spi_port(path, component, development001=diagnostic)
    if compat._inventory_hash(path) != compat._override_hashes("esp32c3", diagnostic)[compat.DIAGNOSTIC_PORT]:
        raise ValueError("Prepared host port differs from the bound end inventory")
PY

for variant in normal diagnostic; do
    source="${scratch}/${variant}/src/lvgl9/esp_lvgl_port_disp.c"
    extra=()
    if [[ "${variant}" == diagnostic ]]; then extra=(-DKATMED_C3_ALARM_DIAG=1); fi
    python3 "${test_dir}/check_spi_flush_error.py" "${source}" "${test_dir}/check_spi_flush_error.c" |
        cc -x c -std=c11 -Wall -Wextra -Werror -Wno-unused-function -Wno-unused-parameter \
            "${extra[@]}" - -o "${scratch}/check_spi_flush_error-${variant}"
    "${scratch}/check_spi_flush_error-${variant}"
done
