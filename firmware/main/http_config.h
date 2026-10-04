#ifndef RLCD_HTTP_CONFIG_H
#define RLCD_HTTP_CONFIG_H
#include "esp_http_server.h"
/*
 * The /config settings page and its API (docs/storage.md#settings-page):
 *   POST /config/preview  validate a config body; report its effect
 *   POST /config/battery  {"volts": n}: the battery_divider for a meter reading
 * Versions are saved through the /fs file API.
 */
esp_err_t http_config_page(httpd_req_t *req);
/* Runs on the file worker with the storage mutex held. */
esp_err_t http_config_perform_locked(httpd_req_t *req);
#endif
