#include "os_ota.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "mbedtls/md.h"
#include "mbedtls/pk.h"

#define MANIFEST_MAX 2048
#define OTA_CHUNK_SIZE 4096
#define OTA_URL_MAX 384

static const char *TAG = "ota";

#ifdef ESSOS_OTA_DEV_KEY
static const char ota_public_key[] =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE8ri/8bOwj+UkBD0FVlHPtxoD/wZl\n"
    "9XgkoZ36NVX79Y2zCU77Yhx7vR0hiVYB7NA02PNSm/rHo6tLrrtu0tZ+Ag==\n"
    "-----END PUBLIC KEY-----\n";
static const char ota_dev_https_root[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIBkzCCATmgAwIBAgIUI7Xj4aIHIYMRxhuOuH9od24AnTwwCgYIKoZIzj0EAwIw\n"
    "JzElMCMGA1UEAwwcRXNwT1MgRGV2ZWxvcG1lbnQgT1RBIFNlcnZlcjAeFw0yNjEy\n"
    "MjMyMzM4MjJaFw0zNjEyMjAyMzM4MjJaMCcxJTAjBgNVBAMMHEVzcE9TIERldmVs\n"
    "b3BtZW50IE9UQSBTZXJ2ZXIwWTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAAQFFr/z\n"
    "8vZ8s+YvBD3dMTFaM4v82Pf68v5/NqEN3RelnOGGXNc5rzEtfdbCy0BhPPlWZFDs\n"
    "r+lPkWMjZEyhxapOo0MwQTAdBgNVHQ4EFgQUL7uE1QdQbIJH7fPTexzZutoDlmow\n"
    "DwYDVR0RBAgwBocEwKgAPzAPBgNVHRMBAf8EBTADAQH/MAoGCCqGSM49BAMCA0gA\n"
    "MEUCIQDd2EGP7/HqlRPnqfqjQ+U6i1ujbHZlGKrH7neSmFwFmgIgeV1tC+0O65bC\n"
    "enS/MmmeB6Tehevr413sBGyyDI3JbxY=\n"
    "-----END CERTIFICATE-----\n";
#elif defined(ESSOS_OTA_PROD_KEY_HEADER)
/*
 * Production provisioning is deliberately opt-in. The externally supplied
 * header must define ESSOS_OTA_PROD_PUBLIC_KEY as a PEM string literal.
 * It must contain only the public signing key; never point this at a private
 * key or check the header into source control.
 */
#include ESSOS_OTA_PROD_KEY_HEADER
static const char ota_public_key[] = ESSOS_OTA_PROD_PUBLIC_KEY;
#endif

typedef struct {
    char version[32];
    char url[OTA_URL_MAX];
    char digest_hex[65];
    char signature_hex[160];
    size_t size;
} signed_manifest_t;

static bool next_field(const char **cursor, const char *name, char *value,
                       size_t capacity)
{
    size_t name_len = strlen(name);
    const char *line = *cursor;
    if (strncmp(line, name, name_len) || line[name_len] != '=') return false;
    const char *start = line + name_len + 1;
    const char *end = strchr(start, '\n');
    if (!end || (size_t)(end - start) >= capacity || end == start) return false;
    memcpy(value, start, (size_t)(end - start));
    value[end - start] = 0;
    *cursor = end + 1;
    return true;
}

static bool https_url(const char *url)
{
    if (!url || strncmp(url, "https://", 8) || strlen(url) >= OTA_URL_MAX)
        return false;
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p)
        if (*p <= 0x20 || *p == '\\' || *p == '"') return false;
    return true;
}

#if defined(ESSOS_OTA_DEV_KEY) || defined(ESSOS_OTA_PROD_KEY_HEADER)
static bool hex_value(char c, uint8_t *value)
{
    if (c >= '0' && c <= '9') *value = (uint8_t)(c - '0');
    else if (c >= 'a' && c <= 'f') *value = (uint8_t)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') *value = (uint8_t)(c - 'A' + 10);
    else return false;
    return true;
}

