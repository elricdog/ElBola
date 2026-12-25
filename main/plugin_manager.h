#pragma once
#include <stddef.h>
#include "esp_err.h"

/* Scans the plugin manifests under /webdata/plugins and returns a JSON array. */
esp_err_t plugin_list_json(char *buf, size_t len);

/* Serves a plugin file: web_path like "/plugins/<id>/index.html".
 * Returns the raw bytes (malloc'd, caller frees) and content type. */
esp_err_t plugin_serve(const char *web_path, uint8_t **out, size_t *out_len, const char **content_type);
