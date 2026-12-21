#include "os_network.h"
#include "os_wallpaper.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_wifi.h"
#include "freertos/event_groups.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os_time.h"
#include "os_timezone.h"

static const char *TAG = "network";
static os_config_t *active_config;
static volatile bool connected;
static volatile os_network_status_t network_status;
static volatile bool sntp_started;
static EventGroupHandle_t wifi_events;
static bool apply_settings(os_config_t *target, const os_config_t *candidate,
                           const char *edit_password);
#define WIFI_UP BIT0
#define WIFI_RETRY BIT1

static const char provision_html[] =
    "<!doctype html><meta name='viewport' content='width=device-width'>"
    "<title>Esspressive OS setup</title><h2>Esspressive OS Wi-Fi</h2>"
    "<form method='post' action='/save'>"
    "Network <input name='ssid' maxlength='32'><br>"
    "Password <input name='password' type='password' maxlength='64'><br>"
    "Wallpaper URL <input name='wallpaper' size='48'><br>"
    "Timezone (IANA) <select name='timezone'>"
    "<option>Etc/UTC</option><option>America/Los_Angeles</option>"
    "<option>America/Denver</option><option>America/Chicago</option>"
    "<option>America/New_York</option><option>America/Toronto</option>"
    "<option>America/Phoenix</option><option>America/Mexico_City</option>"
    "<option>America/Sao_Paulo</option><option>America/Anchorage</option>"
    "<option>America/Vancouver</option><option>Asia/Tokyo</option>"
    "<option>Asia/Seoul</option><option>Asia/Shanghai</option>"
    "<option>Asia/Hong_Kong</option><option>Asia/Singapore</option>"
    "<option>Asia/Bangkok</option><option>Asia/Kolkata</option>"
    "<option>Asia/Kathmandu</option><option>Asia/Dubai</option>"
    "<option>Australia/Perth</option><option>Australia/Brisbane</option>"
    "<option>Australia/Adelaide</option><option>Australia/Sydney</option>"
    "<option>Europe/Reykjavik</option><option>Europe/London</option>"
    "<option>Europe/Dublin</option><option>Europe/Paris</option>"
    "<option>Europe/Berlin</option><option>Europe/Helsinki</option>"
    "<option>Europe/Moscow</option><option>Africa/Johannesburg</option>"
    "<option>Pacific/Honolulu</option><option>Pacific/Auckland</option>"
    "</select><br>"
    "Clock format <select name='clock_format'><option value='24h'>24-hour</option>"
    "<option value='12h'>12-hour with AM/PM</option></select><br>"
    "Date format <select name='date_format'>"
    "<option value='%Y-%m-%d'>YYYY-MM-DD</option><option value='%d/%m/%Y'>DD/MM/YYYY</option>"
    "<option value='%m/%d/%Y'>MM/DD/YYYY</option><option value='%d.%m.%Y'>DD.MM.YYYY</option>"
    "<option value='%b %d, %Y'>Mon DD, YYYY</option><option value='%d %b %Y'>DD Mon YYYY</option>"
    "<option value='%A, %B %d'>Weekday, Month DD</option><option value='%a %d %b'>Weekday DD Mon</option>"
    "</select><br>"
    "Assets repository (OWNER/REPO) <input name='assets_repository' maxlength='95'><br>"
    "Assets branch <input name='assets_branch' maxlength='63'><br>"
    "Manifest override (optional) <input name='manifest' maxlength='255' size='48'><br>"
    "Edit password (if configured) <input name='edit_password' type='password' maxlength='127'><br>"
    "Set/change edit password (optional, 8+ chars) <input name='new_edit_password' type='password' maxlength='127'><br>"
    "<button>Save and connect</button></form>";

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (active_config->ssid[0]) {
            network_status = OS_NETWORK_CONNECTING;
            esp_wifi_connect();
        } else network_status = OS_NETWORK_UNCONFIGURED;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        connected = false;
        network_status = active_config->ssid[0] ?
                         OS_NETWORK_DISCONNECTED : OS_NETWORK_UNCONFIGURED;
        xEventGroupClearBits(wifi_events, WIFI_UP);
        xEventGroupSetBits(wifi_events, WIFI_RETRY);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        connected = true;
        network_status = OS_NETWORK_CONNECTED;
        xEventGroupSetBits(wifi_events, WIFI_UP);
        ESP_LOGI(TAG, "Wi-Fi connected");
        if (!sntp_started) {
            esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
            esp_sntp_set_sync_mode(SNTP_SYNC_MODE_SMOOTH);
            esp_sntp_set_time_sync_notification_cb(os_time_note_sync);
            esp_sntp_setservername(0, "pool.ntp.org");
            // Keep the system wall clock disciplined after the initial
            // synchronization. ESP-IDF's time()/gettimeofday() clock is
            // monotonic-backed between SNTP corrections.
            esp_sntp_setservername(1, "time.google.com");
            esp_sntp_setservername(2, "time.cloudflare.com");
            esp_sntp_set_sync_interval(60 * 60 * 1000);
            esp_sntp_init();
            sntp_started = true;
        }
    }
}

