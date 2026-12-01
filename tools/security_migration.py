#!/usr/bin/env python3
"""Offline logical migration package. Never reads flash or mounts NVS/LittleFS."""
import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
STATE_PATH = "nvs/katmed/state"
OFFLINE_STATE_PATH = "nvs/katmed/offline_state"
STATIC = {
    STATE_PATH, "nvs/katmed/mesh_history", OFFLINE_STATE_PATH,
    "nvs/katmed_web/auth", "nvs/katmed_web/identity",
    "nvs/katmed_reset/journal",
    "nvs/netif_ip_info/WIFI_AP_DEF", "nvs/netif_ip_info/WIFI_AP__check",
    "nvs/netif_ip_info/WIFI_STA_DEF", "nvs/netif_ip_info/WIFI_STA_check",
}
BRIDGE_IP = ("WIFI_AP_DEF", "WIFI_STA_DEF")
BRIDGE_CHECK = ("WIFI_AP__check", "WIFI_STA_check")
# The pinned ACME client can persist ARI state in renewal.json. Unknown and
# interrupted atomic temporary paths fail inventory() rather than disappearing.
ACME = {"account.json", "directory.json", "account.pem", "order.json",
        "certkey.pem", "certificate.pem", "renewal.json"}
IMAGE = re.compile(r"(?:img-[0-9a-f]{8}|cat-[0-9a-f]{2}-[01])\.jpg\Z")
MAX_FILES = 128
MAX_FILE = 128 * 1024
MAX_CONTENT = 0x40000 - 8192  # preflight only; LittleFS metadata needs a later runtime test
MAX_NVS_RECORD = 4096
MAX_NVS_CONTENT = 16384
MAX_STAGE_BYTES = MAX_CONTENT + MAX_NVS_CONTENT  # bounded NVS inventory alongside all image bytes
MAX_CAPSULE_BYTES = 0x50000
MESH_HISTORY_SIZES = (2080, 2152)  # MESH_HISTORY_LEGACY_BLOB, MESH_HISTORY_BLOB
DIRECTORIES = {"nvs", "nvs/katmed", "nvs/katmed_web", "nvs/katmed_reset",
               "nvs/netif_ip_info",
               "littlefs", "littlefs/user-images", "littlefs/acme"}


class Invalid(Exception):
    pass


def under_repo(path):
    return path == ROOT or ROOT in path.parents


def private_dir(path):
    s = path.lstat()
    if not stat.S_ISDIR(s.st_mode) or s.st_uid != os.getuid() or s.st_mode & 0o077:
        raise Invalid()


def read_private(path):
    private_dir(path.parent)
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW)
    try:
        s = os.fstat(fd)
        if not stat.S_ISREG(s.st_mode) or s.st_uid != os.getuid() or s.st_mode & 0o077 or s.st_size > MAX_FILE:
            raise Invalid()
        data = bytearray()
        while len(data) < s.st_size:
            chunk = os.read(fd, s.st_size - len(data))
            if not chunk:
                raise Invalid()
            data.extend(chunk)
        if os.read(fd, 1):
            raise Invalid()
        return bytes(data)
    finally:
        os.close(fd)


def allowed(name):
    if name in STATIC:
        return True
    p = Path(name)
    return (len(p.parts) == 3 and p.parts[:2] == ("littlefs", "user-images")
            and bool(IMAGE.fullmatch(p.name))
            and ((p.name.startswith("img-") and 0 < int(p.name[4:12], 16) < 0x80000000)
                 or (p.name.startswith("cat-") and int(p.name[4:6], 16) < 72))) or (len(p.parts) == 3
            and p.parts[:2] == ("littlefs", "acme") and p.name in ACME)


def inventory(folder, package=False):
    private_dir(folder)
    found = {}
    for current, dirs, files in os.walk(folder, topdown=True, followlinks=False):
        base = Path(current)
        private_dir(base)
        for name in dirs:
            path = base / name
            if path.relative_to(folder).as_posix() not in DIRECTORIES:
                raise Invalid()
            private_dir(path)
        for name in files:
            path = base / name
            rel = path.relative_to(folder).as_posix()
            if rel == "source-inventory.json" or (package and rel in ("manifest.json", "canonical-state.bin")):
                continue
            if not allowed(rel) or rel in found or len(found) >= MAX_FILES:
                raise Invalid()
            found[rel] = read_private(path)
    if STATE_PATH not in found:
        raise Invalid()
    declared = json.loads(read_private(folder / "source-inventory.json"))
    actual = {"nvs": sorted(name for name in found if name.startswith("nvs/")),
              "littlefs": sorted(name for name in found if name.startswith("littlefs/"))}
    if declared != actual:
        raise Invalid()
    return found


