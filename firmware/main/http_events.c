#include "http_events.h"
#include "http_files.h"
#include "events_mgr.h"
#include "event_file.h"
#include "model.h"
#include "sntp_mgr.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PREVIEW_MAX 5

extern const unsigned char events_html_start[] asm("_binary_events_html_start");
extern const unsigned char events_html_end[] asm("_binary_events_html_end");

esp_err_t http_events_page(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)events_html_start, events_html_end - events_html_start - 1);
}

static int64_t floor_div(int64_t a, int64_t b) { return a / b - (a % b != 0 && (a < 0) != (b < 0)); }

static int64_t to_local(const tz_rule_t *tz, int64_t unix_s)
{
    return unix_s + (int64_t)tz_rule_offset_minutes(tz, unix_s, NULL) * 60;
}

/* "2026-10-05 Mon 08:00:00", or without the time for all-day entries. */
static void local_text(int64_t local, bool with_time, char out[48])
{
    static const char *const weekdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    time_t t = (time_t)local;
    struct tm tm;
    gmtime_r(&t, &tm);
    if (with_time)
        snprintf(out, 48, "%04d-%02d-%02d %s %02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1,
                 tm.tm_mday, weekdays[tm.tm_wday], tm.tm_hour, tm.tm_min, tm.tm_sec);
    else
        snprintf(out, 48, "%04d-%02d-%02d %s", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 weekdays[tm.tm_wday]);
}

static void add_local(cJSON *object, const char *key, int64_t local, bool with_time)
{
    char text[48];
    local_text(local, with_time, text);
    cJSON_AddStringToObject(object, key, text);
}

/* Fields shared by the list and the preview. */
static void add_event(cJSON *j, const event_t *e)
{
    bool all_day = event_times_all_day(&e->times);
    cJSON_AddStringToObject(j, "title", e->title);
    cJSON_AddBoolToObject(j, "armed", e->armed);
    cJSON_AddBoolToObject(j, "once", e->once);
    cJSON_AddBoolToObject(j, "list", e->list);
    cJSON_AddBoolToObject(j, "all_day", all_day);
    cJSON_AddNumberToObject(j, "per_day", event_times_per_day(&e->times));
    cJSON_AddNumberToObject(j, "period", e->period);
    if (e->has_sound) cJSON_AddStringToObject(j, "sound", e->sound + 7);
    else cJSON_AddNullToObject(j, "sound");
    if (e->has_due) add_local(j, "due", e->due_local, !all_day);
}

/* A once event past its due time is disarmed by the scheduler (events_mgr). */
static bool expired(const event_t *e, int64_t local_now)
{
    if (!e->once || !e->has_due) return false;
    if (event_times_all_day(&e->times)) return floor_div(local_now, 86400) > floor_div(e->due_local, 86400);
    return local_now > e->due_local;
}

/* Up to max next occurrences after now: firing instants, or matching days
 * for an all-day event. Ignores armed, so a disarmed file can be previewed. */
static void add_next(cJSON *array, const event_t *e, const tz_rule_t *tz, int64_t now, int max)
{
    int64_t local_now = to_local(tz, now);
    if (expired(e, local_now)) return;
    if (e->once && max > 1) max = 1;
    if (event_times_all_day(&e->times)) {
        int64_t day = floor_div(local_now, 86400);
        for (int i = 0; i < max && event_next_day(&e->rule, day, &day); ++i, ++day) {
            cJSON *item = cJSON_CreateObject();
            cJSON_AddNumberToObject(item, "unix", (double)tz_rule_local_to_unix(tz, day * 86400, NULL));
            add_local(item, "local", day * 86400, false);
            cJSON_AddItemToArray(array, item);
        }
        return;
    }
    int64_t after = now;
    for (int i = 0; i < max; ++i) {
        int64_t at;
        if (!event_next_unix(&e->rule, &e->times, tz, after, &at)) break;
        tz_local_kind_t kind;
        int64_t local = to_local(tz, at);
        cJSON *item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "unix", (double)at);
        add_local(item, "local", local, true);
        /* A repeated local time fires only on its first pass. */
        tz_rule_local_to_unix(tz, local, &kind);
        if (kind == TZ_LOCAL_REPEATED) cJSON_AddBoolToObject(item, "repeated", true);
        cJSON_AddItemToArray(array, item);
        after = at;
    }
}

typedef struct {
    cJSON *events;
    const tz_rule_t *tz;
    int64_t now;
    bool running;
} list_context_t;

static void list_visit(const events_mgr_entry_t *entry, void *context)
{
    list_context_t *c = context;
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "name", entry->name);
    cJSON_AddBoolToObject(j, "valid", entry->valid);
    if (!entry->valid) {
        cJSON_AddStringToObject(j, "error", entry->error);
    } else {
        const event_t *e = &entry->event;
        add_event(j, e);
        cJSON *next = cJSON_AddArrayToObject(j, "next");
        /* Computed afresh: the scheduler's own instant is unset until its
         * first tick after a reload. */
        if (c->running && e->armed) add_next(next, e, c->tz, c->now, 1);
    }
    cJSON_AddItemToArray(c->events, j);
}