bool os_network_connected(void) { return connected; }
os_network_status_t os_network_status(void) { return network_status; }

os_network_security_t os_network_security(void)
{
    if (!connected) return OS_NETWORK_SECURITY_UNKNOWN;
    wifi_ap_record_t ap = {0};
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK)
        return OS_NETWORK_SECURITY_UNKNOWN;
    return ap.authmode == WIFI_AUTH_OPEN ? OS_NETWORK_SECURITY_OPEN :
                                           OS_NETWORK_SECURITY_SECURED;
}

#ifdef ESSOS_DEV_DIAGNOSTICS
bool os_network_test_disconnect(void)
{
    return connected && esp_wifi_disconnect() == ESP_OK;
}
#endif

esp_err_t os_network_update(os_config_t *current, const os_config_t *candidate,
                            const char *edit_password)
{
    if (!current || !candidate) return ESP_ERR_INVALID_ARG;
    if (!apply_settings(current, candidate, edit_password))
        return os_config_edit_password_required() ? ESP_ERR_INVALID_STATE :
                                                    ESP_ERR_INVALID_ARG;
    return ESP_OK;
}

static bool apply_settings(os_config_t *target, const os_config_t *candidate,
                           const char *edit_password)
{
    if (!target || !candidate ||
        (os_config_edit_password_required() &&
         !os_config_edit_password_matches(edit_password)) ||
        !os_config_valid(candidate)) return false;
    os_config_t next = *candidate;
    bool wifi_changed = strcmp(target->ssid, next.ssid) ||
                        strcmp(target->password, next.password);
    next.edit_password[0] = 0;
    if (os_config_save(&next) != ESP_OK) return false;
    *target = next;
    (void)os_timezone_apply(next.timezone);
    if (wifi_changed) {
        wifi_config_t sta = {0};
        strlcpy((char *)sta.sta.ssid, next.ssid, sizeof(sta.sta.ssid));
        strlcpy((char *)sta.sta.password, next.password, sizeof(sta.sta.password));
        if (esp_wifi_set_config(WIFI_IF_STA, &sta) == ESP_OK) {
            (void)esp_wifi_disconnect();
            if (next.ssid[0]) (void)esp_wifi_connect();
        }
    }
    return true;
}

esp_err_t os_network_apply(const os_config_t *config)
{
    if (!config || !config->ssid[0]) return ESP_ERR_INVALID_ARG;
    *active_config = *config;
    wifi_config_t sta = {0};
    strlcpy((char *)sta.sta.ssid, config->ssid, sizeof(sta.sta.ssid));
    strlcpy((char *)sta.sta.password, config->password, sizeof(sta.sta.password));
    sta.sta.threshold.authmode = WIFI_AUTH_OPEN;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &sta);
    if (err == ESP_OK) {
        esp_wifi_disconnect();
        err = esp_wifi_connect();
    }
    return err;
}

