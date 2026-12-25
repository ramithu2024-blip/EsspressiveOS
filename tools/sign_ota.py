#!/usr/bin/env python3
"""Create the signed EspOS OTA manifest accepted by os_ota.c."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--firmware", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--url", required=True, help="HTTPS URL serving the firmware")
    parser.add_argument("--key", type=Path, default=Path.home() /
                        ".local/share/essos-dev-ota/private.pem")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()

    if not re.fullmatch(r"[A-Za-z0-9._+-]{1,31}", args.version):
        parser.error("version must be 1-31 safe ASCII characters")
    if not args.url.startswith("https://") or any(
        ord(c) <= 0x20 or c in '\\"' for c in args.url
    ):
        parser.error("firmware URL must be a safe HTTPS URL")
    if not args.firmware.is_file() or not args.key.is_file():
        parser.error("firmware or private key does not exist")
    if args.key.stat().st_mode & 0o077:
        parser.error("signing key permissions must be 600 (no group/other access)")

    image = args.firmware.read_bytes()
    if len(image) < 4096 or len(image) > 0x130000:
        parser.error("firmware size is outside the ESP32-C3 OTA slot bounds")
    digest = hashlib.sha256(image).hexdigest()
    canonical = (
        f"ESSOS-OTA-V1\nEspOs\nesp32-c3\n{len(image)}\n"
        f"{digest}\n{args.url}\n{args.version}\n"
    ).encode("ascii")
    signed = subprocess.run(
        ["openssl", "dgst", "-sha256", "-sign", str(args.key)],
        input=canonical, check=True, capture_output=True,
    ).stdout.hex()
    manifest = (
        "format=1\nproject=EspOs\ntarget=esp32-c3\n"
        f"version={args.version}\nsize={len(image)}\nsha256={digest}\n"
        f"url={args.url}\nsignature={signed}\n"
    ).encode("ascii")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(manifest)
    os.chmod(args.output, 0o644)
    print(f"Signed {args.firmware} ({len(image)} bytes, sha256={digest})")
    print(f"OTA manifest: {args.output}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except subprocess.CalledProcessError as error:
        print(f"openssl signing failed: {error}", file=sys.stderr)
        raise SystemExit(1)