static bool decode_hex(const char *text, uint8_t *out, size_t capacity,
                       size_t *decoded)
{
    size_t len = strlen(text);
    if (!len || (len & 1) || len / 2 > capacity) return false;
    for (size_t i = 0; i < len / 2; ++i) {
        uint8_t hi, lo;
        if (!hex_value(text[i * 2], &hi) ||
            !hex_value(text[i * 2 + 1], &lo)) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    *decoded = len / 2;
    return true;
}
#endif

static bool parse_manifest(const char *json, signed_manifest_t *manifest)
{
    if (strncmp(json, "format=1\nproject=EspOs\ntarget=esp32-c3\n", 39))
        return false;
    const char *cursor = json + 39;
    char size_text[24];
    if (!next_field(&cursor, "version", manifest->version,
                    sizeof(manifest->version)) ||
        !next_field(&cursor, "size", size_text, sizeof(size_text)) ||
        !next_field(&cursor, "sha256", manifest->digest_hex,
                    sizeof(manifest->digest_hex)) ||
        !next_field(&cursor, "url", manifest->url, sizeof(manifest->url)) ||
        !next_field(&cursor, "signature", manifest->signature_hex,
                    sizeof(manifest->signature_hex)) || *cursor != 0 ||
        !https_url(manifest->url) || strlen(manifest->digest_hex) != 64)
        return false;
    char *end = NULL;
    unsigned long parsed = strtoul(size_text, &end, 10);
    if (!end || *end || parsed < 4096 || parsed > UINT32_MAX) return false;
    manifest->size = (size_t)parsed;
    return true;
}

static esp_err_t fetch_manifest(const char *url, char **body)
{
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = 12000,
#ifdef ESSOS_OTA_DEV_KEY
        .cert_pem = ota_dev_https_root,
#else
        .crt_bundle_attach = esp_crt_bundle_attach,
#endif
        .buffer_size = 512,
        .buffer_size_tx = 512,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return ESP_ERR_NO_MEM;
    esp_err_t err = esp_http_client_open(client, 0);
    int64_t content_length = err == ESP_OK ? esp_http_client_fetch_headers(client) : -1;
    if (err == ESP_OK &&
        (esp_http_client_get_status_code(client) != 200 ||
         content_length < 1 || content_length >= MANIFEST_MAX))
        err = ESP_ERR_INVALID_SIZE;
    char *data = err == ESP_OK ? calloc(1, MANIFEST_MAX) : NULL;
    if (err == ESP_OK && !data) err = ESP_ERR_NO_MEM;
    size_t used = 0;
    while (err == ESP_OK && used < (size_t)content_length) {
        int got = esp_http_client_read(client, data + used,
                                       (int)((size_t)content_length - used));
        if (got <= 0) { err = ESP_FAIL; break; }
        used += (size_t)got;
    }
    if (err == ESP_OK && used != (size_t)content_length) err = ESP_FAIL;
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK) {
        free(data);
        return err;
    }
    *body = data;
    return ESP_OK;
}

static bool manifest_signature_valid(const signed_manifest_t *manifest)
{
#if !defined(ESSOS_OTA_DEV_KEY) && !defined(ESSOS_OTA_PROD_KEY_HEADER)
    (void)manifest;
    ESP_LOGE(TAG, "OTA signing root is not configured for this release build");
    return false;
#else
    char message[1024];
    int length = snprintf(message, sizeof(message),
        "ESSOS-OTA-V1\nEspOs\nesp32-c3\n%u\n%s\n%s\n%s\n",
        (unsigned)manifest->size, manifest->digest_hex,
        manifest->url, manifest->version);
    if (length <= 0 || (size_t)length >= sizeof(message)) return false;
    uint8_t digest[32], signature[80];
    size_t signature_len = 0;
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    bool valid = md &&
        mbedtls_md(md, (const uint8_t *)message, (size_t)length, digest) == 0 &&
        decode_hex(manifest->signature_hex, signature, sizeof(signature),
                   &signature_len);
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    int parsed = valid ? mbedtls_pk_parse_public_key(
        &key, (const uint8_t *)ota_public_key, sizeof(ota_public_key)) : -1;
    valid = valid && parsed == 0 &&
        mbedtls_pk_verify(&key, MBEDTLS_MD_SHA256, digest, sizeof(digest),
                          signature, signature_len) == 0;
    mbedtls_pk_free(&key);
    memset(digest, 0, sizeof(digest));
    memset(signature, 0, sizeof(signature));
    memset(message, 0, sizeof(message));
    return valid;
#endif
}

static void sha256_hex(const uint8_t digest[32], char output[65])
{
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; ++i) {
        output[i * 2] = hex[digest[i] >> 4];
        output[i * 2 + 1] = hex[digest[i] & 15];
    }
    output[64] = 0;
}

