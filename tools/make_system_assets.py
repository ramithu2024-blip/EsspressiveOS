#!/usr/bin/env python3
"""Build the compact Esspressive OS host-generated system assets."""

from __future__ import annotations

import io
import argparse
import struct
import urllib.request
import zlib
import zipfile
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "assets"
WALL_URL = "https://raw.githubusercontent.com/orangci/walls-catppuccin-mocha/master/storm.jpg"
FONT_URL = (
    "https://github.com/belluzj/fantasque-sans/releases/download/v1.8.0/"
    "FantasqueSansMono-Normal.zip"
)
FONT_REGULAR_PATH = "TTF/FantasqueSansMono-Regular.ttf"
FONT_BOLD_PATH = "TTF/FantasqueSansMono-Bold.ttf"
FONT_LICENSE_URL = "https://raw.githubusercontent.com/belluzj/fantasque-sans/master/LICENSE.txt"
GLYPHS = "-:0123456789"
FACES = ((16, FONT_REGULAR_PATH), (64, FONT_BOLD_PATH))
HEADER = struct.Struct("<4sBBBBHHI")
RECORD = struct.Struct("<BBBbbBHH")


def fetch(url: str) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "EsspressiveOS-asset-builder"})
    with urllib.request.urlopen(req, timeout=60) as response:
        return response.read()


def make_wallpaper() -> None:
    source = Image.open(io.BytesIO(fetch(WALL_URL))).convert("RGB")
    side = min(source.size)
    left = (source.width - side) // 2
    top = (source.height - side) // 2
    image = source.crop((left, top, left + side, top + side))
    image = image.resize((240, 240), Image.Resampling.LANCZOS)
    out = bytearray()
    for r, g, b in image.getdata():
        rgb565 = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        out.extend(struct.pack(">H", rgb565))
    assert len(out) == 240 * 240 * 2
    (OUT / "storm-240x240-rgb565be.bin").write_bytes(out)
    image.save(OUT / "storm-240x240-preview.png")


def make_font() -> None:
    archive = zipfile.ZipFile(io.BytesIO(fetch(FONT_URL)))
    font_sources = [(size, ImageFont.truetype(io.BytesIO(archive.read(path)), size))
                    for size, path in FACES]
    face_data: list[tuple[int, list[tuple[int, int, int, int, int, int, bytes]]]] = []
    for size, face in font_sources:
        glyphs = []
        for ch in GLYPHS:
            x0, y0, x1, y1 = face.getbbox(ch, anchor="ls")
            width, height = max(1, x1 - x0), max(1, y1 - y0)
            mask = Image.new("1", (width, height), 0)
            ImageDraw.Draw(mask).text((-x0, -y0), ch, font=face, fill=1, anchor="ls")
            packed = bytearray((width * height + 7) // 8)
            for y in range(height):
                for x in range(width):
                    if mask.getpixel((x, y)):
                        bit = y * width + x
                        packed[bit >> 3] |= 0x80 >> (bit & 7)
            advance = round(face.getlength(ch))
            glyphs.append((ord(ch), width, height, x0, y0, advance, bytes(packed)))
        face_data.append((size, glyphs))

    header_len = HEADER.size
    table_len = len(GLYPHS) * len(FACES) * RECORD.size
    cursor = header_len + table_len
    records = bytearray()
    bitmap = bytearray()
    for _, glyphs in face_data:
        for code, width, height, xoff, yoff, advance, packed in glyphs:
            if not -128 <= xoff <= 127 or not -128 <= yoff <= 127:
                raise ValueError(f"font metric out of range for {chr(code)!r}")
            records.extend(RECORD.pack(code, width, height, xoff, yoff, advance, cursor, len(packed)))
            bitmap.extend(packed)
            cursor += len(packed)

    body = bytes(records + bitmap)
    crc = zlib.crc32(body) & 0xFFFFFFFF
    header = HEADER.pack(b"ESF1", 1, len(FACES), len(GLYPHS), 0,
                         FACES[0][0], FACES[1][0], crc)
    (OUT / "fantasque-clock-font.bin").write_bytes(header + body)
    (OUT / "FantasqueSansMono-LICENSE.txt").write_bytes(fetch(FONT_LICENSE_URL))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--font-only", action="store_true",
                        help="regenerate only the bitmap font and its licence")
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    if not args.font_only:
        make_wallpaper()
    make_font()


if __name__ == "__main__":
    main()
