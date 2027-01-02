#!/usr/bin/env bash
# Public CI uses the neutral standard profile; no private profile is needed.
set -euo pipefail
repo=$(cd -- "$(dirname -- "$0")/.." && pwd)
cd "$repo"
mode=${1:?Usage: tools/ci.sh dependencies|host|firmware|qlty [c3|c6]}
board=${2:-c3}
case "$board" in c3) target=esp32c3;; c6) target=esp32c6;; *) exit 2;; esac
if [[ "$mode" == qlty ]]; then
    umask 077
    qlty_work=$(mktemp -d "${TMPDIR:-/tmp}/katmed-qlty.XXXXXXXX")
    trap 'rm -rf -- "$qlty_work"' EXIT
    qlty_bin=${QLTY_BIN:-}
    if [[ -z "$qlty_bin" ]]; then
        curl --fail --silent --show-error --location \
            https://github.com/qltysh/qlty/releases/download/v0.662.0/qlty-x86_64-unknown-linux-musl.tar.xz \
            --output "$qlty_work/qlty.tar.xz"
        printf '%s  %s\n' 49eb3539abe3d78f77a57f0e78b0d638cd76d880ddd807be9a1a7bad396fd1a7 \
            "$qlty_work/qlty.tar.xz" | sha256sum --check --status
        tar -xJf "$qlty_work/qlty.tar.xz" -C "$qlty_work"
        qlty_bin="$qlty_work/qlty-x86_64-unknown-linux-musl/qlty"
    fi
    [[ $("$qlty_bin" --version) == 'qlty 0.662.0 '* ]]
    QLTY_BIN="$qlty_bin" python3 tests/host_tooling_qlty58/test_qlty_gate.py
    : "${QLTY_BASE_REF:?Exact public baseline commit required}"
    mkdir "$qlty_work/baseline" "$qlty_work/candidate"
    git archive "$QLTY_BASE_REF" | tar -x -C "$qlty_work/baseline"
    mkdir -p "$qlty_work/baseline/.qlty"
    cp .qlty/qlty.toml "$qlty_work/baseline/.qlty/qlty.toml"
    (cd "$qlty_work/baseline" && git init --quiet && git add -- .)
    # Disposable metadata only: native --upstream needs two public trees.
    # No repository history, credentials or dirty/untracked files are copied.
    git archive "$QLTY_BASE_REF" | tar -x -C "$qlty_work/candidate"
    mkdir -p "$qlty_work/candidate/.qlty"
    cp .qlty/qlty.toml "$qlty_work/candidate/.qlty/qlty.toml"
    (cd "$qlty_work/candidate" && git init --quiet && git add -- . &&
        git -c user.name=Public-CI -c user.email=ci@example.invalid commit --quiet -m baseline)
    comparison_base=$(git -C "$qlty_work/candidate" rev-parse HEAD)
    git -C "$qlty_work/candidate" rm --quiet -r -- .
    git archive HEAD | tar -x -C "$qlty_work/candidate"
    (cd "$qlty_work/candidate" && git add -- . &&
        git -c user.name=Public-CI -c user.email=ci@example.invalid commit --quiet -m candidate)
    for scope in baseline candidate; do
        selection=(--all)
        [[ "$scope" != candidate ]] || selection=(--upstream "$comparison_base")
        code=0
        (cd "$qlty_work/$scope" && QLTY_TELEMETRY=off "$qlty_bin" check "${selection[@]}" \
            --no-fix --no-formatters --no-cache --no-progress --print-errors \
            --sarif --jobs 2 --skip-source-fetch --no-upgrade-check) \
            >"$qlty_work/$scope.sarif" 2>"$qlty_work/$scope.stderr" || code=$?
        printf '%s\n' "$code" >"$qlty_work/$scope.exit"
    done
    python3 tools/check_qlty.py "$qlty_work/baseline.sarif" \
        "$(cat "$qlty_work/baseline.exit")" "$qlty_work/candidate.sarif" \
        "$(cat "$qlty_work/candidate.exit")"