static esp_err_t download_image(const signed_manifest_t *manifest,
                                const esp_partition_t *partition,
                                os_ota_progress_fn progress, void *context)
{
    esp_http_client_config_t config = {
        .url = manifest->url,
        .timeout_ms = 20000,
#ifdef ESSOS_OTA_DEV_KEY
        .cert_pem = ota_dev_https_root,
#else
        .crt_bundle_attach = esp_crt_bundle_attach,
#endif
        .buffer_size = OTA_CHUNK_SIZE,
        .buffer_size_tx = 512,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return ESP_ERR_NO_MEM;
    esp_err_t err = esp_http_client_open(client, 0);
    int64_t content_length = err == ESP_OK ? esp_http_client_fetch_headers(client) : -1;
    if (err == ESP_OK &&
        (esp_http_client_get_status_code(client) != 200 ||
         content_length != (int64_t)manifest->size))
        err = ESP_ERR_INVALID_SIZE;
    esp_ota_handle_t handle = 0;
    bool ota_started = false;
    if (err == ESP_OK) {
        err = esp_ota_begin(partition, manifest->size, &handle);
        ota_started = err == ESP_OK;
    }
    mbedtls_md_context_t hash;
    mbedtls_md_init(&hash);
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (err == ESP_OK &&
        (!md || mbedtls_md_setup(&hash, md, 0) != 0 ||
         mbedtls_md_starts(&hash) != 0)) err = ESP_FAIL;
    uint8_t *buffer = err == ESP_OK ? malloc(OTA_CHUNK_SIZE) : NULL;
    if (err == ESP_OK && !buffer) err = ESP_ERR_NO_MEM;
    size_t received = 0;
    while (err == ESP_OK && received < manifest->size) {
        size_t want = manifest->size - received;
        if (want > OTA_CHUNK_SIZE) want = OTA_CHUNK_SIZE;
        int got = esp_http_client_read(client, (char *)buffer, (int)want);
        if (got <= 0) { err = ESP_FAIL; break; }
        if (mbedtls_md_update(&hash, buffer, (size_t)got) != 0 ||
            esp_ota_write(handle, buffer, (size_t)got) != ESP_OK) {
            err = ESP_FAIL;
            break;
        }
        received += (size_t)got;
        if (progress) progress(received, manifest->size, context);
    }
    uint8_t digest[32] = {0};
    char actual_hex[65] = {0};
    if (err == ESP_OK && mbedtls_md_finish(&hash, digest) != 0) err = ESP_FAIL;
    if (err == ESP_OK) {
        sha256_hex(digest, actual_hex);
        if (strcmp(actual_hex, manifest->digest_hex)) err = ESP_ERR_INVALID_CRC;
    }
    memset(digest, 0, sizeof(digest));
    memset(buffer, 0, buffer ? OTA_CHUNK_SIZE : 0);
    free(buffer);
    mbedtls_md_free(&hash);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK) {
        if (ota_started) esp_ota_abort(handle);
        return err;
    }
    err = esp_ota_end(handle);
    if (err != ESP_OK) return err;
    esp_app_desc_t desc = {0};
    err = esp_ota_get_partition_description(partition, &desc);
    if (err != ESP_OK || strcmp(desc.project_name, "EspOs") ||
        strcmp(desc.version, manifest->version)) return ESP_ERR_INVALID_VERSION;
    return ESP_OK;
}

esp_err_t os_ota_install(const char *manifest_url, os_ota_progress_fn progress,
                         void *context)
{
    if (!https_url(manifest_url)) return ESP_ERR_INVALID_ARG;
    char *json = NULL;
    esp_err_t err = fetch_manifest(manifest_url, &json);
    if (err != ESP_OK) return err;
    signed_manifest_t manifest = {0};
    bool parsed = parse_manifest(json, &manifest);
    memset(json, 0, strlen(json));
    free(json);
    if (!parsed) return ESP_ERR_INVALID_RESPONSE;
    if (!manifest_signature_valid(&manifest)) return ESP_ERR_INVALID_MAC;
    const esp_partition_t *partition = esp_ota_get_next_update_partition(NULL);
    if (!partition || manifest.size > partition->size) return ESP_ERR_INVALID_SIZE;
    const esp_app_desc_t *running = esp_app_get_description();
    if (!strcmp(running->version, manifest.version)) return ESP_ERR_INVALID_VERSION;
    ESP_LOGI(TAG, "verified signed OTA v%s (%u bytes) into %s at 0x%lx",
             manifest.version, (unsigned)manifest.size, partition->label,
             (unsigned long)partition->address);
    err = download_image(&manifest, partition, progress, context);
    memset(&manifest, 0, sizeof(manifest));
    if (err != ESP_OK) return err;
    err = esp_ota_set_boot_partition(partition);
    if (err == ESP_OK) ESP_LOGW(TAG, "OTA staged; rebooting into pending-verification image");
    return err;
}
