#pragma once
#include <stddef.h>
#include "esp_err.h"

/* Handles one JSON-RPC 2.0 request body (MCP protocol) and writes the
 * response JSON into out. Supports initialize, ping, tools/list, tools/call. */
esp_err_t mcp_handle_request(const char *body, char *out, size_t out_len);
