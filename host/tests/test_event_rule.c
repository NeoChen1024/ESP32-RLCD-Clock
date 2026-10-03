#define _DEFAULT_SOURCE
#include "event_rule.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static char err[EVENT_ERROR_MAX];

/* glibc's timegm is the independent calendar oracle. */
static int64_t unix_of(int y, int mo, int d, int h, int mi, int s)
{
    struct tm tm = {.tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d,
                    .tm_hour = h, .tm_min = mi, .tm_sec = s};
    return (int64_t)timegm(&tm);
}
static int64_t day_of(int y, int mo, int d) { return unix_of(y, mo, d, 0, 0, 0) / 86400; }

static event_date_rule_t rule(const char *field, const char *text)
{
    event_date_rule_t r;
    event_rule_init(&r);
    if (field && !event_rule_set(&r, field, text, err)) { printf("FAIL %s=%s: %s\n", field, text, err); assert(0); }
    return r;
}

static void set(event_date_rule_t *r, const char *field, const char *text)
{
    if (!event_rule_set(r, field, text, err)) { printf("FAIL %s=%s: %s\n", field, text, err); assert(0); }
}

static void bad(const char *field, const char *text)
{
    event_date_rule_t r;
    event_rule_init(&r);
    err[0] = 0;
    assert(!event_rule_set(&r, field, text, err));
    assert(err[0]);
}

static void test_syntax(void)
{
    assert(rule("months", "*/3").months == 0x249);              /* 1,4,7,10 */
    assert(rule("months", "1,4,7,10").months == 0x249);
    assert(rule("months", "3-5,9").months == (0x1c | 0x100));
    assert(rule("months", " 1 , 2 ").months == 0x3);
    assert(rule("weekdays", "sat,sun").weekdays == 0x60);
    assert(rule("weekdays", "Mon-Fri").weekdays == 0x1f);
    assert(rule("weekdays", "1-7/2").weekdays == 0x55);
    event_date_rule_t d = rule("days", "1,15,L,L-2");
    assert(d.days == (1u | 1u << 14) && d.last_days == 0x5);
    assert(rule("nth", "2,L").nth == (0x2 | 0x20));

    event_times_t t;
    assert(event_times_pattern(&t, NULL, "10-59/20", NULL, err));
    assert(t.minutes == (1ULL << 10 | 1ULL << 30 | 1ULL << 50) && t.hours == 0xffffff && t.seconds == 1);

    bad("months", "");
    bad("months", "13");
    bad("months", "0");
    bad("months", "1-");
    bad("months", "5-3");
    bad("months", "*/0");
    bad("months", "1,,2");
    bad("months", "jan");
    bad("months", "L");
    bad("days", "L-7");
    bad("days", "32");
    bad("weekdays", "funday");
    bad("weekdays", "monday");
    bad("nth", "6");
    bad("nth", "L-1");
    bad("years", "1969");
    bad("years", "2030-2027");
    bad("years", "2027,2028,2029,2030,2031");
    bad("decade", "1");
    assert(!event_times_pattern(&t, NULL, NULL, NULL, err));
    assert(!event_times_pattern(&t, "24", NULL, NULL, err));
    assert(!event_times_pattern(&t, NULL, "60", NULL, err));
}

