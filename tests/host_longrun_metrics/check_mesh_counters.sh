#!/usr/bin/env bash
set -euo pipefail
test_dir="$(cd "$(dirname "$0")" && pwd)"
KATMED_MESH_TEST_SOURCE="$test_dir/check_mesh_counters.cpp" \
  exec bash "$test_dir/../host_mesh/check_engine.sh" send_failure queue_overflow
