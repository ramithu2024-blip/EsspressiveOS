# Firmware settings API v1

The device serves the settings API on the same local HTTP server as the
provisioning page:

* `GET /api/v1/settings` returns JSON with `version`, `ssid`,
  `wallpaper_url`, `appearance_manifest_url`, `assets_repository`,
  `assets_branch`, `timezone`, and `edit_password_required`.
* `PUT /api/v1/settings` accepts a JSON object with any subset of those
  writable settings. Also accepted for compatibility with the hosted client:
  `wifi_ssid`, `wifi_password`, `wallpaper`, `manifest`, `assetsRepository`,
  and `assetsBranch`.
* Protected writes include `edit_password`. The optional
  `new_edit_password` field sets or replaces the edit password (minimum 8
  characters). API responses never include Wi-Fi or edit-password values.

Wallpaper and manifest URLs must use HTTPS. Asset repository and branch names
are validated by firmware before saving. Timezone uses the POSIX `TZ` syntax.
Invalid values are rejected without updating settings. Settings are stored in
the existing `essos` NVS namespace; no NVS erase or migration is performed.
Cached wallpaper, manifest, and font assets now use SHA-256 content digests as
cache integrity/identity sidecars. Existing cache files without a digest remain
usable and are not erased as part of normal startup or update.

Legacy `POST /save` remains supported and uses the same validation and edit
password check. Its `password` input remains the Wi-Fi password; use
`edit_password` for authorization and `new_edit_password` to change the edit
password. Serial settings changes require `auth <edit-password>` first when
password protection is enabled.

**Transport limitation:** this existing provisioning server is HTTP, not TLS.
The password is PBKDF2-HMAC-SHA-256 (12,000 iterations, random 16-byte salt)
hashed before NVS storage, but clients on the same network can observe an
HTTP authorization password. Do not use this API across an untrusted network.
