#ifndef RLCD_EVENT_FILE_H
#define RLCD_EVENT_FILE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "event_rule.h"
#include "storage_files.h"
#include "tz_rule.h"

/*
 * One events/<name>.json file (docs/events.md), parsed and validated the
 * same way for uploads, the firmware scheduler and the host simulator.
 * Unknown top-level keys are allowed and left for device rewrites to keep;
 * unknown keys inside "rule", "times" and "sound" are rejected as typos.
 */

#define EVENTS_MAX 32
#define EVENT_DAYS_AHEAD 7

typedef struct {
    char title[EVENT_TITLE_MAX + 1];
    bool armed;                  /* default true */
    bool once;
    bool list;                   /* shown in the upcoming list; default true */
    event_date_rule_t rule;
    event_times_t times;         /* all-day when empty */
    int32_t duration_s;          /* 0: none */
    bool has_due;
    int64_t due_local;           /* local seconds since 1970-01-01 */
    bool has_sound;
    char sound[STORAGE_REL_MAX]; /* sounds/<file> */
    bool loop;
    int8_t volume;               /* 0..100, -1: the player's volume */
    uint32_t period;             /* event_period_count(), > 0 */
} event_t;

bool event_parse(const char *text, size_t length, event_t *out, char err[EVENT_ERROR_MAX]);
/* Read and parse one file of at most STORAGE_JSON_MAX bytes. */
bool event_file_load(const char *path, event_t *out, char err[EVENT_ERROR_MAX]);

/* Local wall time (seconds since 1970-01-01) of a unix instant. */
int64_t event_local_unix(const tz_rule_t *tz, int64_t unix_s);
/* A once event past its due time is disarmed by the scheduler. */
bool event_once_expired(const event_t *e, int64_t local_now);

/* Fill up to max upcoming-list entries for local days today .. today + 6,
 * in time order with all-day entries first on each day. Each armed event
 * with list enabled appears at most once: as NOW while within its duration,
 * else at its next occurrence. Returns the number filled. */
int event_upcoming(const event_t *events, int count, const tz_rule_t *tz, int64_t now_unix,
                   face_event_t *out, int max);
#endif
