#include "router_mgr.h"
#include "gzip_stream.h"
#include "wifi_mgr.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "router";

#define ROUTER_LINE_MAX (128 * 1024)
#define ROUTER_STACK_BYTES 8192
#define ROUTER_TASK_PRIORITY 3
#define ROUTER_READ_TIMEOUT_MS 5000
#define ROUTER_BACKOFF_MIN_MS 1000
#define ROUTER_BACKOFF_MAX_MS 15000

static SemaphoreHandle_t s_lock;
static char s_url[ROUTER_URL_MAX];
static uint32_t s_url_gen;
static router_view_t s_view;
static int64_t s_last_rx_us = -1;
static char *s_line;

static bool url_changed(uint32_t gen)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool changed = s_url_gen != gen;
    xSemaphoreGive(s_lock);
    return changed;
}

static void set_link(bool connected, const char *error)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_view.link.connected = connected;
    if (error) snprintf(s_view.link.error, sizeof s_view.link.error, "%s", error);
    else s_view.link.error[0] = 0;
    xSemaphoreGive(s_lock);
}

static void process_line(const char *line, size_t len)
{
    if (!len || line[0] == ':') return;
    if (len < 5 || memcmp(line, "data:", 5)) return;
    const char *payload = line + 5;
    size_t payload_len = len - 5;
    if (payload_len && payload[0] == ' ') { payload++; payload_len--; }
    router_snapshot_t snapshot;
    if (!router_snapshot_parse(payload, payload_len, &snapshot)) {
        set_link(true, "bad snapshot");
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_view.snapshot = snapshot;
    if (snapshot.has_wan && snapshot.wan_rated)
        router_history_push(&s_view.history, snapshot.wan_rx_bps, snapshot.wan_tx_bps);
    s_view.link.error[0] = 0;
    s_last_rx_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);
}

typedef struct { bool gzip; } response_headers_t;

static esp_err_t on_http_event(esp_http_client_event_t *event)
{
    response_headers_t *headers = event->user_data;
    if (headers && event->event_id == HTTP_EVENT_ON_HEADER && event->header_key &&
        event->header_value && !strcasecmp(event->header_key, "Content-Encoding") &&
        !strcasecmp(event->header_value, "gzip"))
        headers->gzip = true;
    return ESP_OK;
}

typedef struct {
    size_t line_len;
    bool overflow;
} sse_state_t;

static bool sse_feed(const uint8_t *data, size_t len, void *context)
{
    sse_state_t *state = context;
    for (size_t i = 0; i < len; ++i) {
        char c = (char)data[i];
        if (c == '\n') {
            s_line[state->line_len] = 0;
            if (!state->overflow) process_line(s_line, state->line_len);
            state->line_len = 0;
            state->overflow = false;
        } else if (c != '\r') {
            if (state->line_len + 1 < ROUTER_LINE_MAX) s_line[state->line_len++] = c;
            else state->overflow = true;
        }
    }
    return true;
}

static void run_stream(const char *url, uint32_t gen)
{
    char events_url[ROUTER_URL_MAX + 8];
    snprintf(events_url, sizeof events_url, "%s/events", url);
    response_headers_t headers = {0};
    esp_http_client_config_t config = {
        .url = events_url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = ROUTER_READ_TIMEOUT_MS,
        .disable_auto_redirect = true,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
        .user_agent = "rlcd-time-scale",
        .event_handler = on_http_event,
        .user_data = &headers,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) { set_link(false, "http init failed"); return; }
    esp_http_client_set_header(client, "Accept", "text/event-stream");
    esp_http_client_set_header(client, "Accept-Encoding", "gzip");
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        set_link(false, "connect failed");
        esp_http_client_cleanup(client);
        return;
    }
    int64_t content_length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (content_length < 0 || status != 200) {
        char message[ROUTER_ERROR_MAX];
        if (status == 200) snprintf(message, sizeof message, "header error");
        else snprintf(message, sizeof message, "HTTP %d", status);
        set_link(false, message);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return;
    }
    gzip_inflater_t inflater;
    bool gzip = headers.gzip;
    if (gzip && !gzip_inflater_init(&inflater)) {
        set_link(false, "gzip init failed");
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return;
    }
    set_link(true, "");
    ESP_LOGI(TAG, "streaming %s%s", events_url, gzip ? " (gzip)" : "");

    char chunk[512];
    sse_state_t sse = {0};
    for (;;) {
        if (url_changed(gen)) break;
        if (wifi_mgr_status().state != WIFI_MGR_CONNECTED) {
            set_link(false, "waiting for Wi-Fi");
            break;
        }
        int n = esp_http_client_read(client, chunk, sizeof chunk);
        if (n > 0) {
            bool ok = gzip ? gzip_inflater_feed(&inflater, (const uint8_t *)chunk, (size_t)n,
                                               sse_feed, &sse)
                           : sse_feed((const uint8_t *)chunk, (size_t)n, &sse);
            if (!ok) {
                set_link(false, "gzip decode failed");
                break;
            }
        } else if (n == -ESP_ERR_HTTP_EAGAIN) {
            continue;
        } else {
            set_link(false, n == 0 ? "stream closed" : "read failed");
            break;
        }
    }
    if (gzip) gzip_inflater_free(&inflater);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
}

