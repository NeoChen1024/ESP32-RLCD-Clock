#include "event_file.h"
#include "cJSON.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool fail(char err[EVENT_ERROR_MAX], const char *format, ...)
{
    if (err) {
        va_list args;
        va_start(args, format);
        vsnprintf(err, EVENT_ERROR_MAX, format, args);
        va_end(args);
    }
    return false;
}

static int64_t floor_div(int64_t a, int64_t b) { return a / b - (a % b != 0 && (a < 0) != (b < 0)); }

/* Rule and pattern fields accept a string or a whole number. */
static bool field_text(const cJSON *item, const char *name, char buf[32], const char **text,
                       char err[EVENT_ERROR_MAX])
{
    if (cJSON_IsString(item) && item->valuestring) { *text = item->valuestring; return true; }
    if (cJSON_IsNumber(item) && item->valuedouble == (int)item->valuedouble) {
        snprintf(buf, 32, "%d", (int)item->valuedouble);
        *text = buf;
        return true;
    }
    return fail(err, "%s: expected a string", name);
}

static bool only_keys(const cJSON *object, const char *where, const char *const *keys,
                      char err[EVENT_ERROR_MAX])
{
    for (const cJSON *item = object->child; item; item = item->next) {
        bool known = false;
        for (const char *const *k = keys; *k && !known; ++k) known = !strcmp(item->string, *k);
        if (!known) return fail(err, "%s: unknown key '%.24s'", where, item->string);
    }
    return true;
}

static bool flag(const cJSON *json, const char *name, bool fallback, bool *out, char err[EVENT_ERROR_MAX])
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, name);
    if (!item) { *out = fallback; return true; }
    if (!cJSON_IsBool(item)) return fail(err, "%s: expected true or false", name);
    *out = cJSON_IsTrue(item);
    return true;
}

static int digits(const char *s, int n)
{
    int v = 0;
    for (int i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + s[i] - '0';
    }
    return v;
}

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

