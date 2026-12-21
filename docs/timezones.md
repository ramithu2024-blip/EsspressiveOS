# Supported timezones

Configuration uses these IANA names; the ESP32-C3 translates each to a
POSIX `TZ` rule at runtime. DST rules are applied by the C library from UTC
timestamps and do not alter the UTC clock.

- `Etc/UTC`
- `Africa/Johannesburg`
- `America/Anchorage`
- `America/Chicago`
- `America/Denver`
- `America/Los_Angeles`
- `America/Mexico_City`
- `America/New_York`
- `America/Phoenix`
- `America/Sao_Paulo`
- `America/Toronto`
- `America/Vancouver`
- `Asia/Bangkok`
- `Asia/Dubai`
- `Asia/Hong_Kong`
- `Asia/Kathmandu`
- `Asia/Kolkata`
- `Asia/Seoul`
- `Asia/Shanghai`
- `Asia/Singapore`
- `Asia/Tokyo`
- `Australia/Adelaide`
- `Australia/Brisbane`
- `Australia/Perth`
- `Australia/Sydney`
- `Europe/Berlin`
- `Europe/Dublin`
- `Europe/Helsinki`
- `Europe/London`
- `Europe/Moscow`
- `Europe/Paris`
- `Europe/Reykjavik`
- `Pacific/Auckland`
- `Pacific/Honolulu`

ESP-IDF does not provide the complete IANA tz database, so names outside this
list are intentionally rejected instead of accepting rules the firmware cannot
reliably interpret. The firmware map, captive portal, hosted WebUI, companion
app, and `tools/stage_install_config.py` validation list must stay in sync.

Host-side transition checks:

```sh
cc -D_DEFAULT_SOURCE -std=c11 -Wall -Wextra -Werror \
  test/timezone_host_test.c src/os_timezone.c -o /tmp/opencode/timezone-host-test
/tmp/opencode/timezone-host-test
```