static void reconnect_task(void *arg)
{
    unsigned retries = 0;
    while (1) {
        xEventGroupWaitBits(wifi_events, WIFI_RETRY, pdTRUE, pdFALSE, portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(2000));
        if (connected) {
            ESP_LOGI(TAG, "Wi-Fi recovered before retry; skipping reconnect");
            continue;
        }
        if (++retries == 1 || retries % 5 == 0)
            ESP_LOGI(TAG, "stack high-water task=%s phase=wifi-reconnect-%u min-free=%u bytes",
                     pcTaskGetName(NULL), retries,
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
        if (active_config->ssid[0]) (void)esp_wifi_connect();
    }
}

static esp_err_t portal_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, provision_html, HTTPD_RESP_USE_STRLEN);
}

static bool form_value(const char *body, const char *key, char *out, size_t cap)
{
    if (!body || !key || !out || !cap) return false;
    out[0] = 0;
    const char *p = body;
    size_t key_len = strlen(key);
    while (*p) {
        const char *end = strchr(p, '&');
        if (!end) end = p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        if (eq && (size_t)(eq - p) == key_len && !memcmp(p, key, key_len)) {
            p = eq + 1;
            break;
        }
        if (!*end) return true;
        p = end + 1;
    }
    size_t n = 0;
    while (*p && *p != '&') {
        if (n + 1 >= cap) return false;
        if (*p == '+') out[n++] = ' ';
        else if (*p == '%' && p[1] && p[2]) {
            if (!isxdigit((unsigned char)p[1]) || !isxdigit((unsigned char)p[2]))
                return false;
            char hex[3] = {p[1], p[2], 0};
            char *tail;
            unsigned long decoded = strtoul(hex, &tail, 16);
            if (*tail || decoded == 0) return false;
            out[n++] = (char)decoded;
            p += 2;
        } else if (*p == '%') return false;
        else out[n++] = *p;
        ++p;
    }
    out[n] = 0;
    return true;
}

