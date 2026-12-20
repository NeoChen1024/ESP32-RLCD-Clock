#include "http_config.h"
#include "http_files.h"
#include "config_mgr.h"
#include "power_mgr.h"
#include "sensors.h"
#include "sntp_mgr.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern const unsigned char config_html_start[] asm("_binary_config_html_start");
extern const unsigned char config_html_end[] asm("_binary_config_html_end");

esp_err_t http_config_page(httpd_req_t *req)
{
    return http_files_send_page(req, config_html_start, config_html_end, "text/html; charset=utf-8");
}

static char s_body_error[64];   /* file worker is single-threaded */
/* Small or file-sized request body; caller frees. */
static char *read_body(httpd_req_t *req, size_t max, const char *limit, const char **error)
{
    if (!req->content_len || req->content_len > max) {
        snprintf(s_body_error, sizeof s_body_error, "body must be 1 byte to %s", limit);
        *error = s_body_error;
        return NULL;
    }
    char *body = malloc(req->content_len + 1);
    if (!body) { *error = "out of memory"; return NULL; }
    size_t got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n <= 0) { free(body); *error = "request body interrupted"; return NULL; }
        got += (size_t)n;
    }
    body[got] = 0;
    return body;
}

static void add_offset(cJSON *j, const char *key, int32_t east_s)
{
    char text[16];
    int minutes = east_s / 60, a = minutes < 0 ? -minutes : minutes;
    snprintf(text, sizeof text, "UTC%c%02d:%02d", minutes < 0 ? '-' : '+', a / 60, a % 60);
    cJSON_AddStringToObject(j, key, text);
}

static esp_err_t preview(httpd_req_t *req)
{
    const char *error;
    char *body = read_body(req, STORAGE_JSON_MAX, "16 KiB", &error);
    if (!body) return http_files_error(req, "400 Bad Request", error);
    static config_selection_t parsed;   /* the file worker is single-threaded */
    char err[CONFIG_ERROR_MAX];
    bool ok = config_mgr_parse(body, req->content_len, &parsed, err);
    free(body);
    cJSON *j = cJSON_CreateObject();
    if (!ok) {
        cJSON_AddStringToObject(j, "error", err);
        return http_files_json(req, j, "422 Unprocessable Content");
    }
    sntp_mgr_status_t s = sntp_mgr_status();
    cJSON *tz = cJSON_AddObjectToObject(j, "tz");
    cJSON_AddStringToObject(tz, "rule", parsed.tz.text);
    add_offset(tz, "standard", parsed.tz.std_east_s);
    if (parsed.tz.has_dst) add_offset(tz, "daylight", parsed.tz.dst_east_s);
    if (s.time_valid) {
        bool dst;
        int offset = tz_rule_offset_minutes(&parsed.tz, s.unix_sec, &dst);
        time_t local = (time_t)(s.unix_sec + (int64_t)offset * 60);
        struct tm tm;
        gmtime_r(&local, &tm);
        char text[48];
        snprintf(text, sizeof text, "%04d-%02d-%02d %02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1,
                 tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
        cJSON_AddStringToObject(tz, "local_now", text);
        cJSON_AddBoolToObject(tz, "dst_now", dst);
    }
    if (parsed.ntp_server[0]) cJSON_AddStringToObject(j, "ntp_server", parsed.ntp_server);
    else cJSON_AddNullToObject(j, "ntp_server");
    cJSON_AddNumberToObject(j, "audio_volume", parsed.audio_volume);
    cJSON_AddNumberToObject(j, "battery_divider", parsed.battery_divider);
    cJSON_AddStringToObject(j, "face", rlcd_face_name(parsed.face));
    if (parsed.dashboard_url[0]) cJSON_AddStringToObject(j, "dashboard_url", parsed.dashboard_url);
    else cJSON_AddNullToObject(j, "dashboard_url");
    int raw, mv;
    if (sensors_read_batt_raw(&raw, &mv))
        cJSON_AddNumberToObject(j, "battery_v", (double)(int)(parsed.battery_divider * mv + 0.5) / 1000.0);
    return http_files_json(req, j, "200 OK");
}

static esp_err_t battery(httpd_req_t *req)
{
    const char *error;
    char *body = read_body(req, 128, "128 bytes", &error);
    if (!body) return http_files_error(req, "400 Bad Request", error);
    cJSON *in = cJSON_ParseWithLength(body, req->content_len);
    free(body);
    cJSON *volts = cJSON_IsObject(in) ? cJSON_GetObjectItemCaseSensitive(in, "volts") : NULL;
    bool has_volts = cJSON_IsNumber(volts);
    double measured = has_volts ? volts->valuedouble : 0;
    cJSON_Delete(in);
    if (!has_volts || measured < POWER_MEASURE_MIN || measured > POWER_MEASURE_MAX)
        return http_files_error(req, "400 Bad Request", "send {\"volts\": 2.5-4.5}");
    power_calibration_t c;
    if (!power_mgr_calibrate((float)measured, &c)) return http_files_error(req, "503 Service Unavailable", "battery ADC unavailable");
    cJSON *j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "pin_mv", (double)(int)(c.pin_mv * 10 + 0.5) / 10);
    cJSON_AddNumberToObject(j, "samples", c.samples);
    cJSON_AddNumberToObject(j, "current_divider", c.current_ratio);
    cJSON_AddNumberToObject(j, "current_v", (double)(int)(c.current_ratio * c.pin_mv + 0.5) / 1000.0);
    cJSON_AddNumberToObject(j, "battery_divider", (double)(int)(c.ratio * 1000 + 0.5) / 1000);
    bool in_range = c.ratio >= POWER_DIVIDER_MIN && c.ratio <= POWER_DIVIDER_MAX;
    cJSON_AddBoolToObject(j, "in_range", in_range);
    return http_files_json(req, j, "200 OK");
}

esp_err_t http_config_perform_locked(httpd_req_t *req)
{
    const char *path = req->uri + 8;
    if (req->method != HTTP_POST) return http_files_error(req, "405 Method Not Allowed", "use POST");
    if (!strcmp(path, "preview")) return preview(req);
    if (!strcmp(path, "battery")) return battery(req);
    return http_files_error(req, "404 Not Found", "unknown config endpoint");
}
