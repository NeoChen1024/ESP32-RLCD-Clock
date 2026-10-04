#ifndef RLCD_HTTP_FILES_H
#define RLCD_HTTP_FILES_H
#include <stdbool.h>
#include "cJSON.h"
#include "esp_http_server.h"
/* Registers /files, the /fs file API, and the /events and /config pages
 * and APIs. Requests other than the pages run one at a time on a worker
 * task holding the storage mutex. */
bool http_files_register(httpd_handle_t server);
/* Send json (consumed) with status, uncached. */
esp_err_t http_files_json(httpd_req_t *req, cJSON *json, const char *status);
/* Send {"error": message}; returns ESP_FAIL so the session closes. */
esp_err_t http_files_error(httpd_req_t *req, const char *status, const char *message);
#endif