elif [[ "$mode" == dependencies || "$mode" == firmware ]]; then
    : "${IDF_PATH:?Use the ESP-IDF 6.1 environment}"
    # The SDK lives in the disposable CI container, never a developer's SDK.
    if [[ ${CI:-} != true ]]; then
        echo 'Synthetic firmware setup is restricted to disposable CI.' >&2
        exit 2
    fi
    python3 tests/check_idf6_scope.py
    python3 tests/check_idf6_lwip_compat.py
    python tools/private_wifi_defaults.py \
        --output "$repo/firmware/build-$board/generated/private_wifi_defaults.h" \
        --ui-profile-output "$repo/firmware/build-$board/generated/katmed_private_ui_profile.h"
    action=reconfigure
    [[ "$mode" != firmware ]] || action=build
    (cd firmware && idf.py -B "build-$board" -D "IDF_TARGET=$target" \
        -D "SDKCONFIG=$repo/firmware/build-$board/sdkconfig" \
        -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;boards/$board.defaults" "$action")
    if [[ "$mode" == firmware ]]; then
        KATMED_IDF_BUILD="$repo/firmware/build-$board" KATMED_IDF_TARGET="$target" \
            python tests/check_idf6_override_binding.py
        python tools/check_firmware_layout.py "$board"
        size=$(python -c "import csv; print(next(int(r[4].strip(),0) for r in csv.reader(open('firmware/boards/$board.partitions.csv')) if r and r[0]=='user_images'))")
        "firmware/build-$board/littlefs_py_venv/bin/python" tools/check_image_seed.py \
            --target "$board" --manifest assets/generated/manifest.json \
            --image "firmware/build-$board/user_images.bin" --size "$size"
        if [[ "$board" == c3 ]]; then
            diagnostic="$repo/firmware/build-c3-development001"
            python tools/private_wifi_defaults.py \
                --output "$diagnostic/generated/private_wifi_defaults.h" \
                --ui-profile-output "$diagnostic/generated/katmed_private_ui_profile.h"
            defaults='sdkconfig.defaults;boards/c3.defaults;security.defaults;boards/c3.security.defaults;boards/c3.development001.defaults'
            (cd firmware && idf.py -B "$diagnostic" -D "IDF_TARGET=$target" \
                -D "SDKCONFIG=$diagnostic/sdkconfig" -D "SDKCONFIG_DEFAULTS=$defaults" \
                -D KATMED_C3_ALARM_DIAG=ON build)
            python tools/check_firmware_layout.py c3 --build-dir "$diagnostic" \
                --security-profile --old-c3-development001
            python tests/check_c3_diagnostic_port.py "$diagnostic"
        else
            development="$repo/firmware/build-c6-development001"
            python tools/private_wifi_defaults.py \
                --output "$development/generated/private_wifi_defaults.h" \
                --ui-profile-output "$development/generated/katmed_private_ui_profile.h"
            defaults='sdkconfig.defaults;boards/c6.defaults;security.defaults;boards/c6.security.defaults;boards/c6.development001.defaults'
            (cd firmware && idf.py -B "$development" -D "IDF_TARGET=$target" \
                -D "SDKCONFIG=$development/sdkconfig" -D "SDKCONFIG_DEFAULTS=$defaults" \
                -D KATMED_C6_DEVELOPMENT001=ON build)
            python tools/check_firmware_layout.py c6 --build-dir "$development" \
                --security-profile --c6-development001
        fi
    fi
elif [[ "$mode" == host ]]; then
    : "${IDF_PATH:?Use the ESP-IDF 6.1 runner environment}"
    export KATMED_HOST_LVGL_SOURCE="${repo}/firmware/build-c3/katmed-overrides/lvgl__lvgl"
    export KATMED_HOST_LVGL_INCLUDE="$KATMED_HOST_LVGL_SOURCE"
    export KATMED_HOST_CONFIG_DIR="${repo}/firmware/build-c3/config"
    mbedtls_source="${IDF_PATH}/components/mbedtls/mbedtls"
    if [[ ! -f "${mbedtls_source}/include/mbedtls/ssl.h" ||
          ! -f "${mbedtls_source}/tf-psa-crypto/include/mbedtls/md.h" ]]; then
        echo 'Pinned ESP-IDF mbedTLS 4.1.0 public headers are missing from IDF_PATH.' >&2
        exit 1
    fi
    host_root="$repo"
    if [[ -n "${TMPDIR:-}" ]]; then
        host_tmp="$(cd -- "$TMPDIR" && pwd -P)"
        host_root="$(mktemp -d "$host_tmp/katmed-host-ci.XXXXXXXX")"
        trap 'rm -rf -- "$host_root"' EXIT
        export TMPDIR="$host_root" TMP="$host_root" TEMP="$host_root"
    fi
    host_build="$host_root/build-ci-host"
    ui_build="$host_root/build-ci-ui"
    python3 tests/host_persistence_review/check_usb_crlf.py
    python3 tests/check_crop_geometry.py
    python3 tests/host_private_wifi_defaults/check.py
    python3 tests/host_tooling_qlty58/test_tooling_contracts.py
    python3 tests/host_i18n/check_catalog.py
    python3 tools/build_i18n_assets.py display --check
    cmake -S . -B "$host_build" -G Ninja \
        -DKATMED_MBEDTLS_SOURCE="${mbedtls_source}" \
        -DKATMED_HOST_LVGL_SOURCE="$KATMED_HOST_LVGL_SOURCE" \
        -DKATMED_HOST_CONFIG_DIR="$KATMED_HOST_CONFIG_DIR" \
        -DKATMED_LAYOUT_PYTHON="$(command -v python)"
    cmake --build "$host_build" -j 4
    ctest --test-dir "$host_build" --output-on-failure
    cmake -S firmware/components/katmed_ui/host -B "$ui_build" -G Ninja \
        -DKATMED_UI_HOST_MEM34=ON \
        -DKATMED_UI_HOST_LVGL_SOURCE="${repo}/firmware/build-c3/katmed-overrides/lvgl__lvgl" \
        -DKATMED_HOST_CONFIG_DIR="${repo}/firmware/build-c3/config" \
        -DKATMED_MBEDTLS_SOURCE="${mbedtls_source}"
    cmake --build "$ui_build" -j 4
    ctest --test-dir "$ui_build" --output-on-failure
    mkdir -p "$ui_build/surface"
    "$ui_build/check_ui_surface" 240 240 0 "$ui_build/surface" c3
    "$ui_build/check_ui_surface" 172 320 0 "$ui_build/surface" c6
    "$ui_build/check_ui_surface" 320 172 1 "$ui_build/surface" c6-landscape
    "$ui_build/check_ui_surface" uat-certificate 240 240
    "$ui_build/check_ui_surface" uat-certificate 172 320
    "$ui_build/check_ui_surface" uat-certificate 320 172
    # Existing narrow main-contact check expects bootstrap tools at this path.
    host_bootstrap="$host_root/build-ci-tools"
    mkdir -p "$host_bootstrap/bootstrap/bin"
    ln -sf "$(command -v cmake)" "$host_bootstrap/bootstrap/bin/cmake"
    ln -sf "$(command -v ninja)" "$host_bootstrap/bootstrap/bin/ninja"
    KATMED_TOOLS_DIR="$host_bootstrap" bash tests/host_c3_alarm_render/check_alarm_panel_transfer.sh "$host_root/build-ci-c3-alarm-panel-transfer"
    (
        spi_flush_scratch=$(mktemp -d "${TMPDIR:-/tmp}/katmed-ci-spi-flush.XXXXXXXX")
        trap 'rm -rf -- "$spi_flush_scratch"' EXIT
        bash tests/host_c3_alarm_render/check_spi_flush_error.sh \
            "$repo/firmware/build-c3/katmed-overrides/espressif__esp_lvgl_port" "$spi_flush_scratch"
    )
    board_cache_build="$host_root/build-ci-board-cache"
    KATMED_TOOLS_DIR="$host_bootstrap" KATMED_BOARD_CACHE_BUILD_DIR="$board_cache_build" KATMED_BOARD_CACHE_ONLY_BRIGHTNESS=1 bash tests/host_board_cache_review/check_board_main_ui.sh
    KATMED_BOARD_CACHE_BUILD_DIR="$board_cache_build" KATMED_TEST_BUILD_DIR="$board_cache_build/c3-health" bash tests/host_board_cache_review/check_c3_touch_health.sh
    bash tests/host_reset_physical/check.sh
    bash tests/host_image_store/check_orphan_cleanup.sh
    python3 tests/host_image_store/check_real_catalog_import.py
    KATMED_TOOLS_DIR="$host_bootstrap" bash tests/host_reset_physical/check_ui.sh
    KATMED_TOOLS_DIR="$host_bootstrap" bash tests/host_main/check_main_contact.sh
    bash tests/host_mesh/check_interaction.sh
    bash tests/host_mesh/check_admission.sh
    python3 tests/host_mesh/check_vendor_ie_diag.py
    bash tests/host_store/check_store.sh
    bash tests/host_names/check_store.sh
    bash tests/host_security/check.sh
    python3 tests/host_source_export/check.py
    python3 tests/host_security_migration/check.py
    python3 tests/host_security_import/check.py
    bash tests/host_config_bridge/check_bridge.sh
    bash tests/host_web_auth/check_web_auth.sh
    python3 -m unittest discover -s tests/host_web_ui -p 'test_ap_host.py'
    node tests/host_web_ui/check_async_buttons.js
    node tests/host_web_ui/check_async_buttons.js setup_time_source
    node tests/host_web_ui/check_async_buttons.js system_datetime
    node tests/host_web_ui/check_async_buttons.js runtime_setup_save
    node tests/host_web_ui/check_async_buttons.js runtime_setup_exit
    node tests/host_i18n/check_web_locale.js
    python3 tests/host_web_ui/check_contract.py
    python3 -m unittest discover -s tests/host_web_ui -p 'test_security_js_gzip.py'
    python3 -m unittest discover -s tests/host_web_ui -p 'test_security_js_handler.py'
    python3 -m unittest discover -s tests/host_web_ui -p 'test_network_startup.py'
    python3 tests/host_web_ui/test_certificate_management.py
    python3 -m unittest discover -s tests/host_web_ui -p 'test_language_owner.py'
    cjson_source="$repo/firmware/managed_components/espressif__cjson/cJSON"
    if [[ ! -f "${cjson_source}/cJSON.c" || ! -f "${cjson_source}/cJSON.h" ]]; then
        echo 'Pinned ESP-IDF cJSON 1.7.19 sources are missing from the resolved component tree.' >&2
        exit 1
    fi
    printf '%s  %s\n%s  %s\n' \
        298581a04a36c0165da4b0aade235c23088cb2faa58651d720ea2f3706ed0b0d \
        "${cjson_source}/cJSON.c" \
        25b0145150d500498e4d209cec69c18c42cf818bffcc54690be3b895a2a16dee \
        "${cjson_source}/cJSON.h" | sha256sum --check --status || {
        echo 'Resolved cJSON 1.7.19 source checksum mismatch.' >&2
        exit 1
    }
    export KATMED_CJSON_DIR="$cjson_source"
    python3 -m unittest discover -s tests/host_web_ui -p 'test_setup_time_source.py'
    python3 -m unittest discover -s tests/host_web_ui -p 'test_wifi_status_diagnostics.py'
    python3 -m unittest discover -s tests/host_web_ui -p 'test_emergency_owner.py'
    python3 tests/host_runtime_metrics/test_c3_resource_policy.py
    # This standalone main performs a real synthetic TLS handshake; discovery
    # only imports it. Build the pinned public SDK library and run it explicitly.
    native_tls_build="$host_root/build-ci-native-tls"
    native_tls_config="$repo/tests/host_web_ui/native_config"
    cmake -S "$mbedtls_source" -B "$native_tls_build" -G Ninja \
        -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF -DMBEDTLS_FATAL_WARNINGS=OFF \
        -DMBEDTLS_FRAMEWORK_DIR="$mbedtls_source/framework" \
        -DCMAKE_PROJECT_INCLUDE="$native_tls_config/port.cmake" \
        -DCMAKE_C_FLAGS="-I$native_tls_config"
    cmake --build "$native_tls_build" -j 4
    KATMED_MBEDTLS_HOST_BUILD="$native_tls_build" \
        KATMED_MBEDTLS_HOST_CONFIG="$native_tls_config" \
        python3 tests/host_web_ui/test_tls_server_signature_policy.py
    KATMED_MBEDTLS_HOST_BUILD="$native_tls_build" \
        python3 tests/host_web_server_identity/check_bootstrap_snapshot.py
    KATMED_MBEDTLS_HOST_BUILD="$native_tls_build" \
        python3 tests/host_web_server_identity/check_http_import.py
    python3 -m unittest discover -s tests/host_web_server_identity -p 'test_certificate_cli.py'
    python3 -m unittest discover -s tests/host_web_server_identity -p 'test_certificate_delivery.py'
    python3 -m unittest discover -s tests/host_web_server_identity -p 'test_certificate_transport.py'
    # Lightweight adapter contracts only; the real HA Core fixture remains separate.
    python3 -m unittest discover -s tests/ha_integration -p 'test_adapter.py'
    bash tests/host_runtime_metrics/check_runtime_metrics.sh
    KATMED_HOST_LVGL_SOURCE="$KATMED_HOST_LVGL_SOURCE" \
        KATMED_HOST_LVGL_LIBRARY="$ui_build/lvgl/liblvgl.a" \
        KATMED_HOST_LVGL_CONF="$repo/firmware/components/katmed_ui/host/lv_conf_34k.h" \
        bash tests/host_runtime_metrics/check_main_runtime.sh
    bash tests/host_store/check_main_submit.sh
    KATMED_TEST_CHIP=6 bash tests/host_store/check_main_submit.sh orientation
    bash tests/host_mesh/check_engine.sh
    bash tests/host_mesh/check_status.sh
    bash tests/host_mesh/check_wire.sh
else
    echo 'Unknown CI action' >&2
    exit 2
fi
