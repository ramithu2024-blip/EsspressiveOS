# Firmware settings API v1

The device serves the settings API on the same local HTTP server as the
provisioning page:

* `GET /api/v1/settings` returns JSON with `version`, `ssid`,
  `wallpaper_url`, `appearance_manifest_url`, `assets_repository`,
  `assets_branch`, `timezone`, and `edit_password_required`.
* `PUT /api/v1/settings` currently returns `403` on the recovery HTTP server.
  It will not read a request body or accept an edit password over plaintext
  HTTP. Writes require the future paired, per-device HTTPS interface. The
  accepted writable fields for that interface will be any subset of those
  settings. Also accepted for compatibility with the hosted client:
  `wifi_ssid`, `wifi_password`, `wallpaper`, `manifest`, `assetsRepository`,
  and `assetsBranch`.
* Protected writes include `edit_password`. The optional
  `new_edit_password` field sets or replaces the edit password (minimum 8
  characters). API responses never include Wi-Fi or edit-password values.

Wallpaper and manifest URLs must use HTTPS. Asset repository and branch names
are validated by firmware before saving. `timezone` is a supported IANA name
(for example `Australia/Sydney`); firmware translates it to POSIX rules and
applies DST automatically. Invalid or unsupported names are rejected without
updating settings. Settings are stored in the existing `essos` NVS namespace;
no NVS erase or partition change is needed.
Cached wallpaper, manifest, and font assets now use SHA-256 content digests as
cache integrity/identity sidecars. Existing cache files without a digest remain
usable and are not erased as part of normal startup or update.

Legacy `POST /save` is limited to first-time recovery provisioning. It rejects
requests once Wi-Fi is configured or edit-password protection is enabled.
Serial settings changes require `auth <edit-password>` first when password
protection is enabled.

If the edit password is forgotten, connect to the device's USB serial console
and run `auth-reset`. This locally clears only the stored edit-password salt and
hash; Wi-Fi, wallpaper, timezone, clock/date settings, and cached assets are
preserved. Physical USB access is required. An absent or incomplete password
record does not enable password protection.

**Transport limitation:** this existing recovery server is HTTP, not TLS.
Edit-password values are PBKDF2-HMAC-SHA-256 (12,000 iterations, random
16-byte salt) hashed before NVS storage. API writes are disabled over HTTP;
the legacy form is available only for initial provisioning. Do not use the
recovery server across an untrusted network.