static void test_days(void)
{
    event_date_rule_t last = rule("days", "L");
    assert(event_day_matches(&last, day_of(2028, 2, 29)));
    assert(!event_day_matches(&last, day_of(2028, 2, 28)));
    assert(event_day_matches(&last, day_of(2027, 2, 28)));
    assert(event_day_matches(&last, day_of(2027, 4, 30)));
    assert(event_day_matches(&last, day_of(2027, 12, 31)));

    event_date_rule_t before_last = rule("days", "L-1");
    assert(event_day_matches(&before_last, day_of(2027, 4, 29)));
    assert(!event_day_matches(&before_last, day_of(2027, 4, 30)));

    /* Friday the 13th: day and weekday combine with AND. */
    event_date_rule_t f13 = rule("days", "13");
    set(&f13, "weekdays", "fri");
    int64_t day = day_of(2026, 1, 1), found[3];
    for (int i = 0; i < 3; ++i) { assert(event_next_day(&f13, day, &found[i])); day = found[i] + 1; }
    assert(found[0] == day_of(2026, 2, 13) && found[1] == day_of(2026, 3, 13) &&
           found[2] == day_of(2026, 11, 13));

    event_date_rule_t second_tue = rule("weekdays", "tue");
    set(&second_tue, "nth", "2");
    assert(event_next_day(&second_tue, day_of(2027, 5, 1), &day) && day == day_of(2027, 5, 11));
    event_date_rule_t last_fri = rule("weekdays", "fri");
    set(&last_fri, "nth", "L");
    assert(event_next_day(&last_fri, day_of(2027, 5, 1), &day) && day == day_of(2027, 5, 28));

    /* 29 February from just after one leap day reaches the next one. */
    event_date_rule_t feb29 = rule("months", "2");
    set(&feb29, "days", "29");
    assert(event_next_day(&feb29, day_of(2028, 3, 1), &day) && day == day_of(2032, 2, 29));

    /* Years: across the year boundary, a far year, and an exhausted range. */
    event_date_rule_t new_year = rule("months", "1");
    set(&new_year, "days", "1");
    set(&new_year, "years", "2027");
    assert(event_next_day(&new_year, day_of(2026, 10, 1), &day) && day == day_of(2027, 1, 1));
    assert(!event_next_day(&new_year, day_of(2027, 1, 2), &day));
    set(&new_year, "years", "2040-2041");
    assert(event_next_day(&new_year, day_of(2026, 10, 1), &day) && day == day_of(2040, 1, 1));

    /* Never matches. */
    event_date_rule_t never = rule("months", "2");
    set(&never, "days", "31");
    assert(!event_next_day(&never, day_of(2026, 1, 1), &day));
}

static void test_times(void)
{
    event_times_t t;
    event_times_init(&t);
    assert(event_times_all_day(&t) && event_times_per_day(&t) == 0);
    assert(event_times_add(&t, "17:40", err));
    assert(event_times_add(&t, "08:15", err));
    assert(event_times_add(&t, "08:15:00", err));               /* duplicate */
    assert(t.count == 2 && t.list[0] == 8 * 3600 + 15 * 60);
    assert(event_times_next(&t, 0) == 8 * 3600 + 15 * 60);
    assert(event_times_next(&t, 8 * 3600 + 15 * 60 + 1) == 17 * 3600 + 40 * 60);
    assert(event_times_next(&t, 17 * 3600 + 40 * 60 + 1) == -1);
    assert(!event_times_add(&t, "8:15", err));
    assert(!event_times_add(&t, "24:00", err));
    assert(!event_times_add(&t, "12:00:60", err));
    assert(!event_times_add(&t, "12-00", err));
    for (int i = 0; i < 6; ++i) { char s[6]; snprintf(s, sizeof s, "0%d:00", i); assert(event_times_add(&t, s, err)); }
    assert(!event_times_add(&t, "23:59", err));                 /* ninth entry */

    assert(event_times_pattern(&t, "9-17", "0,30", NULL, err));
    assert(event_times_per_day(&t) == 18);
    assert(event_times_next(&t, 0) == 9 * 3600);
    assert(event_times_next(&t, 9 * 3600 + 1) == 9 * 3600 + 1800);
    assert(event_times_next(&t, 17 * 3600 + 1801) == -1);
    assert(event_times_pattern(&t, "12", "0", "*/10", err));
    assert(event_times_next(&t, 12 * 3600 + 51) == -1);
    assert(event_times_next(&t, 12 * 3600 + 41) == 12 * 3600 + 50);
    assert(!event_times_add(&t, "01:00", err));                 /* list after pattern */
}

/* Brute force: membership checked per second, independently of
 * event_times_next and event_next_day. */
static bool tod_in(const event_times_t *t, int32_t tod)
{
    if (!t->pattern) {
        for (int i = 0; i < t->count; ++i) if (t->list[i] == tod) return true;
        return false;
    }
    return (t->hours >> (tod / 3600) & 1) && (t->minutes >> (tod / 60 % 60) & 1) && (t->seconds >> (tod % 60) & 1);
}

static void compare_utc(const event_date_rule_t *r, const event_times_t *t, int64_t after)
{
    tz_rule_t utc;
    assert(tz_rule_parse("UTC0", &utc));
    int64_t expect = -1;
    for (int64_t u = after + 1; u < after + 3 * 86400; ++u)
        if (event_day_matches(r, u / 86400) && tod_in(t, (int32_t)(u % 86400))) { expect = u; break; }
    int64_t got;
    bool found = event_next_unix(r, t, &utc, after, &got);
    if (expect < 0) return;              /* beyond the brute-force window */
    if (!found || got != expect) {
        printf("FAIL next after %lld: got %lld (%d), expected %lld\n", (long long)after, (long long)got, found, (long long)expect);
        assert(0);
    }
}

