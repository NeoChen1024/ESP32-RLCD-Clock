#define _POSIX_C_SOURCE 200809L
#include "router_client.h"
#include "gzip_stream.h"

#include <curl/curl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define ROUTER_LINE_MAX (128 * 1024)

typedef struct {
    bool gzip;
} headers_t;

typedef struct {
    headers_t headers;
    bool inflater_used;
    gzip_inflater_t inflater;
    bool connected;
    size_t line_len;
    bool overflow;
    const char *error;
} stream_ctx_t;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static router_view_t s_view;
static int64_t s_last_rx_us = -1;
static char s_url[ROUTER_URL_MAX];
static char *s_line;
static atomic_bool s_stop;
static bool s_started;

static int64_t mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void sleep_ms(int ms)
{
    struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

static void set_link(bool connected, const char *error)
{
    pthread_mutex_lock(&s_lock);
    s_view.link.connected = connected;
    if (error) snprintf(s_view.link.error, sizeof s_view.link.error, "%s", error);
    else s_view.link.error[0] = 0;
    pthread_mutex_unlock(&s_lock);
}

static void process_line(const char *line, size_t len)
{
    if (!len || line[0] == ':') return;
    if (len < 5 || memcmp(line, "data:", 5)) return;
    const char *payload = line + 5;
    size_t payload_len = len - 5;
    if (payload_len && payload[0] == ' ') { payload++; payload_len--; }
    router_snapshot_t snapshot;
    if (!router_snapshot_parse(payload, payload_len, &snapshot)) return;
    pthread_mutex_lock(&s_lock);
    s_view.snapshot = snapshot;
    if (snapshot.has_wan && snapshot.wan_rated)
        router_history_push(&s_view.history, snapshot.wan_rx_bps, snapshot.wan_tx_bps);
    s_view.link.connected = true;
    s_view.link.error[0] = 0;
    s_last_rx_us = mono_us();
    pthread_mutex_unlock(&s_lock);
}

static bool sse_feed(const uint8_t *data, size_t len, void *context)
{
    stream_ctx_t *ctx = context;
    for (size_t i = 0; i < len; ++i) {
        char c = (char)data[i];
        if (c == '\n') {
            s_line[ctx->line_len] = 0;
            if (!ctx->overflow) process_line(s_line, ctx->line_len);
            ctx->line_len = 0;
            ctx->overflow = false;
        } else if (c != '\r') {
            if (ctx->line_len + 1 < ROUTER_LINE_MAX) s_line[ctx->line_len++] = c;
            else ctx->overflow = true;
        }
    }
    return true;
}

static size_t header_cb(char *buffer, size_t size, size_t nitems, void *userdata)
{
    size_t len = size * nitems;
    stream_ctx_t *ctx = userdata;
    if (len >= 5 && !strncmp(buffer, "HTTP/", 5)) {
        const char *space = memchr(buffer, ' ', len);
        if (space) ctx->headers.gzip = false;
    } else if (len > 17 && !strncasecmp(buffer, "Content-Encoding:", 17)) {
        const char *value = buffer + 17;
        while (value < buffer + len && (*value == ' ' || *value == '\t')) value++;
        if ((size_t)(buffer + len - value) >= 4 && !strncasecmp(value, "gzip", 4))
            ctx->headers.gzip = true;
    }
    return len;
}

static size_t write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    size_t len = size * nmemb;
    stream_ctx_t *ctx = userdata;
    bool ok;
    if (ctx->headers.gzip) {
        if (!ctx->inflater_used) {
            if (!gzip_inflater_init(&ctx->inflater)) {
                ctx->error = "gzip init failed";
                return 0;
            }
            ctx->inflater_used = true;
        }
        ok = gzip_inflater_feed(&ctx->inflater, (const uint8_t *)ptr, len, sse_feed, ctx);
        if (!ok) ctx->error = "gzip decode failed";
    } else {
        ok = sse_feed((const uint8_t *)ptr, len, ctx);
    }
    if (!ok) return 0;
    if (!ctx->connected) {
        ctx->connected = true;
        set_link(true, "");
    }
    return len;
}

static int progress_cb(void *context, curl_off_t dlt, curl_off_t dln, curl_off_t ult, curl_off_t uln)
{
    (void)context; (void)dlt; (void)dln; (void)ult; (void)uln;
    return atomic_load(&s_stop) ? 1 : 0;
}

static void *worker(void *arg)
{
    (void)arg;
    char events_url[ROUTER_URL_MAX + 8];
    pthread_mutex_lock(&s_lock);
    snprintf(events_url, sizeof events_url, "%s/events", s_url);
    pthread_mutex_unlock(&s_lock);
    int backoff_ms = 1000;

    while (!atomic_load(&s_stop)) {
        set_link(false, "connecting");
        CURL *curl = curl_easy_init();
        if (!curl) {
            set_link(false, "curl init failed");
            sleep_ms(1000);
            continue;
        }
        struct curl_slist *headers = NULL;
        headers = curl_slist_append(headers, "Accept: text/event-stream");
        headers = curl_slist_append(headers, "Accept-Encoding: gzip");
        stream_ctx_t ctx;
        memset(&ctx, 0, sizeof ctx);
        curl_easy_setopt(curl, CURLOPT_URL, events_url);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_cb);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(curl, CURLOPT_PROXY, "");
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "rlcd-host");
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, NULL);

        CURLcode result = curl_easy_perform(curl);
        if (ctx.inflater_used) gzip_inflater_free(&ctx.inflater);
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(curl);
        curl_slist_free_all(headers);
        if (atomic_load(&s_stop)) break;

        if (ctx.error) {
            set_link(false, ctx.error);
        } else if (status != 0 && status != 200) {
            char message[ROUTER_ERROR_MAX];
            snprintf(message, sizeof message, "HTTP %ld", status);
            set_link(false, message);
        } else if (result != CURLE_OK) {
            set_link(false, curl_easy_strerror(result));
        } else {
            set_link(false, "stream closed");
        }

        for (int slept = 0; slept < backoff_ms && !atomic_load(&s_stop); slept += 100)
            sleep_ms(100);
        backoff_ms = backoff_ms * 2 > 15000 ? 15000 : backoff_ms * 2;
    }
    return NULL;
}

bool host_router_client_start(const char *url)
{
    if (s_started || !router_url_valid(url)) return false;
    snprintf(s_url, sizeof s_url, "%s", url);
    s_line = malloc(ROUTER_LINE_MAX);
    if (!s_line) return false;
    router_snapshot_init(&s_view.snapshot);
    router_history_clear(&s_view.history);
    memset(&s_view.link, 0, sizeof s_view.link);
    s_view.link.configured = true;
    snprintf(s_view.link.url, sizeof s_view.link.url, "%s", s_url);
    snprintf(s_view.link.error, sizeof s_view.link.error, "%s", "connecting");
    s_last_rx_us = -1;
    atomic_store(&s_stop, false);
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return false;
    pthread_t thread;
    if (pthread_create(&thread, NULL, worker, NULL) != 0) return false;
    pthread_detach(thread);
    s_started = true;
    return true;
}

void host_router_client_get(router_view_t *out)
{
    pthread_mutex_lock(&s_lock);
    *out = s_view;
    int64_t last = s_last_rx_us;
    pthread_mutex_unlock(&s_lock);
    out->link.age_s = 0;
    if (last >= 0) {
        int64_t age = mono_us() - last;
        if (age > 0) out->link.age_s = (uint32_t)(age / 1000000);
    }
}

void host_router_client_stop(void)
{
    atomic_store(&s_stop, true);
    s_started = false;
}
