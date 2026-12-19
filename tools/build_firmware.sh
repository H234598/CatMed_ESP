#!/usr/bin/env bash
set -euo pipefail
umask 077
repo_dir="$(cd -- "$(dirname -- "$0")/.." && pwd)"
board="${1:?Usage: build_firmware.sh c3|c6 [--security-profile|--development001] [--private-profile PATH] [idf.py options/actions]}"
shift
private_profile=""
security_profile=0
development001=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --security-profile) security_profile=1; shift ;;
        --development001) development001=1; shift ;;
        --private-profile)
            [[ $# -ge 2 ]] || { echo '--private-profile needs an external config path' >&2; exit 2; }
            [[ -n "$2" ]] || { echo '--private-profile needs an external config path' >&2; exit 2; }
            private_profile="$2"; shift 2 ;;
        *) break ;;
    esac
done
if [[ "$development001" -eq 1 ]]; then
    if [[ "$board" != c6 || "$security_profile" -eq 1 || -n "$private_profile" ]]; then
        echo 'Development001 requires C6 with neutral defaults and no other profile.' >&2
        exit 2
    fi
    security_profile=1
fi
if [[ "$security_profile" -eq 1 && $# -gt 0 ]]; then
    echo 'Security profile accepts build only; no flash, monitor or idf.py actions.' >&2
    exit 2
fi
case "$board" in
    c3) chip=esp32c3 ;;
    c6) chip=esp32c6 ;;
    *) echo "Unsupported board: $board" >&2; exit 2 ;;
