#!/usr/bin/env python3
"""Build deterministic compressed copies of the browser scripts for firmware."""

import argparse
import gzip
import struct
import zlib
from pathlib import Path


ASSETS = ("app.js", "i18n.js")
RAW_LIMITS = {"app.js": 128 * 1024, "i18n.js": 143 * 1024}
BLOCK_BYTES = 1024


def encode_blocks(source: bytes) -> bytes:
    # Private flash format: total raw length, then length-prefixed zlib streams.
    # Each stream expands into a single bounded output buffer.
    output = bytearray(struct.pack("<I", len(source)))
    for offset in range(0, len(source), BLOCK_BYTES):
        raw = source[offset:offset + BLOCK_BYTES]
        block = zlib.compress(raw, level=9)
        if zlib.decompress(block) != raw:
            raise ValueError("script block round-trip failed")
        output.extend(struct.pack("<H", len(block)))
        output.extend(block)
    return bytes(output)


def build(source_dir: Path, output_dir: Path, *, blocks: bool = False) -> None:
    output_dir.mkdir(parents=True, exist_ok=True)
    for name in ASSETS:
        source = (source_dir / name).read_bytes()
        if len(source) > RAW_LIMITS[name]:
            raise ValueError(f"script exceeds bounded raw response limit: {name}")
        if blocks:
            (output_dir / f"{name}.blocks").write_bytes(encode_blocks(source))
            continue
        encoded = gzip.compress(source, compresslevel=9, mtime=0)
        if encoded[:4] != b"\x1f\x8b\x08\x00":
            raise ValueError(f"unsupported gzip header for {name}")
        if gzip.decompress(encoded) != source:
            raise ValueError(f"gzip round-trip failed for {name}")
        (output_dir / f"{name}.gz").write_bytes(encoded)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", required=True, type=Path)
    parser.add_argument("--output-dir", required=True, type=Path)
    parser.add_argument("--blocks", action="store_true")
    args = parser.parse_args()
    build(args.source_dir, args.output_dir, blocks=args.blocks)


if __name__ == "__main__":
    main()