def compile_bridge(folder):
    binary = folder / "migration-codec"
    cmd = ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1",
           "-I", str(ROOT / "firmware/components/katmed_core/include"),
           "-I", str(ROOT / "firmware/components/katmed_store/include"),
           "-I", str(ROOT / "firmware/components/katmed_mesh/include"),
           str(ROOT / "tools/security_migration_codec.cpp"),
           str(ROOT / "firmware/components/katmed_core/katmed_core.cpp"),
           str(ROOT / "firmware/components/katmed_mesh/katmed_mesh_status.cpp"),
           "-lz", "-o", str(binary)]
    result = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                            timeout=90, check=False)
    if result.returncode:
        raise Invalid()
    return binary


def validated_state(files, bridge):
    state = files[STATE_PATH]
    history = files.get("nvs/katmed/mesh_history")
    if history is not None and len(history) not in MESH_HISTORY_SIZES:
        raise Invalid()
    if history is None:
        history = b""
    request = struct.pack("<I", len(state)) + state + struct.pack("<I", len(history)) + history
    offline = files.get(OFFLINE_STATE_PATH)
    if offline is not None:
        if not offline or len(offline) > MAX_NVS_RECORD:
            raise Invalid()
        request += offline
    result = subprocess.run([str(bridge), "validate"], input=request,
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                            timeout=5, check=False)
    if result.returncode or len(result.stdout) < 8:
        raise Invalid()
    length = struct.unpack_from("<I", result.stdout)[0]
    if length > 4096 or len(result.stdout) < length + 8:
        raise Invalid()
    history_length = struct.unpack_from("<I", result.stdout, length + 4)[0]
    if len(result.stdout) != 8 + length + history_length or history_length != len(history):
        raise Invalid()
    return result.stdout[4:4 + length]


def validate_other(files):
    # The pinned bridge stores esp_netif_ip_info_t as three IPv4 uint32_t
    # fields and conflict_check with nvs_set_u8. An orphan check byte is
    # possible because the bridge erases only the IP blob.
    for key in BRIDGE_IP:
        value = files.get(f"nvs/netif_ip_info/{key}")
        if value is not None and len(value) != 12:
            raise Invalid()
    for key in BRIDGE_CHECK:
        value = files.get(f"nvs/netif_ip_info/{key}")
        if value is not None and value not in (b"\x00", b"\x01"):
            raise Invalid()
    if any(len(value) == 0 for name, value in files.items()
           if name.startswith("littlefs/acme/")):
        raise Invalid()
    auth = files.get("nvs/katmed_web/auth")
    identity = files.get("nvs/katmed_web/identity")
    if auth is not None and identity is None:
        raise Invalid()  # Never silently replace the server identity of a configured Web account.
    if auth is not None:
        if len(auth) != 1112 or struct.unpack_from("<I", auth)[0] != 0x4b574131 or \
                struct.unpack_from("<H", auth, 4)[0] != 1:
            raise Invalid()
        cert_len = struct.unpack_from("<H", auth, 6)[0]
        if cert_len > 1024 or any(auth[88 + cert_len:]) or \
                (cert_len == 0 and any(auth[56:88])) or \
                (cert_len != 0 and hashlib.sha256(auth[88:88 + cert_len]).digest() != auth[56:88]):
            raise Invalid()
    if identity is not None:
        if len(identity) != 1288 or struct.unpack_from("<I", identity)[0] != 0x4b574931:
            raise Invalid()
        key_len, cert_len = struct.unpack_from("<HH", identity, 4)
        if not (0 < key_len <= 256 and 0 < cert_len <= 1024):
            raise Invalid()
        if any(identity[8 + key_len:264]) or any(identity[264 + cert_len:]):
            raise Invalid()
    journal = files.get("nvs/katmed_reset/journal")
    if journal is not None and (len(journal) != 2 or journal[0] != 0 or journal[1] > 5):
        raise Invalid()
    content_bytes = sum(len(value) for name, value in files.items() if name.startswith("littlefs/"))
    if content_bytes > MAX_CONTENT:
        raise Invalid()
    nvs_lengths = [len(value) for name, value in files.items() if name.startswith("nvs/")]
    if sum(nvs_lengths) > MAX_NVS_CONTENT or any(n > MAX_NVS_RECORD for n in nvs_lengths):
        raise Invalid()
    if any(len(value) > MAX_FILE for value in files.values()):
        raise Invalid()


