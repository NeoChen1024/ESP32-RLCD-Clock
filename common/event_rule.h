#ifndef RLCD_EVENT_RULE_H
#define RLCD_EVENT_RULE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "tz_rule.h"

/*
 * Event date rules and times of day (docs/events.md), shared by host tests,
 * the host simulator and the firmware.
 *
 * Every numeric field uses one cron-like syntax: comma-separated items, each
 * a value, a range a-b, '*', or a range or '*' followed by /N. Weekdays also
 * accept mon..sun; days accept L and L-1..L-6; nth accepts L. Each field
 * compiles to a bitmap, and a day matches when every field matches (AND,
 * unlike cron's day-of-month OR weekday). Times of day are either a sorted
 * list or an hours x minutes x seconds pattern.
 *
 * Days are local days since 1970-01-01 and local instants are local seconds
 * since then, i.e. unix seconds plus the local offset east of UTC.
 */

#define EVENT_ERROR_MAX 96
#define EVENT_TITLE_MAX 40
#define EVENT_TIMES_MAX 8
#define EVENT_YEAR_RANGES 4
/* Next-occurrence searches give up after this many evaluated days, enough
 * for a 29 February rule. */
#define EVENT_SEARCH_DAYS (8 * 366)

typedef struct {
    uint16_t months;      /* bit m-1 */
    uint32_t days;        /* bit d-1 */
    uint8_t last_days;    /* bit k: L-k (bit 0 is L) */
    uint8_t weekdays;     /* bit 0 Monday .. bit 6 Sunday */
    uint8_t nth;          /* bit n-1 for n = 1..5, bit 5 for L */
    uint8_t year_count;   /* 0: every year */
    struct { int16_t first, last; } years[EVENT_YEAR_RANGES];
} event_date_rule_t;

typedef struct {
    bool pattern;
    uint8_t count;                    /* list form; 0 with !pattern is all-day */
    int32_t list[EVENT_TIMES_MAX];    /* seconds of the day, ascending, unique */
    uint32_t hours;                   /* pattern form, bit per value */
    uint64_t minutes, seconds;
} event_times_t;

/* One upcoming-list entry, as carried in clock_model_t for the face. */
#define FACE_EVENTS_MAX 3
typedef struct {
    char title[EVENT_TITLE_MAX + 1];
    int64_t local_day;    /* local days since 1970-01-01 */
    int32_t local_tod;    /* seconds of the local day; 0 when all_day */
    bool all_day;
    bool now;             /* within its duration */
} face_event_t;

/* A rule that matches every day; fields then narrow it. */
void event_rule_init(event_date_rule_t *r);
/* field is "years", "months", "days", "weekdays" or "nth". */
bool event_rule_set(event_date_rule_t *r, const char *field, const char *text,
                    char err[EVENT_ERROR_MAX]);
bool event_day_matches(const event_date_rule_t *r, int64_t day);
/* First matching day >= from_day within the search bound. */
bool event_next_day(const event_date_rule_t *r, int64_t from_day, int64_t *day);

/* All-day until a list time or a pattern is given. */
void event_times_init(event_times_t *t);
/* List form: "HH:MM" or "HH:MM:SS"; duplicates are merged. */
bool event_times_add(event_times_t *t, const char *text, char err[EVENT_ERROR_MAX]);
/* Pattern form. NULL hours means every hour; NULL minutes or seconds mean 0.
 * At least one field must be given. */
bool event_times_pattern(event_times_t *t, const char *hours, const char *minutes,
                         const char *seconds, char err[EVENT_ERROR_MAX]);
bool event_times_all_day(const event_times_t *t);
/* Firing times per day. */
uint32_t event_times_per_day(const event_times_t *t);
/* First time of day >= from (seconds), or -1. */
int32_t event_times_next(const event_times_t *t, int32_t from);

/* First matching local instant strictly after after_local. */
bool event_next_local(const event_date_rule_t *r, const event_times_t *t,
                      int64_t after_local, int64_t *local);
/* First firing instant strictly after after_unix, in unix seconds. A local
 * time skipped by a daylight-time change fires at the transition, and a
 * repeated local time fires on its first pass only (cron behavior). */
bool event_next_unix(const event_date_rule_t *r, const event_times_t *t, const tz_rule_t *tz,
                     int64_t after_unix, int64_t *unix_s);

/* Occurrences in the fixed reference window 2028-01-01..2031-12-31 (one leap
 * year), ignoring years: matching days times firing times per day. Fewer
 * means a longer period and a higher priority. Zero means the rule can
 * never match. */
uint32_t event_period_count(const event_date_rule_t *r, const event_times_t *t);
#endif
