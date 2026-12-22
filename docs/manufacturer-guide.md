# Manufacturer preparation guide

EspOS targets the ESP32-C3 with a 240×240 GC9A01 display and CST816D touch
controller. The current hardware profile is
`esp32-c3-gc9a01-cst816d`; other boards need an explicit profile and pin map
before use. Do not assume that compatible display dimensions imply compatible
SPI, touch, reset, or power wiring.

## Factory image

1. Build the release environment with `pio run -e esp32-c3-os`.
2. Validate the image on the exact board revision and its display/touch wiring.
3. Install with the board's supported USB flashing path. Normal application
   updates must not erase NVS or LittleFS. Do not use `erase-all` or `uploadfs`
   as a factory reset or update shortcut.
4. For a preconfigured batch, create a private `essos.conf` from
   `essos.conf.example`, stage it with `python tools/stage_install_config.py`,
   and include it in the factory filesystem image. This file contains plaintext
   credentials until the device imports it and removes it; protect build
   artifacts and never commit the populated file.
5. Verify the imported settings, boot, panel, touch, Wi-Fi, timezone, and
   appearance URLs on a sample unit before production.

The public template intentionally contains placeholders, not customer or
manufacturer credentials. Per-device provisioning and fully configurable
branding/welcome messages are not yet implemented. The first-boot network page
is read-only because it has no authenticated encrypted transport. Use physical
USB serial for current Wi-Fi setup; do not collect credentials over the open
recovery AP.

## Recovery and backups

The existing OTA slots and LittleFS/NVS layout are documented in
`ota-safety.md`. An application-only flash preserves those data partitions.
Full-flash backup/restore, customer-facing recovery, cryptographically paired
Tether sessions, and restore compatibility checks are not yet supported. Never
erase NVS, LittleFS, or unrelated partitions without an explicit approved
recovery procedure and a verified device backup.
