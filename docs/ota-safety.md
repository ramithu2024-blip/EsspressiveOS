# OTA safety and current hardware limitation

The ESP32-C3 OS image uses a 4 MiB flash layout: NVS at `0x9000` (24 KiB),
OTA metadata at `0xf000` (8 KiB), one factory app at `0x20000` (1.875 MiB),
and LittleFS at `0x200000` (2 MiB). This layout has no OTA app slots.

The LittleFS partition is mounted at `/littlefs` without formatting when
mount fails. Application files include user wallpaper data (`wallpaper.jpg`,
`wallpaper.rgb565`, `wallpaper.url`), system wallpaper cache
(`system-wallpaper.rgb565be`), appearance manifest and clock/date font caches,
plus optional configuration import. Normal firmware updates must not erase or
reformat NVS or LittleFS.

## Why OTA is not enabled yet

Rollback-safe ESP-IDF OTA needs two app slots and `otadata`. The existing
single 1.875 MiB app slot cannot be updated in-place safely or roll back.
Keeping two equally sized slots would take 3.75 MiB, before bootloader,
partition table, NVS, otadata and filesystem; it cannot fit in 4 MiB while
retaining the current 2 MiB LittleFS. Reducing LittleFS or changing partition
offsets would be a one-time migration which can invalidate existing cache and
user data. There is no measured LittleFS occupancy or proven migration/backup
path in this repository. Consequently no partition table, app OTA code,
rollback config, NVS, LittleFS or eFuse setting has been changed.

SHA-256 artifact checksums detect download corruption but do not authenticate
a publisher: an attacker able to replace both release assets can replace the
checksum too. A firmware updater must validate a trusted signature, chip
target, project/version compatibility and image size before writing, then
use ESP-IDF OTA state rollback after a successful boot. None of those operations
are safely available with the current partition layout.

## Release artifacts

Pushing a `v*` tag runs `.github/workflows/release.yml`, builds the
`esp32-c3-os` firmware and publishes its binary plus `SHA256SUMS` as a GitHub
Release. Verify a downloaded artifact with:

```sh
sha256sum --check SHA256SUMS
```

This release workflow does not imply the device can install the image over
the air. Until a data-preserving migration is explicitly approved, firmware
installation remains a separately managed operation.

## Options requiring explicit decision

1. Provide larger flash hardware (at least enough for two app slots plus the
   existing filesystem and overhead), preserving current cache capacity.
2. Approve a one-time partition/cache migration and specify acceptable
   reduced LittleFS capacity. A migration would need a tested backup/restore
   plan and must not erase NVS; absent that, user cache preservation cannot
   be guaranteed.
3. Keep current partition layout and publish releases only, with no rollback
   safe OTA.
