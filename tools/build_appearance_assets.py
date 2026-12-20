#!/usr/bin/env python3
"""Build BMF1 4-bit glyph batches referenced by an appearance manifest."""
from __future__ import annotations

import argparse
import io
import json
import struct
import zlib
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

CHARS = "0123456789:-"
HEADER = struct.Struct("<4sBBHI")       # 12 bytes
RECORD = struct.Struct("<HBBbbBHH")     # 11 bytes


def make_batch(source: Path, size: int) -> bytes:
    face = ImageFont.truetype(str(source), size)
    records = bytearray()
    bitmaps = bytearray()
    cursor = HEADER.size + len(CHARS) * RECORD.size
    for ch in CHARS:
        x0, y0, x1, y1 = face.getbbox(ch, anchor="ls")
        width, height = max(1, x1 - x0), max(1, y1 - y0)
        mask = Image.new("L", (width, height), 0)
        ImageDraw.Draw(mask).text((-x0, -y0), ch, font=face, fill=255, anchor="ls")
        coverage = [round(pixel * 15 / 255) for pixel in mask.getdata()]
        packed = bytearray((len(coverage) + 1) // 2)
        for i, alpha in enumerate(coverage):
            packed[i // 2] |= alpha << (4 if i % 2 == 0 else 0)
        advance = round(face.getlength(ch))
        if width > 255 or height > 255 or advance > 255 or not (-128 <= x0 <= 127 and -128 <= y0 <= 127):
            raise ValueError(f"glyph metrics out of range for {ch!r} at {size}px")
        if cursor + len(packed) > 0xffff:
            raise ValueError("BMF1 offsets exceed 16-bit range")
        records.extend(RECORD.pack(ord(ch), width, height, x0, y0, advance, cursor, len(packed)))
        bitmaps.extend(packed)
        cursor += len(packed)
    body = bytes(records + bitmaps)
    return HEADER.pack(b"BMF1", 1, len(CHARS), size, zlib.crc32(body) & 0xffffffff) + body


def build(manifest_path: Path, output: Path) -> None:
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest.get("schema") != 1:
        raise ValueError("Expected manifest schema 1")
    output.mkdir(parents=True, exist_ok=True)
    for name in ("clock", "date"):
        spec = manifest[name]
        # A source file can be supplied as a local path, or a URL. URL resources are
        # fetched only when explicitly named by the user in their manifest.
        source = Path(spec["source"])
        if source.is_absolute() or (manifest_path.parent / source).is_file():
            source = source if source.is_absolute() else manifest_path.parent / source
        else:
            raise FileNotFoundError(f"{name}.source must name a local font file: {source}")
        (output / f"font-{name}.bmf").write_bytes(make_batch(source, spec["size"]))
    published = dict(manifest)
    for name in ("clock", "date"):
        published[name] = {key: value for key, value in manifest[name].items() if key != "source"}
        published[name]["batch_url"] = f"font-{name}.bmf"
    (output / "appearance-v1.json").write_text(json.dumps(published, indent=2) + "\n", encoding="utf-8")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("--output", type=Path, default=Path("generated-appearance"))
    args = parser.parse_args()
    build(args.manifest, args.output)


if __name__ == "__main__":
    main()
