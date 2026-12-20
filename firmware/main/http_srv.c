#include "http_srv.h"
#include "http_files.h"

#include <stdio.h>
#include <string.h>

#include "esp_http_server.h"
#include "esp_log.h"
#include "sntp_mgr.h"
#include "snapshot.h"
#include "display.h"
#include "model.h"
#include "http_audio.h"
#include "events_mgr.h"
#include "router_mgr.h"
#include "cJSON.h"
#include "wifi_mgr.h"

static const char *TAG = "http_srv";
extern const unsigned char home_html_start[] asm("_binary_home_html_start");
extern const unsigned char home_html_end[] asm("_binary_home_html_end");
extern const unsigned char web_style_css_start[] asm("_binary_web_style_css_start");
extern const unsigned char web_style_css_end[] asm("_binary_web_style_css_end");

/* ---- shared: snapshot streamed through fopencookie ---- */

typedef struct {
    httpd_req_t *req;
    bool ok;
} snap_stream_t;

static ssize_t snap_stream_write(void *cookie, const char *buf, size_t size)
{
    snap_stream_t *s = (snap_stream_t *)cookie;
    if (!s->ok) return -1;
    esp_err_t err = httpd_resp_send_chunk(s->req, buf, size);
    if (err != ESP_OK) {
        s->ok = false;
        return -1;
    }
    return (ssize_t)size;
}

static int snap_stream_close(void *cookie)
{
    snap_stream_t *s = (snap_stream_t *)cookie;
    /* Terminate the chunked response. */
    httpd_resp_send_chunk(s->req, NULL, 0);
    return 0;
}

static esp_err_t serve_snapshot(httpd_req_t *req, bool bmp)
{
    httpd_resp_set_type(req, bmp ? "image/bmp" : "image/x-portable-bitmap");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    snap_stream_t stream = { .req = req, .ok = true };
    cookie_io_functions_t io = {
        .write = snap_stream_write,
        .close = snap_stream_close,
    };
    FILE *f = fopencookie(&stream, "w", io);
    if (!f) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "stream setup failed");
        return ESP_FAIL;
    }
    bool ok = snapshot_write(f, bmp);
    fclose(f);
    if (!ok) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "snapshot failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t handler_snapshot_pbm(httpd_req_t *req)
{
    return serve_snapshot(req, false);
}

static esp_err_t handler_snapshot_bmp(httpd_req_t *req)
{
    return serve_snapshot(req, true);
}

/* ---- /status: JSON ---- */

static void soonest(const events_mgr_entry_t *entry, void *context)
{
    events_mgr_entry_t *best = context;
    if (entry->valid && entry->event.armed && entry->next_unix >= 0 &&
        (best->next_unix < 0 || entry->next_unix < best->next_unix)) *best = *entry;
}

/* Titles are arbitrary printable ASCII, so this part is built with cJSON. */
static int events_status_json(char *out, size_t size)
{
    static events_mgr_entry_t next;   /* httpd handlers run on one task */
    events_mgr_status_t st;
    events_mgr_status(&st);
    next.next_unix = -1;
    events_mgr_foreach(soonest, &next);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "volume", st.volume);
    cJSON_AddNumberToObject(j, "loaded", st.loaded);
    cJSON_AddNumberToObject(j, "invalid", st.invalid);
    cJSON_AddBoolToObject(j, "running", st.running);
    if (st.ringing) cJSON_AddStringToObject(j, "ringing", st.ringing_title);
    else cJSON_AddNullToObject(j, "ringing");
    if (next.next_unix >= 0) {
        cJSON *n = cJSON_AddObjectToObject(j, "next");
        cJSON_AddStringToObject(n, "title", next.event.title);
        cJSON_AddNumberToObject(n, "unix", (double)next.next_unix);
    } else {
        cJSON_AddNullToObject(j, "next");
    }
    cJSON_AddNumberToObject(j, "write_failures", st.write_failures);
    int n = cJSON_PrintPreallocated(j, out, (int)size, false) ? (int)strlen(out) : snprintf(out, size, "null");
    cJSON_Delete(j);
    return n;
}

