"""Opt-in external production OTA public-key header injection."""

import os
from pathlib import Path

Import("env")

header = os.environ.get("ESSOS_OTA_PROD_KEY_HEADER", "")
if header:
    if env.get("PIOENV", "").endswith("-dev"):
        raise RuntimeError("production and development OTA roots cannot be enabled together")
    path = Path(header).expanduser().resolve()
    if not path.is_absolute() or not path.is_file():
        raise RuntimeError("ESSOS_OTA_PROD_KEY_HEADER must name an existing public-key header")
    if any(char in str(path) for char in ('"', "\\", "\n", "\r")):
        raise RuntimeError("public-key header path contains unsupported characters")
    env.Append(CPPDEFINES=[
        ("ESSOS_OTA_PROD_KEY_HEADER", f'\\"{path}\\"'),
    ])
