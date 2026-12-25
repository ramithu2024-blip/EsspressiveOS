#!/usr/bin/env python3
"""Stage the ignored root installation config into PlatformIO's LittleFS data."""

from pathlib import Path
import shutil
import sys

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "essos.conf"
DEST = ROOT / "data" / "essos.conf"
LIMITS = {
    "setup_brand": 31,
    "setup_welcome": 71,
    "wifi_ssid": 32,
    "wifi_password": 64,
    "runtime_manifest_url": 383,
    "allow_insecure_wallpapers": 5,
    "appearance_manifest_url": 255,
    "assets_repository": 95,
    "assets_branch": 63,
    "timezone": 63,
    "clock_format": 3,
    "date_format": 23,
}
METHODS = {"preconfigured", "webui", "serial"}
TIMEZONES = {
    "Etc/UTC",
    "America/Anchorage", "America/Chicago", "America/Denver",
    "America/Los_Angeles", "America/Mexico_City", "America/New_York",
    "America/Phoenix", "America/Sao_Paulo", "America/Toronto",
    "America/Vancouver", "Asia/Bangkok", "Asia/Dubai", "Asia/Hong_Kong",
    "Asia/Kathmandu", "Asia/Kolkata", "Asia/Seoul", "Asia/Shanghai",
    "Asia/Singapore", "Asia/Tokyo", "Australia/Adelaide",
    "Australia/Brisbane", "Australia/Perth", "Australia/Sydney",
    "Europe/Berlin", "Europe/Dublin", "Europe/Helsinki", "Europe/London",
    "Europe/Moscow", "Europe/Paris", "Europe/Reykjavik",
    "Africa/Johannesburg", "Pacific/Auckland", "Pacific/Honolulu",
}
DATE_FORMATS = {
    "%Y-%m-%d", "%d/%m/%Y", "%m/%d/%Y", "%d.%m.%Y",
    "%b %d, %Y", "%d %b %Y", "%A, %B %d", "%a %d %b",
}


def main() -> int:
    if not SOURCE.is_file():
        print("Missing essos.conf. Copy essos.conf.example and set local values.", file=sys.stderr)
        return 1
    values = {}
    for number, line in enumerate(SOURCE.read_text(encoding="utf-8").splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        key, sep, value = line.partition("=")
        if not sep or key not in {*LIMITS, "installation_method"}:
            raise ValueError(f"{SOURCE}:{number}: unknown or malformed setting")
        if key == "installation_method":
            if value not in METHODS:
                raise ValueError(f"{SOURCE}:{number}: expected one of {', '.join(sorted(METHODS))}")
        elif key == "runtime_manifest_url" and (
            not value.startswith("https://") or any(ch.isspace() for ch in value)
        ):
            raise ValueError(f"{SOURCE}:{number}: runtime_manifest_url must be an HTTPS URL")
        elif len(value.encode("utf-8")) > LIMITS[key]:
            raise ValueError(f"{SOURCE}:{number}: {key} exceeds {LIMITS[key]} UTF-8 bytes")
        elif key == "allow_insecure_wallpapers" and value not in {"true", "false"}:
            raise ValueError(f"{SOURCE}:{number}: {key} must be true or false")
        elif key == "assets_repository" and (
            value.count("/") != 1 or any(ch not in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._/" for ch in value)
        ):
            raise ValueError(f"{SOURCE}:{number}: assets_repository must be OWNER/REPOSITORY")
        elif key == "assets_branch" and any(ch not in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._/" for ch in value):
            raise ValueError(f"{SOURCE}:{number}: assets_branch contains unsupported characters")
        elif key == "timezone" and value not in TIMEZONES:
            raise ValueError(
                f"{SOURCE}:{number}: unsupported IANA timezone; choose one of "
                + ", ".join(sorted(TIMEZONES))
            )
        elif key == "clock_format" and value not in {"12h", "24h"}:
            raise ValueError(f"{SOURCE}:{number}: clock_format must be 12h or 24h")
        elif key == "date_format" and value not in DATE_FORMATS:
            raise ValueError(f"{SOURCE}:{number}: unsupported date_format")
        values[key] = value
    method = values.get("installation_method", "preconfigured")
    if method == "preconfigured" and values.get("wifi_ssid") in (None, "", "YOUR_WIFI_NAME"):
        raise ValueError("preconfigured mode requires a real wifi_ssid; replace the example placeholder")
    if values.get("wifi_password") == "YOUR_WIFI_PASSWORD":
        raise ValueError("replace the wifi_password example placeholder before staging")
    DEST.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(SOURCE, DEST)
    print(f"Staged {SOURCE.name} as {DEST.relative_to(ROOT)} (ignored by Git).")
    print("For the runtime image, run `pio run -e esp32-c3-os -t uploadfs`.")
    print("For first-time Setup provisioning, use `pio run -e esp32-c3-setup -t uploadfs`; this replaces LittleFS.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
