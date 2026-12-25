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
setup_brand=EspOS
setup_welcome=Thanks for installing EspOS!
wifi_ssid=YOUR_WIFI_NAME
wifi_password=YOUR_WIFI_PASSWORD
timezone=Etc/UTC
assets_repository=ramithu2024-blip/EsspressiveOS-assets
assets_branch=main
```

`setup_brand` and `setup_welcome` customize the offline EspOS Setup welcome
screen. The separate setup image is built with `pio run -e esp32-c3-setup`;
runtime builds remain `esp32-c3-os` and `esp32-c3-os-dev`.

## Installing the EspOS runtime from Setup

EspOS Setup can install a signed runtime release into the inactive OTA slot.
For a preconfigured installation, set `wifi_ssid`, optional `wifi_password`,
and `runtime_manifest_url` in the private root `essos.conf`, then run
`python tools/stage_install_config.py` and upload that filesystem with
`pio run -e esp32-c3-setup -t uploadfs`. The manifest must be HTTPS and signed
for the `EspOs` / `esp32-c3` target by the OTA public key embedded in Setup.

On the Setup USB screen, choose **INSTALL**, or send `INSTALL` over its local
USB serial console. Setup joins the configured station, verifies the signed
manifest and image using the shared `os_ota_install` implementation, stages
only the inactive application slot, and reboots. A successful runtime health
check marks that image valid; ESP-IDF rollback remains enabled. NVS and
LittleFS are not erased, so the runtime can import the staged configuration.

`esp32-c3-setup` uses only the externally provided production public key when
`ESSOS_OTA_PROD_KEY_HEADER` is configured. `esp32-c3-setup-dev` is explicitly
development-only and uses the existing development signing root. Both paths
retain HTTPS certificate verification and signed-manifest validation. Setup
does not accept image bytes or credentials over the open recovery AP. Without
configured Wi-Fi, manifest, and a matching trust root, installation stops
without changing the active partition.

The manifest URL is resolved automatically to
`https://raw.githubusercontent.com/<assets_repository>/<assets_branch>/appearance.json`.
An optional `appearance_manifest_url` overrides that URL. The manifest's
`wallpaper_url` defines the permanent wallpaper. Baseline JPEGs are supported;
large progressive JPEGs with all final DC coefficients in their first scan can
be rendered at 1:8 scale before cropping. For other images, choose the file in
EspOS Tether, then use **Save baseline JPEG**. Host the exported JPEG and set
its URL in the asset pack or preview it with `wallpaper <url>`. A serial preview
does not save the URL and ends at reboot or with `wallpaper default`.
For a local HTTP preview host, explicitly set
`allow_insecure_wallpapers=true` in `essos.conf`, or enter
`allow_insecure_wallpapers true` over USB serial before setting `wallpaper <url>`.
Disabling it clears an active or pending HTTP preview.
HTTPS wallpapers still verify certificates and cannot redirect to HTTP.
`timezone` is an IANA name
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

When Wi-Fi is not configured, the device scans nearby networks and starts an
`espos-setup` access point, adding a numeric suffix when that SSID is already
visible. The recovery page is intentionally read-only: it rejects writes before
reading request bodies because the AP and HTTP server do not provide an
authenticated encrypted transport. It stops after the station successfully
connects. Until authenticated pairing is implemented, use physical USB serial
for Wi-Fi provisioning; never send credentials over the open setup AP.
Serial commands are also available at 115200 baud:

```text
wifi <ssid> <password>
wallpaper <https-url|default>
allow_insecure_wallpapers <true|false>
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
`0x20000`, and LittleFS at `0x280000`.

## Appearance and system assets

The device loads `appearance.json` and compact BMF1 antialiased glyph batches
from the configured assets repository over verified HTTPS. It caches the last
valid manifest, permanent wallpaper, and font batches in LittleFS for offline
operation. The first-install filesystem includes `factory-wallpaper.rgb565be`;
the device deletes it only after the configured pack's clock/date fonts and
wallpaper are ready. A serial preview uses temporary pixel files with no URL
metadata. They are discarded when replaced, reset to the pack, or at boot.
The included default uses a 64 px Fantasque Sans Mono Bold clock and a 20 px
Regular date. In 12-hour mode, AM/PM is a separate baseline-aligned font batch;
the manifest controls its size, colour, and spacing. Its default size is 25% of
the clock size, and the combined clock/meridiem group is centred without
shrinking the configured clock font. The firmware includes only a small
recovery font.

Status icons use official Nerd Fonts glyphs rendered to compact antialiased
batches. The generator checks selected text-font coverage and automatically
uses FantasqueSansM Nerd Font as the icon fallback when required; an explicit
`icon_font` override is available. Status palettes are separate HTTPS JSON
resources; the device fetches the active clock/date/Wi-Fi colour values only.
The ESP32
never downloads or stores a complete Nerd Font.

The recovery server exposes `GET /api/v1/device` with a stable eFuse-MAC
identifier, `esp32-c3-gc9a01-cst816d` hardware profile, chip revision, firmware
version and protocol version. It is not a secure discovery/session endpoint.
`PUT /api/v1/settings` remains disabled on the plaintext recovery server. The
current firmware does not yet implement the authenticated EspOS Tether session,
USB GUI provisioning, backup/restore, or the interactive touch-first setup.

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