static void test_brute_force(void)
{
    event_date_rule_t weekdays = rule("weekdays", "mon-fri");
    event_date_rule_t every = rule(NULL, NULL);
    event_date_rule_t month_end = rule("days", "L,1");
    event_times_t office, quarter, list, burst;
    assert(event_times_pattern(&office, "9-17", "0,30", NULL, err));
    assert(event_times_pattern(&quarter, NULL, "*/15", NULL, err));
    event_times_init(&list);
    assert(event_times_add(&list, "00:00:00", err) && event_times_add(&list, "23:59:59", err));
    assert(event_times_pattern(&burst, "0,23", "59,0", "58-59,0-1", err));
    int64_t base = unix_of(2027, 2, 26, 0, 0, 0);   /* Friday before a short month's end */
    for (int64_t after = base; after < base + 4 * 86400; after += 7919) {
        compare_utc(&weekdays, &office, after);
        compare_utc(&every, &quarter, after);
        compare_utc(&month_end, &list, after);
        compare_utc(&every, &burst, after);
    }
    /* Exact boundaries: an occurrence equal to after is not "next". */
    compare_utc(&every, &quarter, unix_of(2027, 3, 1, 10, 15, 0));
    compare_utc(&month_end, &list, unix_of(2027, 2, 28, 23, 59, 59));
}

static void test_local_to_unix(void)
{
    tz_rule_t cet;
    tz_local_kind_t kind;
    assert(tz_rule_parse("CET-1CEST,M3.5.0,M10.5.0/3", &cet));
    /* Spring forward 2027-03-28 01:00 UTC: local 02:00-02:59 does not exist. */
    assert(tz_rule_local_to_unix(&cet, unix_of(2027, 3, 28, 2, 30, 0), &kind) == unix_of(2027, 3, 28, 1, 0, 0));
    assert(kind == TZ_LOCAL_SKIPPED);
    assert(tz_rule_local_to_unix(&cet, unix_of(2027, 3, 28, 1, 59, 59), &kind) == unix_of(2027, 3, 28, 0, 59, 59));
    assert(kind == TZ_LOCAL_UNIQUE);
    assert(tz_rule_local_to_unix(&cet, unix_of(2027, 3, 28, 3, 0, 0), &kind) == unix_of(2027, 3, 28, 1, 0, 0));
    /* Fall back 2027-10-31 01:00 UTC: local 02:00-02:59 happens twice. */
    assert(tz_rule_local_to_unix(&cet, unix_of(2027, 10, 31, 2, 30, 0), &kind) == unix_of(2027, 10, 31, 0, 30, 0));
    assert(kind == TZ_LOCAL_REPEATED);
    assert(tz_rule_local_to_unix(&cet, unix_of(2027, 10, 31, 3, 0, 0), &kind) == unix_of(2027, 10, 31, 2, 0, 0));
    assert(kind == TZ_LOCAL_UNIQUE);

    /* Round trip across two years in both hemispheres and a negative-DST rule;
     * only second passes of repeated times map elsewhere. */
    const char *rules[] = {"CET-1CEST,M3.5.0,M10.5.0/3", "<-03>3<-02>,M10.1.0/0,M3.3.0/0",
                           "IST-1GMT0,M10.5.0,M3.5.0/1", "CST-8"};
    for (size_t i = 0; i < sizeof rules / sizeof rules[0]; ++i) {
        tz_rule_t r;
        assert(tz_rule_parse(rules[i], &r));
        for (int64_t u = unix_of(2027, 1, 1, 0, 0, 0); u < unix_of(2029, 1, 1, 0, 0, 0); u += 599) {
            int64_t local = u + tz_rule_offset_minutes(&r, u, NULL) * 60LL;
            int64_t back = tz_rule_local_to_unix(&r, local, &kind);
            if (back != u && !(kind == TZ_LOCAL_REPEATED && back < u)) {
                printf("FAIL %s round trip at %lld -> %lld\n", rules[i], (long long)u, (long long)back);
                assert(0);
            }
        }
    }
}

static int64_t next_of(const event_date_rule_t *r, const event_times_t *t, const tz_rule_t *tz, int64_t after)
{
    int64_t u;
    assert(event_next_unix(r, t, tz, after, &u));
    return u;
}

