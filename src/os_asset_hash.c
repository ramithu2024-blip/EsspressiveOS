#include "os_asset_hash.h"
#include <stdio.h>
#include "psa/crypto.h"

bool os_asset_content_id(const char *path, char *hex, size_t hex_capacity)
{
    static const char digits[] = "0123456789abcdef";
    if (!path || !hex || hex_capacity < 65) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    psa_status_t status = psa_crypto_init();
    psa_hash_operation_t operation = PSA_HASH_OPERATION_INIT;
    if (status == PSA_SUCCESS)
        status = psa_hash_setup(&operation, PSA_ALG_SHA_256);
    unsigned char block[512], digest[32];
    while (status == PSA_SUCCESS) {
        size_t n = fread(block, 1, sizeof(block), f);
        if (n) status = psa_hash_update(&operation, block, n);
        if (n < sizeof(block)) {
            if (ferror(f)) status = PSA_ERROR_GENERIC_ERROR;
            break;
        }
    }
    size_t digest_len = 0;
    if (status == PSA_SUCCESS)
        status = psa_hash_finish(&operation, digest, sizeof(digest), &digest_len);
    else
        (void)psa_hash_abort(&operation);
    fclose(f);
    if (status != PSA_SUCCESS || digest_len != sizeof(digest)) return false;
    for (size_t i = 0; i < sizeof(digest); ++i) {
        hex[i * 2] = digits[digest[i] >> 4];
        hex[i * 2 + 1] = digits[digest[i] & 15];
    }
    hex[64] = 0;
    return true;
}