esac
build_root="${KATMED_BUILD_ROOT:-${repo_dir}/firmware}"
if [[ -z "${KATMED_BUILD_ROOT:-}" && "${THE_HIVE_MCP:-}" == 1 && -n "${TMPDIR:-}" ]]; then
    hive_disk="$(realpath -e -- "${TMPDIR}" 2>/dev/null || :)"
    hive_run="${hive_disk%/disk}"
    hive_tmp="${hive_run%/*}"
    if [[ "${hive_disk}" == "${hive_run}/disk" && "${hive_tmp}" == */.hive/tmp &&
        -d "${hive_disk}" && -O "${hive_disk}" ]]; then
        hive_project="${hive_tmp%/.hive/tmp}"
        source_root="$(realpath -e -- "${repo_dir}")"
        case "${source_root}" in
            "${hive_project}/repo" | "${hive_project}"/.hive/worktrees/* | "${hive_project}"/.hive/tmp/*)
                # Keep retries incremental and distinguish source trees in the same run.
                source_key="$(printf '%s' "${source_root}" | sha256sum)"
                build_root="${hive_disk}/katmed-firmware-${source_key%% *}"
                ;;
        esac
    fi
fi
if [[ "$security_profile" -eq 1 && -n "$private_profile" ]]; then
    if [[ -z "${KATMED_BUILD_ROOT:-}" ]]; then
        echo 'Private security build requires an explicit external KATMED_BUILD_ROOT.' >&2
        exit 2
    fi
    if [[ "${build_root}" != /* ]]; then
        echo 'Private security build root must be an absolute external path.' >&2
        exit 2
    fi
    if ! python3 - "${repo_dir}" "${build_root}" "${private_profile}" <<'PY'
import os
import pathlib
import subprocess
import sys
repo = pathlib.Path(sys.argv[1]).resolve()
for argument in sys.argv[2:]:
    path = pathlib.Path(argument)
    lexical = pathlib.Path(os.path.abspath(path))
    if lexical.is_relative_to(repo) or path.resolve().is_relative_to(repo):
        raise SystemExit(1)
root = pathlib.Path(sys.argv[2]).resolve()
ancestor = root
while not ancestor.exists():
    ancestor = ancestor.parent
inside_git = subprocess.run(
    ["git", "-C", str(ancestor), "rev-parse", "--is-inside-work-tree"],
    stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, check=False,
)
if inside_git.returncode == 0 and inside_git.stdout.strip() == "true":
    raise SystemExit(2)
PY
    then
        echo 'Private security profile and build root must be outside the repository; build root must be outside every Git worktree.' >&2
        exit 2
    fi
fi
if [[ "${build_root}" != "${repo_dir}/firmware" ]]; then
    mkdir -p -- "${build_root}"
    if [[ -L "${build_root}" || ! -d "${build_root}" || ! -O "${build_root}" ]]; then
        echo "External build root must be a real directory owned by the current user" >&2
        exit 1
    fi
    chmod 700 -- "${build_root}"
fi
profile_suffix=""
profile_label="neutral"
defaults="sdkconfig.defaults;boards/${board}.defaults"
profile_args=()
if [[ "$security_profile" -eq 1 ]]; then
    profile_suffix="-security"
    profile_label="security"
    defaults="${defaults};security.defaults;boards/${board}.security.defaults"
    echo 'SECURITY SOURCE BUILD ONLY: do not flash this bootloader; first boot can burn eFuses.' >&2
    if [[ -n "${private_profile}" ]]; then
        profile_suffix="-security-private"
        profile_label="security private"
    fi
fi
if [[ "$development001" -eq 1 ]]; then
    profile_suffix="-development001"
    profile_label="Development001"
    defaults="${defaults};boards/c6.development001.defaults"
    profile_args+=(-D KATMED_C6_DEVELOPMENT001=ON)
fi
build_dir="${build_root}/build-a61-${board}${profile_suffix}"
if [[ "$security_profile" -eq 1 && -n "$private_profile" ]]; then
    # mkdir without -p is the exclusive gate: a pre-existing target could be
    # a Git worktree or contain a redirected generated/ directory.
    if [[ -e "${build_dir}" || -L "${build_dir}" ]]; then
        echo 'Private security target build directory already exists.' >&2
        exit 2
    fi
    if ! mkdir -- "${build_dir}"; then
        echo 'Private security target build directory could not be created exclusively.' >&2
        exit 2
    fi
else
    mkdir -p -- "${build_dir}"
fi
if [[ -L "${build_dir}" || ! -d "${build_dir}" || ! -O "${build_dir}" ]]; then
    echo "Target build directory must be a real directory owned by the current user" >&2
    exit 1
fi
chmod 700 -- "${build_dir}"
if [[ "$security_profile" -eq 1 ]]; then
    # sdkconfig is generated state: defaults do not override an existing file.
    # Regenerate it for every security build, then check the resolved result.
    rm -f -- "${build_dir}/sdkconfig" "${build_dir}/sdkconfig.old"
fi
if [[ -n "${private_profile}" ]]; then
    python3 "${repo_dir}/tools/private_wifi_defaults.py" \
        --config "${private_profile}" \
        --output "${build_dir}/generated/private_wifi_defaults.h" \
        --ui-profile-output "${build_dir}/generated/katmed_private_ui_profile.h"
else
    python3 "${repo_dir}/tools/private_wifi_defaults.py" \
        --output "${build_dir}/generated/private_wifi_defaults.h" \
        --ui-profile-output "${build_dir}/generated/katmed_private_ui_profile.h"
fi
python3 "${repo_dir}/tools/prepare_images.py" --verify-only > /dev/null
source "${repo_dir}/tools/idf_env.sh"
cd "${repo_dir}/firmware"
# SDK config, CMake state and component lock are target-local. Never reuse a
# C3 sdkconfig or dependency solution for C6 (or the other way around).
export IDF_PY_BUILD_JOBS="${IDF_PY_BUILD_JOBS:-4}"
build_log="$(mktemp "${build_dir}/private-build.XXXXXX.log")"
if ! idf.py -B "${build_dir}" -D "IDF_TARGET=${chip}" \
    -D "SDKCONFIG=${build_dir}/sdkconfig" \
    -D "SDKCONFIG_DEFAULTS=${defaults}" "${profile_args[@]}" "$@" build \
    >"${build_log}" 2>&1; then
    echo "Firmware build failed; detailed output is retained in the protected build log." >&2
    exit 1
fi

layout_args=()
if [[ "$security_profile" -eq 1 ]]; then layout_args+=(--security-profile); fi
if [[ "$development001" -eq 1 ]]; then layout_args+=(--c6-development001); fi
if ! python "${repo_dir}/tools/check_firmware_layout.py" "${board}" \
    --build-dir "${build_dir}" "${layout_args[@]}" >>"${build_log}" 2>&1; then
    echo "Firmware layout check failed; detailed output is retained in the protected build log." >&2
    exit 1
fi
if [[ "$security_profile" -eq 1 && -n "$private_profile" ]]; then
    # Some IDF/CMake generators ignore umask. Keep executable tools usable for
    # incremental builds, but remove group/other access from every output.
    find "${build_dir}" -type d -exec chmod 700 -- {} +
    find "${build_dir}" -type f -perm /111 -exec chmod 700 -- {} +
    find "${build_dir}" -type f ! -perm /111 -exec chmod 600 -- {} +
    find "${build_dir}" -type f -name '*.elf' -exec chmod 600 -- {} +
fi
echo "Firmware ${profile_label} build succeeded for ${board}; detailed output is retained in the protected build log."