static void test_daylight_time(void)
{
    tz_rule_t cet;
    assert(tz_rule_parse("CET-1CEST,M3.5.0,M10.5.0/3", &cet));
    event_date_rule_t every = rule(NULL, NULL);
    event_times_t at0230, quarter, hourly;
    event_times_init(&at0230);
    assert(event_times_add(&at0230, "02:30", err));
    assert(event_times_pattern(&quarter, NULL, "*/15", NULL, err));
    assert(event_times_pattern(&hourly, NULL, "0", NULL, err));

    /* Spring forward: a skipped time fires at the transition, once. */
    assert(next_of(&every, &at0230, &cet, unix_of(2027, 3, 27, 12, 0, 0)) == unix_of(2027, 3, 28, 1, 0, 0));
    assert(next_of(&every, &at0230, &cet, unix_of(2027, 3, 28, 1, 0, 0)) == unix_of(2027, 3, 29, 0, 30, 0));
    assert(next_of(&every, &quarter, &cet, unix_of(2027, 3, 28, 0, 45, 0)) == unix_of(2027, 3, 28, 1, 0, 0));
    assert(next_of(&every, &quarter, &cet, unix_of(2027, 3, 28, 1, 0, 0)) == unix_of(2027, 3, 28, 1, 15, 0));

    /* Fall back: a repeated time fires on its first pass only. */
    assert(next_of(&every, &at0230, &cet, unix_of(2027, 10, 30, 12, 0, 0)) == unix_of(2027, 10, 31, 0, 30, 0));
    assert(next_of(&every, &at0230, &cet, unix_of(2027, 10, 31, 0, 30, 0)) == unix_of(2027, 11, 1, 1, 30, 0));
    assert(next_of(&every, &hourly, &cet, unix_of(2027, 10, 31, 0, 0, 0)) == unix_of(2027, 10, 31, 2, 0, 0));
    assert(next_of(&every, &quarter, &cet, unix_of(2027, 10, 31, 0, 45, 0)) == unix_of(2027, 10, 31, 2, 0, 0));

    /* Local date boundaries follow the zone, not UTC. */
    tz_rule_t taipei;
    assert(tz_rule_parse("CST-8", &taipei));
    event_date_rule_t new_year = rule("months", "1");
    set(&new_year, "days", "1");
    event_times_t midnight;
    event_times_init(&midnight);
    assert(event_times_add(&midnight, "00:00:00", err));
    assert(next_of(&new_year, &midnight, &taipei, unix_of(2026, 10, 1, 0, 0, 0)) == unix_of(2026, 12, 31, 16, 0, 0));
    set(&new_year, "years", "2027");
    int64_t u;
    assert(!event_next_unix(&new_year, &midnight, &taipei, unix_of(2026, 12, 31, 16, 0, 0), &u));
    event_times_t all_day;
    event_times_init(&all_day);
    assert(!event_next_unix(&every, &all_day, &taipei, 0, &u));
}

static void test_period(void)
{
    event_times_t once_a_day, hourly;
    event_times_init(&once_a_day);
    assert(event_times_add(&once_a_day, "08:00", err));
    assert(event_times_pattern(&hourly, NULL, "0", NULL, err));
    event_date_rule_t yearly = rule("months", "1");
    set(&yearly, "days", "1");
    event_date_rule_t feb29 = rule("months", "2");
    set(&feb29, "days", "29");
    event_date_rule_t never = rule("months", "2");
    set(&never, "days", "30");
    event_date_rule_t every = rule(NULL, NULL);
    assert(event_period_count(&yearly, &once_a_day) == 4);
    set(&yearly, "years", "2027");                              /* years are ignored */
    assert(event_period_count(&yearly, &once_a_day) == 4);
    assert(event_period_count(&feb29, &once_a_day) == 1);
    event_date_rule_t month_end = rule("days", "L"), weekend = rule("weekdays", "sat,sun");
    assert(event_period_count(&month_end, &once_a_day) == 48);
    assert(event_period_count(&weekend, &once_a_day) == 418);
    assert(event_period_count(&every, &hourly) == 1461 * 24);
    assert(event_period_count(&never, &once_a_day) == 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    test_syntax();
    test_days();
    test_times();
    test_brute_force();
    test_local_to_unix();
    test_daylight_time();
    test_period();
    puts("event_rule: ok");
    return 0;
}
