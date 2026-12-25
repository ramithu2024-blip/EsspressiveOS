#!/usr/bin/env python3
"""Build compact antialiased BMF1 text and Nerd Font icon glyph batches."""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import struct
import zlib
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont
from fontTools.ttLib import TTFont

CLOCK_CHARS = "0123456789:"
MERIDIEM_CHARS = "AMP "
DATE_CHARS = "0123456789:/.-ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz, "
PERSISTENT_ICONS = {"nf-md-wifi_sync", "nf-md-wifi_alert", "nf-md-wifi_cog"}
NERD_GLYPHS = {
    "nf-md-wifi": 0xF05A9,
    "nf-md-wifi_lock": 0xF16BF,
    "nf-md-wifi_lock_open": 0xF16C0,
    "nf-md-wifi_cog": 0xF16BE,
    "nf-md-wifi_alert": 0xF16B5,
    "nf-md-wifi_sync": 0xF16C7,
    "nf-md-connection": 0xF1616,
}
FALLBACK_ICON_FONT = Path("/usr/share/fonts/TTF/FantasqueSansMNerdFontMono-Regular.ttf")
HEADER = struct.Struct("<4sBBHI")       # 12 bytes; BMF2 widens codepoints
RECORD_V1 = struct.Struct("<HBBbbBHH")  # 11 bytes
RECORD_V2 = struct.Struct("<IBBbbBHH")  # 13 bytes


def coverage(source: Path) -> set[int]:
    font = TTFont(source, lazy=True)
    try:
        return set().union(*(set(table.cmap) for table in font["cmap"].tables))
    finally:
        font.close()


def make_batch(source: Path, size: int, glyphs: str) -> bytes:
    face = ImageFont.truetype(str(source), size)
    version = 2 if any(ord(ch) > 0xffff for ch in glyphs) else 1
    record = RECORD_V2 if version == 2 else RECORD_V1
    records = bytearray()
    bitmaps = bytearray()
    cursor = HEADER.size + len(glyphs) * record.size
    for ch in glyphs:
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
        records.extend(record.pack(ord(ch), width, height, x0, y0, advance, cursor, len(packed)))
        bitmaps.extend(packed)
        cursor += len(packed)
    body = bytes(records + bitmaps)
    if len(glyphs) > 255:
        raise ValueError("BMF1 batches support at most 255 glyphs")
    return HEADER.pack(b"BMF2" if version == 2 else b"BMF1", version, len(glyphs), size,
                       zlib.crc32(body) & 0xffffffff) + body


def resolve_font(manifest_path: Path, value: str) -> Path:
    source = Path(value)
    source = source if source.is_absolute() else manifest_path.parent / source
    if not source.is_file():
        raise FileNotFoundError(f"font source not found: {source}")
    return source


def build(manifest_path: Path, output: Path,
          fallback_icon_font: Path = FALLBACK_ICON_FONT) -> None:
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest.get("schema") != 1:
        raise ValueError("Expected manifest schema 1")
    output.mkdir(parents=True, exist_ok=True)
    for name in ("clock", "date"):
        spec = manifest[name]
        source = resolve_font(manifest_path, spec["source"])
        glyphs = CLOCK_CHARS if name == "clock" else DATE_CHARS
        missing = sorted(set(map(ord, glyphs)) - coverage(source))
        if missing:
            raise ValueError(
                f"{name} font lacks required glyphs: "
                f"{', '.join(map(repr, map(chr, missing)))}")
        (output / f"font-{name}.bmf").write_bytes(make_batch(source, spec["size"], glyphs))
    clock_spec = manifest["clock"]
    source = resolve_font(manifest_path, clock_spec["source"])
    meridiem_spec = clock_spec.get("meridiem", {})
    meridiem_size = int(meridiem_spec.get("size", max(1, int(clock_spec["size"]) // 4)))
    if not set(map(ord, MERIDIEM_CHARS)) <= coverage(source):
        raise ValueError("clock font lacks the AM/PM glyphs required for meridiem")
    meridiem_batch = make_batch(source, meridiem_size, MERIDIEM_CHARS)
    meridiem_filename = f"font-meridiem-{hashlib.sha256(meridiem_batch).hexdigest()}.bmf"
    (output / meridiem_filename).write_bytes(meridiem_batch)

    icons = manifest.get("icons", {})
    status = manifest.get("status_bar", {})
    wifi_size = int(status.get("wifi", {}).get("size", 48))
    companion_size = int(status.get("companion", {}).get("size", 48))
    requested = {**{name: {"codepoint": cp, "size": wifi_size, "persistent": name in PERSISTENT_ICONS}
                  for name, cp in NERD_GLYPHS.items()}, **icons}
    for name, item in requested.items():
        item["persistent"] = name in PERSISTENT_ICONS
        item["size"] = companion_size if name == "nf-md-connection" else wifi_size
    text_sources = [resolve_font(manifest_path, manifest[n]["source"])
                    for n in ("clock", "date")]
    override = manifest.get("icon_font")
    icon_source = resolve_font(manifest_path, override) if override else None
    all_needed = {int(item["codepoint"]) for item in requested.values()}
    if icon_source is None and any(not all_needed <= coverage(path) for path in text_sources):
        if not fallback_icon_font.is_file():
            raise FileNotFoundError(
                "selected text font lacks required Nerd Font glyphs and the "
                f"FantasqueSansM Nerd Font fallback is unavailable: {fallback_icon_font}")
        icon_source = fallback_icon_font
    if icon_source is None:
        icon_source = text_sources[0]
    missing = all_needed - coverage(icon_source)
    if missing:
        raise ValueError(f"icon font lacks required Nerd Font codepoints: "
                         + ", ".join(f"U+{cp:04X}" for cp in sorted(missing)))
    icon_files = {}
    for name, item in requested.items():
        cp = int(item["codepoint"])
        size = int(item.get("size", 20))
        batch = make_batch(icon_source, size, chr(cp))
        filename = f"icon-{name}-{hashlib.sha256(batch).hexdigest()}.bmf"
        (output / filename).write_bytes(batch)
        icon_files[name] = filename
    published = dict(manifest)
    for name in ("clock", "date"):
        published[name] = {key: value for key, value in manifest[name].items() if key != "source"}
        published[name]["batch_url"] = f"font-{name}.bmf"
    source_meridiem = manifest["clock"].get("meridiem", {})
    published["clock"]["meridiem"] = {
        "size": meridiem_size,
        "color": source_meridiem.get("color", manifest["clock"].get("color", "clock")),
        "spacing": int(source_meridiem.get("spacing", 8)),
        "batch_url": meridiem_filename,
    }
    published["icons"] = {
        name: {
            "codepoint": int(item["codepoint"]),
            "size": int(item.get("size", 20)),
            "batch_url": icon_files[name],
            "persistent": name in PERSISTENT_ICONS,
        }
        for name, item in requested.items()
    }
    published["icon_font"] = (
        "explicit icon-font override" if override else
        "selected text font" if icon_source in text_sources else
        "FantasqueSansM Nerd Font fallback"
    )
    (output / "appearance-v1.json").write_text(json.dumps(published, indent=2) + "\n", encoding="utf-8")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("--output", type=Path, default=Path("generated-appearance"))
    parser.add_argument("--fallback-icon-font", type=Path, default=FALLBACK_ICON_FONT)
    args = parser.parse_args()
    build(args.manifest, args.output, args.fallback_icon_font)


if __name__ == "__main__":
    main()