static void add_clock(cJSON *j, const sntp_mgr_status_t *s, const tz_rule_t *tz)
{
    cJSON_AddBoolToObject(j, "time_valid", s->time_valid);
    cJSON_AddNumberToObject(j, "now_unix", (double)s->unix_sec);
    if (s->time_valid) add_local(j, "now_local", to_local(tz, s->unix_sec), true);
    cJSON_AddStringToObject(j, "tz", tz->text);
}

static esp_err_t list(httpd_req_t *req)
{
    sntp_mgr_status_t s = sntp_mgr_status();
    tz_rule_t tz;
    model_tz_get(&tz, NULL);
    events_mgr_status_t st;
    events_mgr_status(&st);
    cJSON *j = cJSON_CreateObject();
    if (!j) return http_files_error(req, "500 Internal Server Error", "out of memory");
    if (st.volume[0]) cJSON_AddStringToObject(j, "volume", st.volume);
    else cJSON_AddNullToObject(j, "volume");
    add_clock(j, &s, &tz);
    cJSON_AddBoolToObject(j, "running", st.running);
    cJSON_AddNumberToObject(j, "ignored", st.ignored);
    if (st.ringing) cJSON_AddStringToObject(j, "ringing", st.ringing_title);
    else cJSON_AddNullToObject(j, "ringing");
    if (st.last_fired_unix) {
        cJSON *f = cJSON_AddObjectToObject(j, "last_fired");
        cJSON_AddStringToObject(f, "title", st.last_fired);
        cJSON_AddNumberToObject(f, "unix", (double)st.last_fired_unix);
    }
    if (st.last_suppressed_unix) {
        cJSON *f = cJSON_AddObjectToObject(j, "last_suppressed");
        cJSON_AddStringToObject(f, "title", st.last_suppressed);
        cJSON_AddNumberToObject(f, "unix", (double)st.last_suppressed_unix);
    }
    cJSON_AddNumberToObject(j, "write_failures", st.write_failures);
    if (st.write_failures) cJSON_AddStringToObject(j, "last_write_error", st.last_write_error);
    list_context_t context = {
        .events = cJSON_AddArrayToObject(j, "events"), .tz = &tz,
        .now = s.unix_sec, .running = st.running && s.time_valid,
    };
    events_mgr_foreach(list_visit, &context);
    return http_files_json(req, j, "200 OK");
}

static esp_err_t preview(httpd_req_t *req)
{
    if (!req->content_len || req->content_len > STORAGE_JSON_MAX)
        return http_files_error(req, "413 Content Too Large", "send one event file of 1 byte to 16 KiB");
    char *body = malloc(req->content_len);
    event_t *e = malloc(sizeof *e);
    if (!body || !e) { free(body); free(e); return http_files_error(req, "500 Internal Server Error", "out of memory"); }
    size_t got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n <= 0) { free(body); free(e); return http_files_error(req, "408 Request Timeout", "request body interrupted"); }
        got += (size_t)n;
    }
    char err[EVENT_ERROR_MAX];
    bool ok = event_parse(body, got, e, err);
    free(body);
    if (!ok) {
        free(e);
        cJSON *j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "error", err);
        return http_files_json(req, j, "422 Unprocessable Content");
    }
    sntp_mgr_status_t s = sntp_mgr_status();
    tz_rule_t tz;
    model_tz_get(&tz, NULL);
    cJSON *j = cJSON_CreateObject();
    add_event(j, e);
    add_clock(j, &s, &tz);
    cJSON_AddBoolToObject(j, "expired", s.time_valid && expired(e, to_local(&tz, s.unix_sec)));
    cJSON *next = cJSON_AddArrayToObject(j, "next");
    if (s.time_valid) add_next(next, e, &tz, s.unix_sec, PREVIEW_MAX);
    free(e);
    return http_files_json(req, j, "200 OK");
}

esp_err_t http_events_perform_locked(httpd_req_t *req)
{
    const char *path = req->uri + 8;
    if (!strcmp(path, "list")) {
        if (req->method != HTTP_GET) return http_files_error(req, "405 Method Not Allowed", "use GET");
        return list(req);
    }
    if (!strcmp(path, "preview")) {
        if (req->method != HTTP_POST) return http_files_error(req, "405 Method Not Allowed", "use POST with an event file body");
        return preview(req);
    }
    if (!strcmp(path, "reload")) {
        if (req->method != HTTP_POST || req->content_len)
            return http_files_error(req, "405 Method Not Allowed", "use POST without a body");
        events_mgr_reload_locked();
        return list(req);
    }
    return http_files_error(req, "404 Not Found", "unknown events endpoint");
}
