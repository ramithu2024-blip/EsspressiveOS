#pragma once
#include <stdbool.h>
#include <stddef.h>

// Stable content identity, independent of source URL and filename.
bool os_asset_content_id(const char *path, char *hex, size_t hex_capacity);