static esp_err_t portal_save(httpd_req_t *req)
{
    // This recovery form is deliberately limited to first-time provisioning.
    // Normal settings edits require a transport-authenticated HTTPS endpoint;
    // never send an edit password or overwrite an established install via HTTP.
    if (active_config->ssid[0] || os_config_edit_password_required())
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN,
                                   "Use the paired HTTPS settings interface");
    char body[2048] = {0};
    if (req->content_len <= 0 || req->content_len >= (int)sizeof(body))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid form");
    size_t total = 0;
    while (total < (size_t)req->content_len) {
        int got = httpd_req_recv(req, body + total, req->content_len - total);
        if (got <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Read failed");
        total += (size_t)got;
    }
    body[total] = 0;
    os_config_t next = *active_config;
    char old_ssid[OS_WIFI_SSID_MAX];
    strlcpy(old_ssid, next.ssid, sizeof(old_ssid));
    char old_repo[OS_ASSETS_REPO_MAX], old_branch[OS_ASSETS_BRANCH_MAX];
    strlcpy(old_repo, next.assets_repository, sizeof(old_repo));
    strlcpy(old_branch, next.assets_branch, sizeof(old_branch));
    char entered_ssid[OS_WIFI_SSID_MAX] = {0};
    char entered_password[OS_WIFI_PASS_MAX] = {0};
    char edit_password[OS_EDIT_PASSWORD_MAX] = {0};
    char new_edit_password[OS_EDIT_PASSWORD_MAX] = {0};
    if (!form_value(body, "ssid", entered_ssid, sizeof(entered_ssid)) ||
        !form_value(body, "password", entered_password, sizeof(entered_password)) ||
        !form_value(body, "edit_password", edit_password, sizeof(edit_password)) ||
        !form_value(body, "new_edit_password", new_edit_password, sizeof(new_edit_password)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid form value");
    if (entered_ssid[0]) strlcpy(next.ssid, entered_ssid, sizeof(next.ssid));
    if (entered_password[0]) strlcpy(next.password, entered_password, sizeof(next.password));
    else if (entered_ssid[0] && strcmp(old_ssid, entered_ssid))
        next.password[0] = 0;
    char optional[OS_ASSETS_REPO_MAX];
    optional[0] = 0;
    if (!form_value(body, "timezone", optional, sizeof(optional)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid timezone");
    if (optional[0]) strlcpy(next.timezone, optional, sizeof(next.timezone));
    optional[0] = 0;
    if (!form_value(body, "clock_format", optional, sizeof(optional)) ||
        (optional[0] && strcmp(optional, "12h") && strcmp(optional, "24h")))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid clock format");
    if (optional[0]) next.clock_24_hour = !strcmp(optional, "24h");
    optional[0] = 0;
    if (!form_value(body, "date_format", optional, sizeof(optional)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid date format");
    if (optional[0]) strlcpy(next.date_format, optional, sizeof(next.date_format));
    optional[0] = 0;
    if (!form_value(body, "assets_repository", optional, sizeof(optional)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid assets repository");
    if (optional[0]) strlcpy(next.assets_repository, optional,
                             sizeof(next.assets_repository));
    optional[0] = 0;
    if (!form_value(body, "assets_branch", optional, sizeof(optional)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid assets branch");
    if (optional[0]) strlcpy(next.assets_branch, optional, sizeof(next.assets_branch));
    char value[512];
    value[0] = 0;
    if (!form_value(body, "wallpaper", value, sizeof(value)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid wallpaper URL");
    if (value[0] && strncmp(value, "https://", 8))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Wallpaper must use HTTPS");
    if (strlen(value) >= sizeof(next.wallpaper_url))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Wallpaper URL too long");
    if (value[0]) strlcpy(next.wallpaper_url, value, sizeof(next.wallpaper_url));
    value[0] = 0;
    if (!form_value(body, "manifest", value, sizeof(value)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid manifest URL");
    if (value[0] && strncmp(value, "https://", 8))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Manifest must use HTTPS");
    if (strlen(value) >= sizeof(next.appearance_manifest_url))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Manifest URL too long");
    if (value[0]) strlcpy(next.appearance_manifest_url, value,
                          sizeof(next.appearance_manifest_url));
    else if (strcmp(old_repo, next.assets_repository) ||
             strcmp(old_branch, next.assets_branch))
        strlcpy(next.appearance_manifest_url, OS_DEFAULT_MANIFEST_URL,
                sizeof(next.appearance_manifest_url));
    next.install_method = OS_INSTALL_WEBUI;
    if (new_edit_password[0] &&
        (strlen(new_edit_password) < 8 ||
         strlen(new_edit_password) >= sizeof(new_edit_password)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Edit password rejected");
    if (!apply_settings(active_config, &next, edit_password))
        return httpd_resp_send_err(req, os_config_edit_password_required() ?
            HTTPD_401_UNAUTHORIZED : HTTPD_400_BAD_REQUEST, "Settings rejected");
    if (new_edit_password[0] &&
        os_config_set_edit_password(new_edit_password) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Edit password rejected");
    os_wallpaper_start(active_config);
    os_wallpaper_refresh_appearance(active_config);
    return httpd_resp_sendstr(req, "Saved. Connecting to Wi-Fi; you can close this page.");
}

static esp_err_t api_settings_get(httpd_req_t *req)
{
    const os_config_t *c = active_config;
    // The ESP-IDF HTTP server task has a small stack. Keep serialization
    // buffers static rather than consuming several KiB on the request stack.
    // Handlers are dispatched serially by this server task.
    static char response[1800];
    static char fields[1400];
    const char *values[] = {c->ssid, c->wallpaper_url, c->appearance_manifest_url,
        c->assets_repository, c->assets_branch, c->timezone, c->date_format,
        c->clock_24_hour ? "24h" : "12h"};
    const char *names[] = {"ssid", "wallpaper_url", "appearance_manifest_url",
        "assets_repository", "assets_branch", "timezone", "date_format", "clock_format"};
    size_t used = 0;
    fields[0] = 0;
    for (size_t i = 0; i < 8; ++i) {
        int n = snprintf(fields + used, sizeof(fields) - used, "%s\"%s\":\"",
                         i ? "," : "", names[i]);
        if (n < 0 || (size_t)n >= sizeof(fields) - used)
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Response too large");
        used += (size_t)n;
        for (const unsigned char *p = (const unsigned char *)values[i]; *p; ++p) {
            const char *escape = *p == '"' ? "\\\"" : *p == '\\' ? "\\\\" :
                                 *p == '\n' ? "\\n" : *p == '\r' ? "\\r" : NULL;
            size_t need = escape ? 2 : (*p < 0x20 ? 6 : 1);
            if (used + need + 2 >= sizeof(fields))
                return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Response too large");
            if (escape) { fields[used++] = escape[0]; fields[used++] = escape[1]; }
            else if (*p < 0x20) { used += (size_t)sprintf(fields + used, "\\u%04x", *p); }
            else fields[used++] = (char)*p;
        }
        fields[used++] = '"';
        fields[used] = 0;
    }
    int response_len = snprintf(response, sizeof(response),
        "{\"version\":1,%s,\"edit_password_required\":%s}",
        fields, os_config_edit_password_required() ? "true" : "false");
    if (response_len < 0 || (size_t)response_len >= sizeof(response))
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Response too large");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, response);
}

#if 0 /* Used when the paired HTTPS settings endpoint is implemented. */
static bool json_string_field(const char *json, const char *key, char *out, size_t cap)
{
    char needle[80];
    if (snprintf(needle, sizeof(needle), "\"%s\"", key) >= (int)sizeof(needle))
        return false;
    const char *p = strstr(json, needle);
    if (!p) return true;
    const char *before = p;
    while (before > json && (before[-1] == ' ' || before[-1] == '\t' ||
           before[-1] == '\r' || before[-1] == '\n')) --before;
    if (before > json && before[-1] != '{' && before[-1] != ',') return false;
    p += strlen(needle);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p++ != ':') return false;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p++ != '"') return false;
    size_t n = 0;
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        if (c == '\\') {
            c = (unsigned char)*p++;
            if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t';
            else if (c != '"' && c != '\\' && c != '/') return false;
        }
        if (c < 0x20 || n + 1 >= cap) return false;
        out[n++] = (char)c;
    }
    if (*p != '"') return false;
    out[n] = 0;
    return true;
}

static const char *json_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    return p;
}

static const char *json_skip_quoted(const char *p)
{
    if (*p++ != '"') return NULL;
    while (*p) {
        unsigned char c = (unsigned char)*p++;
        if (c == '"') return p;
        if (c < 0x20) return NULL;
        if (c == '\\') {
            c = (unsigned char)*p++;
            if (c == 'u') {
                for (int i = 0; i < 4; ++i) {
                    c = (unsigned char)*p++;
                    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                          (c >= 'A' && c <= 'F'))) return NULL;
                }
            } else if (c != '"' && c != '\\' && c != '/' && c != 'b' &&
                       c != 'f' && c != 'n' && c != 'r' && c != 't') return NULL;
        }
    }
    return NULL;
}

static bool valid_flat_json_object(const char *json)
{
    const char *starts[20];
    size_t lengths[20], count = 0;
    const char *p = json_ws(json);
    if (*p++ != '{') return false;
    p = json_ws(p);
    if (*p == '}') return *json_ws(p + 1) == 0;
    while (*p) {
        const char *key_start = p;
        p = json_skip_quoted(p);
        if (!p) return false;
        size_t key_len = (size_t)(p - key_start);
        if (count == sizeof(starts) / sizeof(starts[0])) return false;
        for (size_t i = 0; i < count; ++i)
            if (lengths[i] == key_len && !memcmp(starts[i], key_start, key_len))
                return false;
        starts[count] = key_start;
        lengths[count++] = key_len;
        p = json_ws(p);
        if (*p++ != ':') return false;
        p = json_ws(p);
        p = json_skip_quoted(p);
        if (!p) return false;
        p = json_ws(p);
        if (*p == '}') return *json_ws(p + 1) == 0;
        if (*p++ != ',') return false;
        p = json_ws(p);
    }
    return false;
}
#endif

static esp_err_t api_settings_put(httpd_req_t *req)
{
    (void)req;
    // The API currently runs on the recovery HTTP server only. Until a
    // per-device HTTPS identity and client pin/pairing flow are available,
    // reject every API write before reading a request body or password.
    return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN,
                               "Settings writes require paired HTTPS");
}

static void start_portal(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 8;
    httpd_handle_t server = NULL;
    if (httpd_start(&server, &cfg) != ESP_OK) return;
    httpd_uri_t get = {.uri = "/", .method = HTTP_GET, .handler = portal_get};
    httpd_uri_t post = {.uri = "/save", .method = HTTP_POST, .handler = portal_save};
    httpd_uri_t api_get = {.uri = "/api/v1/settings", .method = HTTP_GET, .handler = api_settings_get};
    httpd_uri_t api_put = {.uri = "/api/v1/settings", .method = HTTP_PUT, .handler = api_settings_put};
    httpd_register_uri_handler(server, &get);
    httpd_register_uri_handler(server, &post);
    httpd_register_uri_handler(server, &api_get);
    httpd_register_uri_handler(server, &api_put);
}

static void dns_portal_task(void *arg)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) { vTaskDelete(NULL); return; }
    struct sockaddr_in addr = {.sin_family=AF_INET, .sin_port=htons(53),
                               .sin_addr.s_addr=htonl(INADDR_ANY)};
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd); vTaskDelete(NULL); return;
    }
    uint8_t packet[512];
    while (1) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof(peer);
        int n = recvfrom(fd, packet, sizeof(packet), 0, (struct sockaddr *)&peer, &plen);
        if (n < 17) continue;
        // Reply with 192.168.4.1 for every A query; leave other query types untouched.
        uint8_t *q = packet + 12;
        while (q < packet + n && *q) q += *q + 1;
        if (q + 5 >= packet + n) continue;
        q += 1;
        uint16_t type = (q[0] << 8) | q[1];
        uint16_t klass = (q[2] << 8) | q[3];
        if (type != 1 || klass != 1) continue;
        size_t qlen = (size_t)(q + 4 - (packet + 12));
        packet[2] = 0x81; packet[3] = 0x80;
        packet[6] = 0; packet[7] = 1; packet[8] = packet[9] = packet[10] = packet[11] = 0;
        uint8_t *a = packet + 12 + qlen;
        *a++ = 0xC0; *a++ = 0x0C; *a++ = 0; *a++ = 1; *a++ = 0; *a++ = 1;
        *a++ = 0; *a++ = 0; *a++ = 0; *a++ = 30; *a++ = 0; *a++ = 4;
        *a++ = 192; *a++ = 168; *a++ = 4; *a++ = 1;
        sendto(fd, packet, a - packet, 0, (struct sockaddr *)&peer, plen);
    }
}

esp_err_t os_network_start(os_config_t *config)
{
    active_config = config;
    wifi_events = xEventGroupCreate();
    if (!wifi_events) return ESP_ERR_NO_MEM;
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    wifi_config_t ap = {0};
    strlcpy((char *)ap.ap.ssid, "EssOS-Setup", sizeof(ap.ap.ssid));
    ap.ap.ssid_len = strlen((char *)ap.ap.ssid);
    ap.ap.channel = 1; ap.ap.max_connection = 3; ap.ap.authmode = WIFI_AUTH_OPEN;
    wifi_config_t sta = {0};
    // Previous firmware versions may have stored Wi-Fi only in ESP-IDF's
    // internal Wi-Fi NVS namespace. Recover that configuration before the
    // explicit empty config below can replace it.
    if (!config->ssid[0] &&
        esp_wifi_get_config(WIFI_IF_STA, &sta) == ESP_OK && sta.sta.ssid[0]) {
        strlcpy(config->ssid, (const char *)sta.sta.ssid, sizeof(config->ssid));
        strlcpy(config->password, (const char *)sta.sta.password,
                sizeof(config->password));
        esp_err_t migrate_err = os_config_save(config);
        ESP_LOGI(TAG, "migrated prior Wi-Fi NVS credentials to essos namespace (%s)",
                 esp_err_to_name(migrate_err));
    }
    memset(&sta, 0, sizeof(sta));
    strlcpy((char *)sta.sta.ssid, config->ssid, sizeof(sta.sta.ssid));
    strlcpy((char *)sta.sta.password, config->password, sizeof(sta.sta.password));
    sta.sta.threshold.authmode = WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    ESP_ERROR_CHECK(esp_wifi_start());
    start_portal();
    xTaskCreate(dns_portal_task, "captive_dns", 3072, NULL, 4, NULL);
    xTaskCreate(reconnect_task, "wifi_retry", 2048, NULL, 4, NULL);
    if (config->ssid[0]) esp_wifi_connect();
    return ESP_OK;
}
