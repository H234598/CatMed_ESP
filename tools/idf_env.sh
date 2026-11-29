#!/usr/bin/env bash
# Source this file. Linked Hive worktrees share the tools in the project cache.
if [[ -z ${KATMED_TOOLS_DIR:-} ]]; then
    _katmed_git_dir=$(
        git -C "$(dirname -- "${BASH_SOURCE[0]}")" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || :
    )
    if [[ ${_katmed_git_dir} == */repo/.git && -d ${_katmed_git_dir%/repo/.git}/.hive ]]; then
        KATMED_TOOLS_DIR="${_katmed_git_dir%/repo/.git}/.hive/cache/katmed-tools"
    else
        KATMED_TOOLS_DIR="${HOME}/.local/share/katmed-tools"
    fi
    unset _katmed_git_dir
fi
if [[ ${BASH_SOURCE[0]} == "$0" ]]; then
    if [[ $# == 1 && $1 == --tools-dir ]]; then
        printf '%s\n' "$KATMED_TOOLS_DIR"
        exit
    fi
    printf '%s\n' 'Source this file to load ESP-IDF, or run it with --tools-dir.' >&2
    exit 2
fi
export KATMED_TOOLS_DIR
export IDF_PATH="${KATMED_TOOLS_DIR}/esp-idf-v6.1-acme-20261019"
export IDF_TOOLS_PATH="${KATMED_TOOLS_DIR}/esp-idf-v6.1-tools-acme-20261019"
# shellcheck source=/dev/null
source "${IDF_PATH}/export.sh" >/dev/null || return
export PATH="${PATH}:${KATMED_TOOLS_DIR}/bootstrap/bin"
