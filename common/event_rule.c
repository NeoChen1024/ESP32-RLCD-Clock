#include "event_rule.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define WINDOW_FIRST_DAY 21184   /* 2028-01-01 */
#define WINDOW_DAYS 1461         /* through 2031-12-31 */

static void fail(char err[EVENT_ERROR_MAX], const char *format, ...)
{
    if (!err) return;
    va_list args;
    va_start(args, format);
    vsnprintf(err, EVENT_ERROR_MAX, format, args);
    va_end(args);
}

/* ---- civil calendar (Howard Hinnant's algorithms) ---- */

static int64_t floor_div(int64_t a, int64_t b) { return a / b - (a % b != 0 && (a < 0) != (b < 0)); }

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t days, int *year, int *month, int *day)
{
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    *year = (int)((int64_t)yoe + era * 400 + (m <= 2));
    *month = (int)m;
    *day = (int)(doy - (153 * mp + 2) / 5 + 1);
}

static int month_length(int y, int m)
{
    static const uint8_t length[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    return length[m - 1] + (m == 2 && leap);
}

/* ---- field syntax ---- */

typedef struct {
    const char *name;
    int lo, hi;
    const char *const *names;   /* lower-case names for lo..hi, or NULL */
    int last_max;               /* -1: no L; 0: L only; n: L and L-1..L-n */
} field_t;

static void skip_spaces(const char **p) { while (**p == ' ') ++*p; }

static bool number(const char **p, int *out)
{
    if (**p < '0' || **p > '9') return false;
    int v = 0;
    while (**p >= '0' && **p <= '9') {
        v = v * 10 + (*(*p)++ - '0');
        if (v > 99999) return false;
    }
    *out = v;
    return true;
}

static bool value(const char **p, const field_t *f, int *out)
{
    if (number(p, out)) return true;
    if (!f->names) return false;
    for (int i = 0; i <= f->hi - f->lo; ++i) {
        size_t n = strlen(f->names[i]);
        bool same = true;
        for (size_t k = 0; k < n && same; ++k)
            same = ((*p)[k] | 0x20) == f->names[i][k];
        if (same && !(((*p)[n] | 0x20) >= 'a' && ((*p)[n] | 0x20) <= 'z')) {
            *p += n;
            *out = f->lo + i;
            return true;
        }
    }
    return false;
}

/* Parse a whole field into bits (bit v - lo) and L bits. */
static bool parse_field(const char *text, const field_t *f, uint64_t *bits, uint8_t *last,
                        char err[EVENT_ERROR_MAX])
{
    const char *p = text;
    *bits = 0;
    if (last) *last = 0;
    skip_spaces(&p);
    if (!*p) { fail(err, "%s: empty", f->name); return false; }
    for (;;) {
        skip_spaces(&p);
        int a = f->lo, b = f->hi, step = 1;
        if (f->last_max >= 0 && (*p == 'L' || *p == 'l')) {
            int k = 0;
            ++p;
            if (*p == '-') {
                ++p;
                if (!number(&p, &k) || k < 1 || k > f->last_max) {
                    fail(err, "%s: L-n needs n from 1 to %d", f->name, f->last_max);
                    return false;
                }
            }
            *last |= (uint8_t)(1u << k);
        } else {
            const char *item = p;
            if (*p == '*') {
                ++p;
            } else {
                if (!value(&p, f, &a)) { fail(err, "%s: unexpected '%.8s'", f->name, item); return false; }
                b = a;
                if (*p == '-') {
                    ++p;
                    if (!value(&p, f, &b)) { fail(err, "%s: bad range end in '%.12s'", f->name, item); return false; }
                }
            }
            if (*p == '/') {
                ++p;
                if (!number(&p, &step) || step < 1) { fail(err, "%s: step must be 1 or more", f->name); return false; }
            }
            if (a < f->lo || b > f->hi || a > b) {
                fail(err, "%s: '%.12s' is outside %d-%d", f->name, item, f->lo, f->hi);
                return false;
            }
            for (int v = a; v <= b; v += step) *bits |= 1ULL << (v - f->lo);
        }
        skip_spaces(&p);
        if (!*p) return true;
        if (*p++ != ',') { fail(err, "%s: expected ',' near '%.8s'", f->name, p - 1); return false; }
    }
}

static const char *const weekday_names[] = {"mon", "tue", "wed", "thu", "fri", "sat", "sun"};

static bool parse_years(event_date_rule_t *r, const char *text, char err[EVENT_ERROR_MAX])
{
    const char *p = text;
    r->year_count = 0;
    for (;;) {
        int a, b;
        skip_spaces(&p);
        if (!number(&p, &a)) { fail(err, "years: expected a year near '%.8s'", p); return false; }
        b = a;
        if (*p == '-') { ++p; if (!number(&p, &b)) { fail(err, "years: bad range end"); return false; } }
        if (a < 1970 || b > 9999 || a > b) { fail(err, "years: %d-%d is outside 1970-9999", a, b); return false; }
        if (r->year_count == EVENT_YEAR_RANGES) { fail(err, "years: at most %d items", EVENT_YEAR_RANGES); return false; }
        r->years[r->year_count].first = (int16_t)a;
        r->years[r->year_count].last = (int16_t)b;
        ++r->year_count;
        skip_spaces(&p);
        if (!*p) return true;
        if (*p++ != ',') { fail(err, "years: expected ','"); return false; }
    }
}

void event_rule_init(event_date_rule_t *r)
{
    memset(r, 0, sizeof *r);
    r->months = 0xfff;
    r->days = 0x7fffffff;
    r->weekdays = 0x7f;
    r->nth = 0x3f;
}

bool event_rule_set(event_date_rule_t *r, const char *field, const char *text,
                    char err[EVENT_ERROR_MAX])
{
    uint64_t bits;
    uint8_t last;
    if (!text) { fail(err, "%s: expected a string", field); return false; }
    if (!strcmp(field, "years")) return parse_years(r, text, err);
    if (!strcmp(field, "months")) {
        static const field_t f = {"months", 1, 12, NULL, -1};
        if (!parse_field(text, &f, &bits, NULL, err)) return false;
        r->months = (uint16_t)bits;
        return true;
    }
    if (!strcmp(field, "days")) {
        static const field_t f = {"days", 1, 31, NULL, 6};
        if (!parse_field(text, &f, &bits, &last, err)) return false;
        r->days = (uint32_t)bits;
        r->last_days = last;
        return true;
    }
    if (!strcmp(field, "weekdays")) {
        static const field_t f = {"weekdays", 1, 7, weekday_names, -1};
        if (!parse_field(text, &f, &bits, NULL, err)) return false;
        r->weekdays = (uint8_t)bits;
        return true;
    }
    if (!strcmp(field, "nth")) {
        static const field_t f = {"nth", 1, 5, NULL, 0};
        if (!parse_field(text, &f, &bits, &last, err)) return false;
        r->nth = (uint8_t)(bits | (last ? 0x20 : 0));
        return true;
    }
    fail(err, "unknown rule field '%.16s'", field);
    return false;
}

static bool year_allowed(const event_date_rule_t *r, int year)
{
    if (!r->year_count) return true;
    for (int i = 0; i < r->year_count; ++i)
        if (year >= r->years[i].first && year <= r->years[i].last) return true;
    return false;
}

/* First allowed year after year, or 0 if none. */
static int next_year(const event_date_rule_t *r, int year)
{
    int best = 0;
    for (int i = 0; i < r->year_count; ++i) {
        int candidate = year < r->years[i].first ? r->years[i].first
                      : year < r->years[i].last ? year + 1 : 0;
        if (candidate && (!best || candidate < best)) best = candidate;
    }
    return best;
}

bool event_day_matches(const event_date_rule_t *r, int64_t day)
{
    int y, m, d;
    civil_from_days(day, &y, &m, &d);
    if (!year_allowed(r, y) || !(r->months >> (m - 1) & 1)) return false;
    int length = month_length(y, m);
    int from_end = length - d;
    if (!(r->days >> (d - 1) & 1) && !(from_end <= 6 && r->last_days >> from_end & 1)) return false;
    int weekday = (int)(((day + 3) % 7 + 7) % 7);        /* 0 = Monday */
    if (!(r->weekdays >> weekday & 1)) return false;
    return (r->nth >> ((d - 1) / 7) & 1) || (d + 7 > length && r->nth & 0x20);
}

bool event_next_day(const event_date_rule_t *r, int64_t from_day, int64_t *out)
{
    int64_t day = from_day;
    for (int evaluated = 0; evaluated < EVENT_SEARCH_DAYS;) {
        int y, m, d;
        civil_from_days(day, &y, &m, &d);
        if (!year_allowed(r, y)) {
            int next = next_year(r, y);
            if (!next) return false;
            day = days_from_civil(next, 1, 1);
            continue;
        }
        if (event_day_matches(r, day)) { *out = day; return true; }
        ++day;
        ++evaluated;
    }
    return false;
}

/* ---- times of day ---- */

void event_times_init(event_times_t *t) { memset(t, 0, sizeof *t); }

bool event_times_all_day(const event_times_t *t) { return !t->pattern && !t->count; }

static int two_digits(const char *s, int max)
{
    if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9') return -1;
    int v = (s[0] - '0') * 10 + s[1] - '0';
    return v <= max ? v : -1;
}

bool event_times_add(event_times_t *t, const char *text, char err[EVENT_ERROR_MAX])
{
    size_t n = text ? strlen(text) : 0;
    int h = n >= 5 ? two_digits(text, 23) : -1, m = n >= 5 ? two_digits(text + 3, 59) : -1, s = 0;
    if (n == 8) s = text[5] == ':' ? two_digits(text + 6, 59) : -1;
    if ((n != 5 && n != 8) || text[2] != ':' || h < 0 || m < 0 || s < 0) {
        fail(err, "times: '%.12s' is not HH:MM or HH:MM:SS", text ? text : "");
        return false;
    }
    if (t->pattern) { fail(err, "times: cannot mix a list and a pattern"); return false; }
    int32_t v = h * 3600 + m * 60 + s;
    int i = 0;
    while (i < t->count && t->list[i] < v) ++i;
    if (i < t->count && t->list[i] == v) return true;
    if (t->count == EVENT_TIMES_MAX) { fail(err, "times: at most %d entries", EVENT_TIMES_MAX); return false; }
    memmove(&t->list[i + 1], &t->list[i], (size_t)(t->count - i) * sizeof t->list[0]);
    t->list[i] = v;
    ++t->count;
    return true;
}

bool event_times_pattern(event_times_t *t, const char *hours, const char *minutes,
                         const char *seconds, char err[EVENT_ERROR_MAX])
{
    static const field_t fh = {"hours", 0, 23, NULL, -1};
    static const field_t fm = {"minutes", 0, 59, NULL, -1};
    static const field_t fs = {"seconds", 0, 59, NULL, -1};
    uint64_t h = 0xffffff, m = 1, s = 1;
    if (!hours && !minutes && !seconds) { fail(err, "times: give hours, minutes or seconds"); return false; }
    if ((hours && !parse_field(hours, &fh, &h, NULL, err)) ||
        (minutes && !parse_field(minutes, &fm, &m, NULL, err)) ||
        (seconds && !parse_field(seconds, &fs, &s, NULL, err))) return false;
    event_times_init(t);
    t->pattern = true;
    t->hours = (uint32_t)h;
    t->minutes = m;
    t->seconds = s;
    return true;
}

uint32_t event_times_per_day(const event_times_t *t)
{
    if (!t->pattern) return t->count;
    return (uint32_t)__builtin_popcountll(t->hours) * (uint32_t)__builtin_popcountll(t->minutes) *
           (uint32_t)__builtin_popcountll(t->seconds);
}

static int next_bit(uint64_t bits, int from, int limit)
{
    for (int i = from; i < limit; ++i)
        if (bits >> i & 1) return i;
    return -1;
}

int32_t event_times_next(const event_times_t *t, int32_t from)
{
    if (from < 0) from = 0;
    if (!t->pattern) {
        for (int i = 0; i < t->count; ++i)
            if (t->list[i] >= from) return t->list[i];
        return -1;
    }
    int h = from / 3600, m = from / 60 % 60, s = from % 60;
    for (;;) {
        int hh = next_bit(t->hours, h, 24);
        if (hh < 0) return -1;
        if (hh != h) { h = hh; m = 0; s = 0; }
        int mm = next_bit(t->minutes, m, 60);
        if (mm < 0) { ++h; m = 0; s = 0; continue; }
        if (mm != m) { m = mm; s = 0; }
        int ss = next_bit(t->seconds, s, 60);
        if (ss < 0) { s = 0; if (++m == 60) { m = 0; ++h; } continue; }
        return h * 3600 + m * 60 + ss;
    }
}

/* ---- occurrences ---- */

bool event_next_local(const event_date_rule_t *r, const event_times_t *t,
                      int64_t after_local, int64_t *local)
{
    if (event_times_all_day(t)) return false;
    int64_t day = floor_div(after_local, 86400);
    int32_t from = (int32_t)(after_local - day * 86400) + 1;
    if (from == 86400) { ++day; from = 0; }
    int64_t limit = day + EVENT_SEARCH_DAYS;
    int64_t first = day;
    while (event_next_day(r, day, &day) && day < limit) {
        int32_t tod = event_times_next(t, day == first ? from : 0);
        if (tod >= 0) { *local = day * 86400 + tod; return true; }
        ++day;
    }
    return false;
}

bool event_next_unix(const event_date_rule_t *r, const event_times_t *t, const tz_rule_t *tz,
                     int64_t after_unix, int64_t *unix_s)
{
    /* Local instants map monotonically to unix time (gaps collapse onto the
     * transition, repeats take the first pass), so any local time after the
     * local time of after_unix fires after it. The loop is a safeguard. */
    int64_t local = after_unix + (int64_t)tz_rule_offset_minutes(tz, after_unix, NULL) * 60;
    for (int guard = 0; guard < 86400; ++guard) {
        int64_t candidate;
        if (!event_next_local(r, t, local, &candidate)) return false;
        int64_t u = tz_rule_local_to_unix(tz, candidate, NULL);
        if (u > after_unix) { *unix_s = u; return true; }
        local = candidate;
    }
    return false;
}

uint32_t event_period_count(const event_date_rule_t *r, const event_times_t *t)
{
    event_date_rule_t every_year = *r;
    every_year.year_count = 0;
    uint32_t days = 0;
    for (int64_t day = WINDOW_FIRST_DAY; day < WINDOW_FIRST_DAY + WINDOW_DAYS; ++day)
        days += event_day_matches(&every_year, day);
    uint32_t per_day = event_times_per_day(t);
    return days * (per_day ? per_day : 1);
}