static esp_err_t handler_status(httpd_req_t *req)
{
    static char body[3072];   /* httpd handlers run on one task */
    int n = 0;

    wifi_mgr_status_t w = wifi_mgr_status();
    const char *wstate = wifi_mgr_state_name(w.state);

    sntp_mgr_status_t s = sntp_mgr_status();

    n += snprintf(body + n, sizeof body - (size_t)n,
                  "{\"wifi\":{\"state\":\"%s\",\"mode\":\"%s\",\"known\":%u,"
                  "\"ssid\":\"%s\",\"ip\":\"%s\",\"rssi\":%d},",
                  wstate, wifi_mgr_mode_name(w.mode),
                  w.known, w.ssid, w.ip, w.rssi_dbm);
    n += snprintf(body + n, sizeof body - (size_t)n,
                  "\"sntp\":{\"started\":%s,\"synced\":%s,\"time_state\":\"%s\",\"trusted\":%s,"
                  "\"valid\":%s,\"rejected\":%lu,"
                  "\"fresh\":%s,\"rtc_seeded\":%s,\"age_s\":%lu,\"source\":\"%s\",\"unix\":%lld},",
                  s.started ? "true" : "false",
                  s.synced ? "true" : "false",
                  clock_state_name(s.time_state),
                  s.time_trusted ? "true" : "false",
                  s.time_valid ? "true" : "false", (unsigned long)s.rejected,
                  s.fresh ? "true" : "false",
                  s.rtc_seeded ? "true" : "false",
                  (unsigned long)s.ntp_age_s,
                  s.using_manual ? "manual" : s.using_config ? "config" :
                  s.using_dhcp ? "dhcp" : "fallback",
                  (long long)s.unix_sec);

    /* The rule text is validated POSIX TZ syntax: no JSON escapes needed. */
    tz_rule_t rule;
    bool cli;
    model_tz_get(&rule, &cli);
    bool dst;
    int offset = tz_rule_offset_minutes(&rule, s.unix_sec, &dst);
    n += snprintf(body + n, sizeof body - (size_t)n,
                  "\"tz\":{\"rule\":\"%s\",\"source\":\"%s\",\"offset_min\":%d,\"dst\":%s},",
                  rule.text, cli ? "cli" : "config", offset, dst ? "true" : "false");

    /* Expiry is only judged against trusted time. */
    model_leap_info_t leap;
    model_leap_info(&leap);
    int tai_utc = model_tai_minus_utc(s.unix_sec);
    n += snprintf(body + n, sizeof body - (size_t)n,
                  "\"leap\":{\"source\":\"%s\",\"tai_minus_utc\":%d,\"gps_minus_utc\":%d,",
                  leap.loaded ? leap.volume : "builtin", tai_utc, tai_utc - TAI_MINUS_GPS_SECONDS);
    if (leap.loaded)
        n += snprintf(body + n, sizeof body - (size_t)n,
                      "\"updated_unix\":%lld,\"expires_unix\":%lld,\"expired\":%s},",
                      (long long)leap.updated_unix_s, (long long)leap.expires_unix_s,
                      !s.time_valid ? "null" : s.unix_sec >= leap.expires_unix_s ? "true" : "false");
    else
        n += snprintf(body + n, sizeof body - (size_t)n,
                      "\"updated_unix\":null,\"expires_unix\":null,\"expired\":null},");
    bool face_cli;
    rlcd_face_t face = model_face_get(&face_cli);
    router_mgr_status_t r;
    router_mgr_status(&r);
    n += snprintf(body + n, sizeof body - (size_t)n,
                  "\"face\":{\"name\":\"%s\",\"source\":\"%s\"},"
                  "\"router\":{\"configured\":%s,\"connected\":%s,\"snapshot\":%s,\"age_s\":%lu,"
                  "\"url\":\"%s\",\"error\":\"%s\"},",
                  rlcd_face_name(face), face_cli ? "cli" : "config",
                  r.configured ? "true" : "false", r.connected ? "true" : "false",
                  r.has_snapshot ? "true" : "false", (unsigned long)r.age_s, r.url, r.error);
    n += snprintf(body + n, sizeof body - (size_t)n, "\"audio\":");
    n += http_audio_status_json(body + n, sizeof body - (size_t)n);
    n += snprintf(body + n, sizeof body - (size_t)n, ",\"events\":");
    n += events_status_json(body + n, sizeof body - (size_t)n);
    n += snprintf(body + n, sizeof body - (size_t)n, ",");
    n += snprintf(body + n, sizeof body - (size_t)n, "\"display_frames\":%lu}",
                  (unsigned long)display_frame_count());

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    return httpd_resp_sendstr(req, body);
}

static esp_err_t handler_index(httpd_req_t *req)
{
    return http_files_send_page(req, home_html_start, home_html_end, "text/html; charset=utf-8");
}
static esp_err_t handler_style(httpd_req_t *req)
{
    return http_files_send_page(req, web_style_css_start, web_style_css_end, "text/css; charset=utf-8");
}

bool http_srv_start(void)
{
    httpd_handle_t server = NULL;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.max_uri_handlers = 24;

    if (httpd_start(&server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed (port busy?)");
        return false;
    }

    static const httpd_uri_t uris[] = {
        { .uri = "/",             .method = HTTP_GET, .handler = handler_index,
          .user_ctx = NULL },
        { .uri = "/status",       .method = HTTP_GET, .handler = handler_status,
          .user_ctx = NULL },
        { .uri = "/web_style.css", .method = HTTP_GET, .handler = handler_style,
          .user_ctx = NULL },
        { .uri = "/snapshot.pbm", .method = HTTP_GET, .handler = handler_snapshot_pbm,
          .user_ctx = NULL },
        { .uri = "/snapshot.bmp", .method = HTTP_GET, .handler = handler_snapshot_bmp,
          .user_ctx = NULL },
    };
    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) {
        if (httpd_register_uri_handler(server, &uris[i]) != ESP_OK) {
            ESP_LOGE(TAG, "failed to register %s", uris[i].uri);
            return false;
        }
    }
    if (!http_files_register(server) || !http_audio_register(server)) { httpd_stop(server); return false; }
    ESP_LOGI(TAG, "HTTP server on :%d", cfg.server_port);
    return true;
}
