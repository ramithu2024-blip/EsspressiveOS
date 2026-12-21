# Esspressive OS

Release builds and the current OTA partition safety limitation are documented
in [docs/ota-safety.md](docs/ota-safety.md).

Esspressive OS is an ESP-IDF / FreeRTOS firmware for the ESP32-C3 round
display board with a 240×240 GC9A01 panel and CST816D touch controller. The
current firmware provides a clock/date home screen, Wi-Fi provisioning,
remote appearance assets, and cached offline rendering.

## Install and build

Install PlatformIO Core and the project dependencies, then build:

```sh
pio run -e esp32-c3-os
```

Connect the board over USB and flash firmware with:

```sh
pio run -e esp32-c3-os -t upload
```

Firmware updates write the application and partition table; the defined NVS
and LittleFS partitions are separate and remain in place. Do not use erase-all
or `uploadfs` for a normal firmware update. NVS configuration is retained
unless changed by the WebUI, serial provisioning, or an explicitly staged
installation configuration. Wallpaper, manifest and font caches live in
LittleFS and are retained by application-only updates.

## Central installation configuration

`essos.conf` is the local central installation file. It is Git-ignored because
it can contain plaintext Wi-Fi credentials. Start from the committed template:

```sh
cp essos.conf.example essos.conf
```

Edit the values locally:

```ini
installation_method=preconfigured
wifi_ssid=YOUR_WIFI_NAME
wifi_password=YOUR_WIFI_PASSWORD
timezone=Etc/UTC
assets_repository=ramithu2024-blip/EsspressiveOS-assets
assets_branch=main
```

The manifest URL is resolved automatically to
`https://raw.githubusercontent.com/<assets_repository>/<assets_branch>/appearance.json`.
An optional `appearance_manifest_url` overrides that URL. Optional
`wallpaper_url` overrides the manifest wallpaper. `timezone` is an IANA name
from the firmware's supported selector (for example `Australia/Sydney` or
`America/Los_Angeles`). Firmware translates it to POSIX rules internally and
automatically applies daylight-saving transitions. The selected IANA name is
stored in NVS and shown in diagnostics. The currently supported zones are
listed in [docs/timezones.md](docs/timezones.md).

For preconfigured first installation only, stage and upload this file to
LittleFS:

```sh
python tools/stage_install_config.py
pio run -e esp32-c3-os -t uploadfs
```

The firmware imports only supplied, non-placeholder values into NVS and
removes the staged plaintext file after a successful NVS commit. Missing keys
do not clear saved credentials or settings. **Do not run `uploadfs` for routine
configuration or firmware updates.**

If Wi-Fi has not been configured, connect to the board's `EssOS-Setup` access
point and open <http://192.168.4.1/>. The WebUI saves Wi-Fi, timezone, assets
repository and branch directly to NVS; no filesystem upload is required.
This plain-HTTP form is limited to first-time recovery provisioning. Once
Wi-Fi is configured, it rejects writes; `PUT /api/v1/settings` likewise
returns 403 until paired HTTPS is available. Do not submit edit passwords
over HTTP.
Serial commands are also available at 115200 baud:

```text
wifi <ssid> <password>
wallpaper <https-url>
manifest <https-url>
timezone <IANA-name>
time
install <preconfigured|webui|serial>
status
help
```

Startup logs include the ESP-IDF reset reason, and `status` reports it with
Wi-Fi and heap diagnostics. When the built-in brownout detector reports a
brownout reset, the display shows a red power warning for five seconds before
normal startup continues.

`time` reports UTC, local time, selected timezone, DST state, and the most
recent successful NTP sync. The clock uses a monotonic timer between NTP syncs;
timezone changes affect only local display conversion, not the UTC clock.

For a safe display-only test, build and upload the developer environment:

```sh
pio run -e esp32-c3-os-dev -t upload
pio device monitor -p /dev/ttyACM0 -b 115200
```

Enter `brownout-demo` in the serial monitor. It shows the same warning for
five seconds, then reboots normally; it does not simulate a reset reason or
change power thresholds. The command is excluded from `esp32-c3-os` release
builds.

Configuration and credentials are stored in the NVS namespace `essos`. Do not
erase NVS when updating firmware. The default partition table keeps NVS at
`0x9000` (`0x6000` bytes), OTA metadata at `0xf000`, the factory app at
`0x20000`, and LittleFS at `0x200000`.

## Appearance and system assets

The device loads `appearance.json` and compact BMF1 antialiased glyph batches
from the configured assets repository over verified HTTPS. It caches the last
valid manifest, wallpaper, and font batches in LittleFS for offline operation.
The included default uses a 64 px Fantasque Sans Mono Bold clock and a 20 px
Regular date. The firmware includes only a small recovery font.

Status icons use official Nerd Fonts glyphs rendered to compact antialiased
batches. The generator checks selected text-font coverage and automatically
uses FantasqueSansM Nerd Font as the icon fallback when required; an explicit
`icon_font` override is available. Only `nf-md-wifi_sync`, `nf-md-wifi_alert`,
and `nf-md-wifi_cog` batches persist in LittleFS. Other icon batches are fetched on
demand, held temporarily in RAM, and released when no longer needed. The ESP32
never downloads or stores a complete Nerd Font.

The canonical assets repository, generator, schema, font notices, and detailed
customization/forking guide are at
**[ramithu2024-blip/EsspressiveOS-assets](https://github.com/ramithu2024-blip/EsspressiveOS-assets)**.
Use that repository to fork and customize colours, fonts, sizes, wallpaper,
layout, and generated assets; point this firmware at the fork using
`assets_repository` and `assets_branch` in `essos.conf` or the setup WebUI.

## Hardware support

Verified against the vendor factory sketch:

| Signal | ESP32-C3 GPIO |
| --- | ---: |
| GC9A01 SCLK / MOSI / D/C / CS | 6 / 7 / 2 / 10 |
| Display enable | 3 |
| CST816D SDA / SCL / reset / interrupt | 4 / 5 / 1 / 0 |

The panel is 240×240 GC9A01; touch controller I²C address is `0x15`.
Firmware build verification does not replace testing on the target board.
