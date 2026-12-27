#!/usr/bin/env bash
# Source this file. Hive worktrees and source exports share the project tools.
if [[ -z ${KATMED_TOOLS_DIR:-} ]]; then
    _katmed_script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
    _katmed_git_dir=$(
        git -C "${_katmed_script_dir}" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || :
    )
    if [[ ${_katmed_git_dir} == */repo/.git && -d ${_katmed_git_dir%/repo/.git}/.hive ]]; then
        KATMED_TOOLS_DIR="${_katmed_git_dir%/repo/.git}/.hive/cache/katmed-tools"
    elif [[ ${_katmed_script_dir##*/} == tools ]]; then
        _katmed_source="${_katmed_script_dir%/tools}"
        _katmed_project="${_katmed_source%/.hive/*}"
        case "${_katmed_source}" in
            "${_katmed_project}"/.hive/tmp/*)
                _katmed_repo="${_katmed_project}/repo"
                _katmed_binding=$(
                    git -C "${_katmed_repo}" rev-parse --path-format=absolute \
                        --show-toplevel --git-common-dir 2>/dev/null || :
                )
                if [[ ${_katmed_binding} == "${_katmed_repo}"$'\n'"${_katmed_repo}/.git" &&
                    -d ${_katmed_project}/.hive/cache/katmed-tools ]]; then
                    KATMED_TOOLS_DIR="${_katmed_project}/.hive/cache/katmed-tools"
                fi
                ;;
        esac
    fi
    KATMED_TOOLS_DIR="${KATMED_TOOLS_DIR:-${HOME}/.local/share/katmed-tools}"
    unset _katmed_script_dir _katmed_source _katmed_git_dir _katmed_project _katmed_repo _katmed_binding
fi
IDF_PATH="${IDF_PATH:-${KATMED_TOOLS_DIR}/esp-idf-v6.1-acme-20261019}"
if [[ ${BASH_SOURCE[0]} == "$0" ]]; then
    if [[ $# == 1 ]]; then
        case "$1" in
            --tools-dir) printf '%s\n' "$KATMED_TOOLS_DIR"; exit ;;
            --idf-path) printf '%s\n' "$IDF_PATH"; exit ;;
        esac
    fi
    printf '%s\n' 'Source this file to load ESP-IDF, or run it with --tools-dir or --idf-path.' >&2
    exit 2
fi
export KATMED_TOOLS_DIR IDF_PATH
export IDF_TOOLS_PATH="${IDF_TOOLS_PATH:-${KATMED_TOOLS_DIR}/esp-idf-v6.1-tools-acme-20261019}"
# shellcheck source=/dev/null
source "${IDF_PATH}/export.sh" >/dev/null || return
export PATH="${PATH}:${KATMED_TOOLS_DIR}/bootstrap/bin"
