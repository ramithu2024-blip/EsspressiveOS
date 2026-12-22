#include "os_network.h"
#include "os_wallpaper.h"
#include "os_appearance.h"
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
#include "esp_mac.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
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
static httpd_handle_t portal_server;
static volatile bool provisioning_active;
static bool apply_settings(os_config_t *target, const os_config_t *candidate,
                           const char *edit_password);
#define WIFI_UP BIT0
#define WIFI_RETRY BIT1

static const char provision_html[] =
    "<!doctype html><meta name='viewport' content='width=device-width'>"
    "<title>EspOS setup</title><h2>Thanks for installing EspOS!</h2>"
    "<p>For secure setup, connect this device to a computer with a USB data "
    "cable and continue in EspOS Tether.</p>"
    "<p>Wi-Fi credentials are not accepted over this open HTTP connection.</p>";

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
        EventBits_t bits = xEventGroupWaitBits(
            wifi_events, WIFI_RETRY | WIFI_UP, pdTRUE, pdFALSE, portMAX_DELAY);
        if ((bits & WIFI_UP) && provisioning_active && connected) {
            // The recovery AP and HTTP server are retired only after station
            // association succeeds, never merely because settings were saved.
            provisioning_active = false;
            if (portal_server) {
                httpd_stop(portal_server);
                portal_server = NULL;
            }
            (void)esp_wifi_set_mode(WIFI_MODE_STA);
            ESP_LOGI(TAG, "provisioning AP stopped after station connection");
            continue;
        }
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

static esp_err_t portal_save(httpd_req_t *req)
{
    // The recovery AP and HTTP server have no authenticated encrypted transport.
    // Reject before reading a request body so credentials are never accepted here.
    return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN,
                               "Secure provisioning is not available over HTTP");
}

static esp_err_t api_settings_get(httpd_req_t *req)
{
    const os_config_t *c = active_config;
    // The ESP-IDF HTTP server task has a small stack. Keep serialization
    // buffers static rather than consuming several KiB on the request stack.
    // Handlers are dispatched serially by this server task.
    static char response[1800];
    static char fields[1400];
    static os_appearance_t appearance;
    os_appearance_get(&appearance);
    const char *values[] = {c->ssid, appearance.wallpaper_url, c->appearance_manifest_url,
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

static esp_err_t api_device_get(httpd_req_t *req)
{
    uint8_t mac[6];
    esp_chip_info_t chip = {0};
    const esp_app_desc_t *app = esp_app_get_description();
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    esp_chip_info(&chip);
    static char response[320];
    int n = snprintf(response, sizeof(response),
        "{\"protocol_version\":1,\"device_id\":\"%02x%02x%02x%02x%02x%02x\","
        "\"hardware_profile\":\"esp32-c3-gc9a01-cst816d\","
        "\"chip_model\":\"%s\",\"chip_revision\":%u,\"firmware_version\":\"%s\"}",
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
        "ESP32-C3", (unsigned)chip.revision, app->version);
    if (n < 0 || (size_t)n >= sizeof(response))
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Response too large");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, response);
}

static bool setup_ssid_in_scan(const wifi_ap_record_t *records, uint16_t count,
                               const char *ssid)
{
    for (uint16_t i = 0; i < count; ++i)
        if (!strncmp((const char *)records[i].ssid, ssid, sizeof(records[i].ssid)))
            return true;
    return false;
}

static void choose_setup_ssid(char *out, size_t capacity)
{
    wifi_scan_config_t scan = {0};
    wifi_ap_record_t records[32];
    uint16_t count = 32;
    if (esp_wifi_scan_start(&scan, true) != ESP_OK ||
        esp_wifi_scan_get_ap_records(&count, records) != ESP_OK)
        count = 0;
    for (unsigned suffix = 0; suffix < 1000; ++suffix) {
        char candidate[OS_WIFI_SSID_MAX];
        if (suffix == 0) strlcpy(candidate, "espos-setup", sizeof(candidate));
        else snprintf(candidate, sizeof(candidate), "espos-setup-%u", suffix);
        if (!setup_ssid_in_scan(records, count, candidate)) {
            strlcpy(out, candidate, capacity);
            return;
        }
    }
    strlcpy(out, "espos-setup", capacity);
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
    portal_server = server;
    httpd_uri_t get = {.uri = "/", .method = HTTP_GET, .handler = portal_get};
    httpd_uri_t post = {.uri = "/save", .method = HTTP_POST, .handler = portal_save};
    httpd_uri_t api_get = {.uri = "/api/v1/settings", .method = HTTP_GET, .handler = api_settings_get};
    httpd_uri_t api_put = {.uri = "/api/v1/settings", .method = HTTP_PUT, .handler = api_settings_put};
    httpd_uri_t device_get = {.uri = "/api/v1/device", .method = HTTP_GET, .handler = api_device_get};
    httpd_register_uri_handler(server, &get);
    httpd_register_uri_handler(server, &post);
    httpd_register_uri_handler(server, &api_get);
    httpd_register_uri_handler(server, &api_put);
    httpd_register_uri_handler(server, &device_get);
}

static void dns_portal_task(void *arg)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) { vTaskDelete(NULL); return; }
    struct timeval timeout = {.tv_sec = 1};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    struct sockaddr_in addr = {.sin_family=AF_INET, .sin_port=htons(53),
                               .sin_addr.s_addr=htonl(INADDR_ANY)};
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd); vTaskDelete(NULL); return;
    }
    uint8_t packet[512];
    while (provisioning_active) {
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
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    char setup_ssid[OS_WIFI_SSID_MAX] = {0};
    if (!config->ssid[0]) choose_setup_ssid(setup_ssid, sizeof(setup_ssid));
    ESP_ERROR_CHECK(esp_wifi_stop());
    bool setup_mode = !config->ssid[0];
    ESP_ERROR_CHECK(esp_wifi_set_mode(setup_mode ? WIFI_MODE_APSTA : WIFI_MODE_STA));
    wifi_config_t ap = {0};
    strlcpy((char *)ap.ap.ssid, setup_ssid, sizeof(ap.ap.ssid));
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
    if (setup_mode) ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    ESP_ERROR_CHECK(esp_wifi_start());
    if (setup_mode) {
        provisioning_active = true;
        ESP_LOGI(TAG, "setup access point SSID: %s", setup_ssid);
        start_portal();
        xTaskCreate(dns_portal_task, "captive_dns", 3072, NULL, 4, NULL);
    }
    xTaskCreate(reconnect_task, "wifi_retry", 2048, NULL, 4, NULL);
    if (config->ssid[0]) esp_wifi_connect();
    return ESP_OK;
}
