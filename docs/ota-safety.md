# OTA safety and current hardware limitation

The staged 4 MiB layout keeps NVS at `0x9000` (24 KiB) and OTA metadata at
`0xf000` (8 KiB), and uses `ota_0` at `0x20000` (1.25 MiB), `ota_1` at
`0x150000` (1.25 MiB), and LittleFS at `0x280000` (1.5 MiB). The current image
is 1,121,608 bytes, leaving 123,576 bytes in each app slot.

The LittleFS partition is mounted at `/littlefs` without formatting when
mount fails. Application files include the permanent wallpaper cache (`pack-wallpaper`),
the first-install `factory-wallpaper.rgb565be` deleted after pack activation,
appearance manifest and clock/date font caches, plus optional configuration
import. Session previews use temporary scratch files without URL metadata that
are removed at boot. Normal firmware updates must not erase or reformat NVS or
LittleFS.

## Migration and OTA status

The partition layout and ESP-IDF bootloader rollback setting are staged in
source only; no device was accessed or flashed. A device must not boot this
layout until the old filesystem has been backed up, validated and repacked at
the new location. Preserve the original full-flash dump and verify the NVS
dump independently. NVS must be copied byte-for-byte, never initialized or
erased. The manifest URL/preferences remain in NVS; the manifest selects the
permanent wallpaper. Derived wallpaper and font caches may be omitted and
refetched. Font cache is capped at 1 MiB,
leaving at least 512 KiB of nominal LittleFS for wallpaper/metadata (before
filesystem overhead).

A tested host extraction/repack/restore procedure still needs a real LittleFS
backup to verify tool behavior and actual occupancy. Do not migrate based only
on these source changes.

SHA-256 artifact checksums detect download corruption but do not authenticate
a publisher: an attacker able to replace both release assets can replace the
checksum too. A firmware updater must validate a trusted signature, chip
target, project/version compatibility and image size before writing, then
use ESP-IDF OTA state rollback after a successful boot. This branch does not
yet contain that updater. The bundled ESP-IDF 6.1.1 mbedTLS exposes Ed25519
constants, but documents PureEdDSA verification as not implemented; it cannot
be treated as a working Ed25519 verifier. Do not use unsigned or checksum-only
device updates.

The separate OOBE Setup target now exposes a local USB/touch-confirmed runtime
install path. It reads station credentials and an HTTPS signed-manifest URL
from the staged private `essos.conf`, then uses the same `os_ota_install`
signature, target, digest, and slot validation as the runtime shell. It writes
only the inactive OTA application slot and relies on the runtime's existing
boot-health confirmation/rollback. This initial-install path is not available
through the open recovery AP. Production trust still requires an externally
provided public-key header; the development-only Setup target uses the
development root.

## Release artifacts

Pushing a `v*` tag runs `.github/workflows/release.yml`, builds the
`esp32-c3-os` firmware and publishes its binary plus `SHA256SUMS` as a GitHub
Release. Verify a downloaded artifact with:

```sh
sha256sum --check SHA256SUMS
```

Signed release artifacts can be installed by the OOBE Setup path when the
device has the matching trusted OTA public key and configured station access.

## Options requiring explicit decision

1. Provide larger flash hardware (at least enough for two app slots plus the
   existing filesystem and overhead), preserving current cache capacity.
2. Approve a one-time partition/cache migration and specify acceptable
   reduced LittleFS capacity. A migration would need a tested backup/restore
   plan and must not erase NVS; absent that, user cache preservation cannot
   be guaranteed.
3. Keep current partition layout and publish releases only, with no rollback
   safe OTA.