/* "YYYY-MM-DDTHH:MM:SS" local time. */
static bool parse_due(const char *s, int64_t *local)
{
    if (strlen(s) != 19 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':') return false;
    int y = digits(s, 4), mo = digits(s + 5, 2), d = digits(s + 8, 2);
    int h = digits(s + 11, 2), mi = digits(s + 14, 2), se = digits(s + 17, 2);
    if (y < 1970 || mo < 1 || mo > 12 || d < 1 || h < 0 || h > 23 || mi < 0 || mi > 59 || se < 0 || se > 59) return false;
    static const uint8_t length[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    if (d > length[mo - 1] || (mo == 2 && d == 29 && !leap)) return false;
    *local = days_from_civil(y, (unsigned)mo, (unsigned)d) * 86400 + h * 3600 + mi * 60 + se;
    return true;
}

static bool parse_rule(const cJSON *json, event_t *e, char err[EVENT_ERROR_MAX])
{
    static const char *const keys[] = {"years", "months", "days", "weekdays", "nth", NULL};
    event_rule_init(&e->rule);
    const cJSON *rule = cJSON_GetObjectItemCaseSensitive(json, "rule");
    if (!rule) return true;
    if (!cJSON_IsObject(rule)) return fail(err, "rule: expected an object");
    if (!only_keys(rule, "rule", keys, err)) return false;
    for (const cJSON *item = rule->child; item; item = item->next) {
        char buf[32];
        const char *text;
        if (!field_text(item, item->string, buf, &text, err) ||
            !event_rule_set(&e->rule, item->string, text, err)) return false;
    }
    return true;
}

static bool parse_times(const cJSON *json, event_t *e, char err[EVENT_ERROR_MAX])
{
    event_times_init(&e->times);
    const cJSON *times = cJSON_GetObjectItemCaseSensitive(json, "times");
    if (!times || cJSON_IsNull(times)) return true;
    if (cJSON_IsArray(times)) {
        for (const cJSON *item = times->child; item; item = item->next) {
            if (!cJSON_IsString(item)) return fail(err, "times: expected \"HH:MM\" strings");
            if (!event_times_add(&e->times, item->valuestring, err)) return false;
        }
        return true;
    }
    if (!cJSON_IsObject(times)) return fail(err, "times: expected a list or an hours/minutes/seconds object");
    static const char *const keys[] = {"hours", "minutes", "seconds", NULL};
    if (!only_keys(times, "times", keys, err)) return false;
    const char *text[3] = {NULL, NULL, NULL};
    char buf[3][32];
    for (int i = 0; i < 3; ++i) {
        const cJSON *item = cJSON_GetObjectItemCaseSensitive(times, keys[i]);
        if (item && !field_text(item, keys[i], buf[i], &text[i], err)) return false;
    }
    return event_times_pattern(&e->times, text[0], text[1], text[2], err);
}

static bool parse_sound(const cJSON *json, event_t *e, char err[EVENT_ERROR_MAX])
{
    e->volume = -1;
    const cJSON *sound = cJSON_GetObjectItemCaseSensitive(json, "sound");
    if (!sound || cJSON_IsNull(sound)) return true;
    if (!cJSON_IsObject(sound)) return fail(err, "sound: expected an object");
    static const char *const keys[] = {"file", "loop", "volume", NULL};
    if (!only_keys(sound, "sound", keys, err)) return false;
    const cJSON *file = cJSON_GetObjectItemCaseSensitive(sound, "file");
    if (!cJSON_IsString(file) || !file->valuestring)
        return fail(err, "sound: file must name a sounds/ WAV or FLAC");
    int n = snprintf(e->sound, sizeof e->sound, "sounds/%s", file->valuestring);
    if (n < 0 || (size_t)n >= sizeof e->sound || !storage_file_allowed(e->sound))
        return fail(err, "sound: '%.32s' is not a valid .wav or .flac name", file->valuestring);
    if (!flag(sound, "loop", false, &e->loop, err)) return false;
    const cJSON *volume = cJSON_GetObjectItemCaseSensitive(sound, "volume");
    if (volume) {
        if (!cJSON_IsNumber(volume) || volume->valuedouble != (int)volume->valuedouble ||
            volume->valuedouble < 0 || volume->valuedouble > 100)
            return fail(err, "sound: volume must be 0-100");
        e->volume = (int8_t)volume->valuedouble;
    }
    e->has_sound = true;
    return true;
}

bool event_parse(const char *text, size_t length, event_t *out, char err[EVENT_ERROR_MAX])
{
    if (!storage_json_bounded(text, length)) return fail(err, "expected a JSON object (depth <=16)");
    cJSON *json = cJSON_ParseWithLength(text, length);
    if (!cJSON_IsObject(json)) { cJSON_Delete(json); return fail(err, "expected a JSON object"); }
    event_t e;
    memset(&e, 0, sizeof e);
    bool ok = false;
    const cJSON *title = cJSON_GetObjectItemCaseSensitive(json, "title");
    const cJSON *duration = cJSON_GetObjectItemCaseSensitive(json, "duration");
    const cJSON *due = cJSON_GetObjectItemCaseSensitive(json, "due");
    if (!cJSON_IsString(title) || !title->valuestring || !title->valuestring[0] ||
        strlen(title->valuestring) > EVENT_TITLE_MAX) {
        fail(err, "title: 1-%d printable ASCII characters", EVENT_TITLE_MAX);
        goto done;
    }
    for (const unsigned char *p = (const unsigned char *)title->valuestring; *p; ++p)
        if (*p < 0x20 || *p > 0x7e) { fail(err, "title: only printable ASCII is supported"); goto done; }
    strcpy(e.title, title->valuestring);
    if (!flag(json, "armed", true, &e.armed, err) || !flag(json, "once", false, &e.once, err) ||
        !flag(json, "list", true, &e.list, err) || !parse_rule(json, &e, err) ||
        !parse_times(json, &e, err) || !parse_sound(json, &e, err)) goto done;
    if (duration && !cJSON_IsNull(duration)) {
        const char *s = cJSON_IsString(duration) ? duration->valuestring : NULL;
        int h = s && strlen(s) == 5 && s[2] == ':' ? digits(s, 2) : -1, m = h >= 0 ? digits(s + 3, 2) : -1;
        if (h < 0 || h > 23 || m < 0 || m > 59 || h * 60 + m == 0) {
            fail(err, "duration: \"HH:MM\" from 00:01 to 23:59");
            goto done;
        }
        if (event_times_all_day(&e.times)) { fail(err, "duration: all-day events have no duration"); goto done; }
        e.duration_s = (h * 60 + m) * 60;
    }
    if (due && !cJSON_IsNull(due)) {
        if (!cJSON_IsString(due) || !parse_due(due->valuestring, &e.due_local)) {
            fail(err, "due: expected \"YYYY-MM-DDTHH:MM:SS\" local time");
            goto done;
        }
        e.has_due = true;
    }
    e.period = event_period_count(&e.rule, &e.times);
    if (!e.period) { fail(err, "rule: never matches any date"); goto done; }
    *out = e;
    ok = true;
done:
    cJSON_Delete(json);
    return ok;
}

bool event_file_load(const char *path, event_t *out, char err[EVENT_ERROR_MAX])
{
    FILE *f = fopen(path, "rb");
    if (!f) return fail(err, "cannot open file");
    char *buf = malloc(STORAGE_JSON_MAX + 1);
    size_t n = buf ? fread(buf, 1, STORAGE_JSON_MAX + 1, f) : 0;
    bool error = !buf || ferror(f);
    if (fclose(f)) error = true;
    bool ok;
    if (error) ok = fail(err, "cannot read file");
    else if (!n || n > STORAGE_JSON_MAX) ok = fail(err, "file must be 1 byte to 16 KiB");
    else ok = event_parse(buf, n, out, err);
    free(buf);
    return ok;
}

/* ---- upcoming list ---- */

static int64_t local_of(const tz_rule_t *tz, int64_t unix_s)
{
    return unix_s + (int64_t)tz_rule_offset_minutes(tz, unix_s, NULL) * 60;
}

static bool before(const face_event_t *a, const face_event_t *b)
{
    if (a->local_day != b->local_day) return a->local_day < b->local_day;
    if (a->all_day != b->all_day) return a->all_day;
    return a->local_tod < b->local_tod;
}

int event_upcoming(const event_t *events, int count, const tz_rule_t *tz, int64_t now_unix,
                   face_event_t *out, int max)
{
    int64_t today = floor_div(local_of(tz, now_unix), 86400);
    int filled = 0;
    for (int i = 0; i < count && max > 0; ++i) {
        const event_t *e = &events[i];
        if (!e->armed || !e->list) continue;
        face_event_t item;
        memset(&item, 0, sizeof item);
        strcpy(item.title, e->title);
        if (event_times_all_day(&e->times)) {
            if (!event_next_day(&e->rule, today, &item.local_day)) continue;
            item.all_day = true;
        } else {
            /* A start within the last duration_s seconds is still running. */
            int64_t start;
            if (!event_next_unix(&e->rule, &e->times, tz, now_unix - (e->duration_s ? e->duration_s : 1), &start))
                continue;
            int64_t local = local_of(tz, start);
            item.now = start <= now_unix && e->duration_s;
            item.local_day = floor_div(local, 86400);
            item.local_tod = (int32_t)(local - item.local_day * 86400);
        }
        if (!item.now && item.local_day >= today + EVENT_DAYS_AHEAD) continue;
        /* Insertion into the sorted, bounded output. */
        int at = filled;
        while (at > 0 && before(&item, &out[at - 1])) --at;
        if (at >= max) continue;
        if (filled < max) ++filled;
        memmove(&out[at + 1], &out[at], (size_t)(filled - 1 - at) * sizeof out[0]);
        out[at] = item;
    }
    return filled;
}
