#ifndef RLCD_HTTP_EVENTS_H
#define RLCD_HTTP_EVENTS_H
#include "esp_http_server.h"
/*
 * The /events editor page and its API (docs/events.md#web-editor):
 *   GET  /events/list     loaded files, next occurrences and scheduler state
 *   POST /events/preview  validate an event file body and list its next firings
 *   POST /events/reload   reread the active volume's events/
 * Files are saved and deleted through the /fs file API.
 */
esp_err_t http_events_page(httpd_req_t *req);
/* Runs on the file worker with the storage mutex held. */
esp_err_t http_events_perform_locked(httpd_req_t *req);
#endif