def write_file(path, data):
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
    try:
        with os.fdopen(fd, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
    except BaseException:
        path.unlink(missing_ok=True)
        raise


def publish_new(staging, output):
    """Atomically publish a directory only if its name is still unused (Linux)."""
    renameat2 = getattr(ctypes.CDLL(None, use_errno=True), "renameat2", None)
    if renameat2 is None:
        raise Invalid()
    renameat2.argtypes = (ctypes.c_int, ctypes.c_char_p,
                          ctypes.c_int, ctypes.c_char_p, ctypes.c_uint)
    renameat2.restype = ctypes.c_int
    at_fdcwd = getattr(os, "AT_FDCWD", -100)
    rename_noreplace = 1
    if renameat2(at_fdcwd, os.fsencode(staging), at_fdcwd,
                 os.fsencode(output), rename_noreplace) != 0:
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error))


def manifest(files):
    return {"format": "katmed-semantic-v1", "files": {
        name: {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        for name, data in sorted(files.items())}}


def firmware_capsule(files):
    """Versioned, bounded handoff to the dormant firmware importer.

    The firmware checks the entire inventory again. CRC detects transport
    corruption; it does not authenticate the package or replace manifest SHA.
    """
    records = bytearray()
    for name, data in sorted(files.items()):
        path = name.encode("ascii")
        records += struct.pack("<HHII", len(path), 0, len(data),
                               zlib.crc32(data)) + path + data
    if len(records) + 16 > MAX_CAPSULE_BYTES or len(files) > MAX_FILES:
        raise Invalid()
    return (b"KMI1" + struct.pack("<IHHI", len(records) + 16,
                                 len(files), 0, zlib.crc32(records))
            + records)


def export(source, output, bridge):
    files = inventory(source)
    validate_other(files)
    canonical = validated_state(files, bridge)
    if os.path.lexists(output) or under_repo(output.absolute()) or \
            under_repo(output.resolve()) or not output.parent.exists():
        raise Invalid()
    private_dir(output.parent)
    with tempfile.TemporaryDirectory(prefix=".katmed-migration-", dir=output.parent) as temporary:
        staging = Path(temporary)
        for name, data in files.items():
            write_file(staging / name, data)
        write_file(staging / "source-inventory.json", read_private(source / "source-inventory.json"))
        write_file(staging / "canonical-state.bin", canonical)
        write_file(staging / "manifest.json",
                   json.dumps(manifest(files), sort_keys=True, separators=(",", ":")).encode())
        publish_new(staging, output)


def import_stage(package, output, bridge, max_bytes):
    files = inventory(package, package=True)
    if json.loads(read_private(package / "manifest.json")) != manifest(files):
        raise Invalid()
    validate_other(files)
    canonical = validated_state(files, bridge)
    if canonical != read_private(package / "canonical-state.bin"):
        raise Invalid()
    files[STATE_PATH] = canonical
    if sum(map(len, files.values())) > max_bytes:
        raise Invalid()
    if os.path.lexists(output) or under_repo(output.absolute()) or \
            under_repo(output.resolve()) or not output.parent.exists():
        raise Invalid()
    private_dir(output.parent)
    with tempfile.TemporaryDirectory(prefix=".katmed-migration-", dir=output.parent) as temporary:
        staging = Path(temporary)
        for name, data in files.items():
            write_file(staging / name, data)
        write_file(staging / "firmware-import-v1.bin", firmware_capsule(files))
        publish_new(staging, output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("export", "import-stage"))
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--max-stage-bytes", type=int, default=MAX_STAGE_BYTES)
    args = parser.parse_args()
    os.umask(0o077)
    try:
        if args.max_stage_bytes < 0 or under_repo(args.source.resolve()):
            raise Invalid()
        with tempfile.TemporaryDirectory(prefix="katmed-migration-codec-") as tmp:
            bridge = compile_bridge(Path(tmp))
            if args.action == "export":
                export(args.source, args.output, bridge)
            else:
                import_stage(args.source, args.output, bridge, args.max_stage_bytes)
        print("migration package: staged")
        return 0
    except (Invalid, OSError, ValueError, KeyError, subprocess.TimeoutExpired):
        print("migration package: rejected", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