static void router_task(void *arg)
{
    (void)arg;
    uint32_t backoff_ms = ROUTER_BACKOFF_MIN_MS;
    for (;;) {
        char url[ROUTER_URL_MAX];
        uint32_t gen;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        snprintf(url, sizeof url, "%s", s_url);
        gen = s_url_gen;
        xSemaphoreGive(s_lock);
        if (!url[0]) {
            set_link(false, "");
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        if (!router_url_valid(url)) {
            set_link(false, "invalid dashboard_url");
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }
        if (wifi_mgr_status().state != WIFI_MGR_CONNECTED) {
            set_link(false, "waiting for Wi-Fi");
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        run_stream(url, gen);
        if (url_changed(gen)) { backoff_ms = ROUTER_BACKOFF_MIN_MS; continue; }
        ESP_LOGW(TAG, "stream ended; retry in %lu ms", (unsigned long)backoff_ms);
        vTaskDelay(pdMS_TO_TICKS(backoff_ms));
        backoff_ms = backoff_ms * 2 > ROUTER_BACKOFF_MAX_MS ? ROUTER_BACKOFF_MAX_MS : backoff_ms * 2;
    }
}

bool router_mgr_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return false;
    s_line = heap_caps_malloc(ROUTER_LINE_MAX, MALLOC_CAP_SPIRAM);
    if (!s_line) {
        ESP_LOGE(TAG, "out of PSRAM for the SSE line buffer");
        return false;
    }
    router_snapshot_init(&s_view.snapshot);
    router_history_clear(&s_view.history);
    memset(&s_view.link, 0, sizeof s_view.link);
    if (xTaskCreate(router_task, "router", ROUTER_STACK_BYTES, NULL, ROUTER_TASK_PRIORITY, NULL) != pdPASS) {
        ESP_LOGE(TAG, "failed to create router task");
        return false;
    }
    return true;
}

void router_mgr_set_url(const char *url)
{
    if (!s_lock) return;
    if (!url) url = "";
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (strcmp(url, s_url)) {
        snprintf(s_url, sizeof s_url, "%s", url);
        snprintf(s_view.link.url, sizeof s_view.link.url, "%s", s_url);
        s_view.link.configured = s_url[0] != 0;
        s_view.link.connected = false;
        s_view.link.error[0] = 0;
        router_snapshot_init(&s_view.snapshot);
        router_history_clear(&s_view.history);
        s_last_rx_us = -1;
        s_url_gen++;
    }
    xSemaphoreGive(s_lock);
}

void router_mgr_get_view(router_view_t *out)
{
    if (!s_lock) {
        memset(out, 0, sizeof *out);
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_view;
    int64_t last = s_last_rx_us;
    xSemaphoreGive(s_lock);
    out->link.age_s = 0;
    if (last >= 0) {
        int64_t age = esp_timer_get_time() - last;
        if (age > 0) out->link.age_s = (uint32_t)(age / 1000000);
    }
}

void router_mgr_status(router_mgr_status_t *out)
{
    memset(out, 0, sizeof *out);
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    out->configured = s_view.link.configured;
    out->connected = s_view.link.connected;
    out->has_snapshot = s_view.snapshot.valid;
    snprintf(out->url, sizeof out->url, "%s", s_url);
    snprintf(out->host, sizeof out->host, "%s", s_view.snapshot.host);
    snprintf(out->error, sizeof out->error, "%s", s_view.link.error);
    int64_t last = s_last_rx_us;
    xSemaphoreGive(s_lock);
    if (last >= 0) {
        int64_t age = esp_timer_get_time() - last;
        if (age > 0) out->age_s = (uint32_t)(age / 1000000);
    }
}
