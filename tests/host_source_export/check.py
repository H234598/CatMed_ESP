#!/usr/bin/env python3
"""Exercise the production source adapter against mock NVS and real POSIX files."""
import argparse
from pathlib import Path
import json
import os
import stat
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser()
parser.add_argument("--source", type=Path,
                    default=ROOT / "firmware/components/katmed_security/katmed_source_export.c")
args = parser.parse_args()
try:
    source = args.source.resolve(strict=True)
    source_mode = source.stat().st_mode
except (OSError, RuntimeError) as error:
    parser.error(f"--source: {error}")
if not stat.S_ISREG(source_mode):
    parser.error("--source must resolve to a regular file")

compiler = Path("/usr/bin/cc").resolve(strict=True)
compiler_info = compiler.stat()
if (not stat.S_ISREG(compiler_info.st_mode) or compiler_info.st_uid != 0
        or compiler_info.st_mode & 0o022 or not os.access(compiler, os.X_OK)):
    raise RuntimeError("The host fixture requires a root-owned system compiler")

with tempfile.TemporaryDirectory(prefix="katmed-export-") as base:
    os.umask(0o077)
    root = Path(base) / "store"
    root.mkdir()
    (root / "user-images").mkdir()
    (root / "acme").mkdir()
    (root / "user-images/img-00000001.jpg").write_bytes(b"jpeg")
    (root / "acme/account.json").write_bytes(b"{}")
    before = {p.relative_to(root): p.read_bytes() for p in root.rglob("*") if p.is_file()}
    binary = Path(base) / "check"
    codec = Path(base) / "codec"
    subprocess.run([
        "c++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1",
        "-I", str(ROOT / "firmware/components/katmed_core/include"),
        "-I", str(ROOT / "firmware/components/katmed_store/include"),
        "-I", str(ROOT / "firmware/components/katmed_mesh/include"),
        str(ROOT / "tools/security_migration_codec.cpp"),
        str(ROOT / "firmware/components/katmed_core/katmed_core.cpp"),
        str(ROOT / "firmware/components/katmed_mesh/katmed_mesh_status.cpp"),
        "-lz", "-o", str(codec),
    ], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    fixture = Path(base) / "synthetic.bin"
    offline = Path(base) / "offline.bin"
    for output, mode in ((fixture, "synthetic-fixture"), (offline, "synthetic-offline-fixture")):
        with output.open("wb") as stream:
            subprocess.run([str(codec), mode], check=True, stdout=stream)  # nosec B603 - Same-run private codec; two fixed synthetic selectors.
    logical = Path(base) / "logical"
    for name in ("nvs/katmed", "nvs/katmed_web", "nvs/katmed_reset",
                 "nvs/netif_ip_info",
                 "littlefs/user-images", "littlefs/acme"):
        (logical / name).mkdir(parents=True, exist_ok=True, mode=0o700)
    command = [
        str(compiler), "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O1", "-pthread",
        # Keep the device-sized filesystem prefix independent of the host's
        # potentially long managed scratch path; the process owns cwd=base.
        f'-DKATMED_SOURCE_EXPORT_HOST_TEST="{root.name}"',
        "-I", str(ROOT / "tests/host_source_export/stubs"),
        "-I", str(ROOT / "firmware/components/katmed_security/include"),
        str(ROOT / "tests/host_source_export/check.c"),
        str(source),
        "-Wl,--wrap=malloc", "-Wl,--wrap=free",
        "-o", str(binary),
    ]
    env = {"PATH": "/usr/bin:/bin", "TMPDIR": base}
    subprocess.run(command, check=True, cwd=base, env=env)  # nosec B603 - Verified system compiler, fixed flags, validated source path.
    subprocess.run([str(binary), fixture.name, logical.name, offline.name], check=True,
                   cwd=base)  # nosec B603 - Private compiled fixture with three test-owned paths.
    after = {p.relative_to(root): p.read_bytes() for p in root.rglob("*") if p.is_file()}
    assert before == after
    for path, data in before.items():
        assert (logical / "littlefs" / path).read_bytes() == data
    bridge = {
        "WIFI_AP_DEF": bytes((192, 168, 4, 1, 255, 255, 255, 0, 192, 168, 4, 1)),
        "WIFI_AP__check": b"\x01",
        "WIFI_STA_DEF": bytes((192, 168, 4, 1, 255, 255, 255, 0, 192, 168, 4, 1)),
        "WIFI_STA_check": b"\x01",
    }
    for key, value in bridge.items():
        assert (logical / "nvs/netif_ip_info" / key).read_bytes() == value
    paths = sorted(p.relative_to(logical).as_posix() for p in logical.rglob("*") if p.is_file())
    (logical / "source-inventory.json").write_text(json.dumps({
        "nvs": [p for p in paths if p.startswith("nvs/")],
        "littlefs": [p for p in paths if p.startswith("littlefs/")],
    }))
    package = Path(base) / "package"
    subprocess.run(["python3", str(ROOT / "tools/security_migration.py"), "export",
                    "--source", str(logical), "--output", str(package)], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    assert (package / "manifest.json").is_file()
    if (package / "nvs/katmed/offline_state").read_bytes() != offline.read_bytes():
        raise RuntimeError("Exported offline state differs from the synthetic input")
    for key, value in bridge.items():
        assert (package / "nvs/netif_ip_info" / key).read_bytes() == value
print("source adapter to host package: read-only contract passed")
