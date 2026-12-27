#!/usr/bin/env python3
"""Check the portable IDF 6.1 SDK boundary without touching an SDK."""

import importlib.util
import os
from pathlib import Path
import shutil
import subprocess  # nosec B404 - Run fixed commands against synthetic Git and SDK fixtures.
import tempfile
from unittest.mock import patch


TOOL = Path(__file__).resolve().parents[1] / "tools/prepare_iot_bridge_compat.py"
SDK_NAME = "esp-idf-v6.1-acme-20261019"
ENV_SCRIPT = "idf_env.sh"
CI_SDK = Path("/opt/esp/idf")
GIT = "/usr/bin/git"
KATMED_TOOLS_DIR_ENV = "KATMED_TOOLS_DIR"
IDF_PATH_ENV = "IDF_PATH"
IDF_TOOLS_PATH_ENV = "IDF_TOOLS_PATH"


def check(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def load_tool(path: Path = TOOL):
    spec = importlib.util.spec_from_file_location("iot_bridge_compat_scope", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def rejects(module, path: Path, ci_value: str) -> None:
    try:
        module._validate_idf_scope(path, ci_value)
    except ValueError:
        return
    raise AssertionError("Unapproved SDK path was accepted")


def check_shared_tools_root(project: Path) -> None:
    repo = project / "repo"
    checkout = project / ".hive/worktrees/test"
    shared_tools = project / ".hive/cache/katmed-tools"
    custom_tools = project / "external tools"
    repo.mkdir(parents=True)
    # All Git operations target the temporary project created by this fixture.
    subprocess.run([GIT, "init", "--quiet", repo], check=True)  # nosec B603
    git = [GIT, "-C", repo, "-c", "core.hooksPath=/dev/null"]
    subprocess.run(  # nosec B603
        [
            *git, "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
            "-c", "commit.gpgsign=false", "commit", "--allow-empty", "--quiet", "-m", "Fixture",
        ],
        check=True,
    )
    subprocess.run([*git, "worktree", "add", "--quiet", "--detach", checkout], check=True)  # nosec B603
    snapshot = project / ".hive/tmp/exported-build/disk/source"
    scripts = [root / "tools" / ENV_SCRIPT for root in (checkout, snapshot)]
    for script in scripts:
        script.parent.mkdir(parents=True)
        shutil.copyfile(TOOL.with_name(ENV_SCRIPT), script)
        shutil.copyfile(TOOL, script.with_name(TOOL.name))
    for tools, override in ((shared_tools, ""), (custom_tools, str(custom_tools))):
        sdk = tools / SDK_NAME
        sdk.mkdir(parents=True)
        (sdk / "export.sh").write_text("true\n", encoding="utf-8")
        tool_overrides = {KATMED_TOOLS_DIR_ENV: override, IDF_PATH_ENV: "", IDF_TOOLS_PATH_ENV: ""}
        for script in scripts:
            # The fixed shell snippet sources only the checked-in script copied above.
            result = subprocess.check_output(  # nosec B603
                [
                    "/bin/bash", "-euo", "pipefail", "-c",
                    'source "$1" && printf "%s\\n" "$KATMED_TOOLS_DIR" "$IDF_PATH"', "test", script,
                ],
                env={**os.environ, **tool_overrides},
                text=True,
            )
            check(result.splitlines() == [str(tools), str(sdk)], "Environment resolved a different SDK")
            with patch.dict(os.environ, tool_overrides):
                compat = load_tool(script.with_name(TOOL.name))
                check(compat.IDF6_PATH == sdk, "Compatibility tool resolved a different SDK")
                check(compat._validate_idf_scope(sdk, "false") == sdk.resolve(), "Shared or explicit SDK rejected")


def check_explicit_sdk_path(project: Path) -> None:
    sdk = project / "shared SDK"
    result = subprocess.check_output(  # nosec B603
        ["/bin/bash", TOOL.with_name(ENV_SCRIPT), "--idf-path"],
        env={**os.environ, KATMED_TOOLS_DIR_ENV: str(project), IDF_PATH_ENV: str(sdk), IDF_TOOLS_PATH_ENV: ""},
        text=True,
    )
    check(result.splitlines() == [str(sdk)], "Environment ignored explicit IDF_PATH")


def check_explicit_compiler_path(project: Path) -> None:
    sdk = project / SDK_NAME
    sdk.mkdir(parents=True)
    compiler = project / "shared compiler tools"
    (sdk / "export.sh").write_text('export KATMED_FIXTURE_COMPILER="$IDF_TOOLS_PATH"\n', encoding="utf-8")
    result = subprocess.check_output(  # nosec B603
        [
            "/bin/bash", "-euo", "pipefail", "-c",
            'source "$1" && printf "%s\\n" "$IDF_TOOLS_PATH" "$KATMED_FIXTURE_COMPILER"',
            "test", TOOL.with_name(ENV_SCRIPT),
        ],
        env={**os.environ, KATMED_TOOLS_DIR_ENV: str(project), IDF_PATH_ENV: "", IDF_TOOLS_PATH_ENV: str(compiler)},
        text=True,
    )
    check(result.splitlines() == [str(compiler), str(compiler)], "Environment ignored explicit IDF_TOOLS_PATH")


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="katmed-idf6-scope-") as scratch:
        portable = Path(scratch) / "portable"
        portable.mkdir()
        script = portable / TOOL.name
        shutil.copyfile(TOOL, script)
        shutil.copyfile(TOOL.with_name(ENV_SCRIPT), portable / ENV_SCRIPT)
        with patch.dict(os.environ, {"HOME": scratch}, clear=True):
            default_tool = load_tool(script)
            default_sdk = Path(scratch) / ".local/share/katmed-tools" / SDK_NAME
            check(default_tool.IDF6_PATH == default_sdk, "Portable lookup did not use the test HOME")
            check(default_tool._validate_idf_scope(default_sdk, "false") == default_sdk.resolve(),
                  "Portable SDK rejected")
            rejects(default_tool, default_sdk.parent / "esp-idf-v5.5.5", "false")
            rejects(default_tool, CI_SDK, "false")
            check(default_tool._validate_idf_scope(CI_SDK, "true") == CI_SDK, "Pinned CI SDK rejected")
            rejects(default_tool, Path("/opt/esp/other"), "true")

            unregistered = Path(scratch) / "unregistered"
            unbound_script = unregistered / ".hive/tmp/export/disk/source/tools" / ENV_SCRIPT
            unbound_script.parent.mkdir(parents=True)
            (unregistered / ".hive/cache/katmed-tools").mkdir(parents=True)
            shutil.copyfile(TOOL.with_name(ENV_SCRIPT), unbound_script)
            # This is the checked-in locator copied into the synthetic unbound tree.
            tools_dir = subprocess.check_output(  # nosec B603
                ["/bin/bash", unbound_script, "--tools-dir"], text=True,
            ).strip()
            check(tools_dir == str(default_sdk.parent), "Unbound export adopted an unregistered tools directory")

        with patch.dict(os.environ, {KATMED_TOOLS_DIR_ENV: scratch}, clear=True):
            custom_tool = load_tool()
            custom_sdk = Path(scratch) / SDK_NAME
            assert custom_tool.IDF6_PATH == custom_sdk
            assert custom_tool._validate_idf_scope(custom_sdk, "false") == custom_sdk.resolve()
            rejects(custom_tool, default_sdk, "false")
        check_shared_tools_root(Path(scratch) / "project with spaces")
        check_explicit_sdk_path(Path(scratch) / "explicit SDK")
        check_explicit_compiler_path(Path(scratch) / "explicit compiler")

    print("IDF 6.1 scope: portable and shared tools roots, override and CI boundary passed")


if __name__ == "__main__":
    main()
