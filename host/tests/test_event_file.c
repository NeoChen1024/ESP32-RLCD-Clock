#define _DEFAULT_SOURCE
#include "event_file.h"
#include "storage_files.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static char err[EVENT_ERROR_MAX];

static int64_t unix_of(int y, int mo, int d, int h, int mi, int s)
{
    struct tm tm = {.tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d,
                    .tm_hour = h, .tm_min = mi, .tm_sec = s};
    return (int64_t)timegm(&tm);
}

static event_t parse(const char *json)
{
    event_t e;
    if (!event_parse(json, strlen(json), &e, err)) { printf("FAIL %s: %s\n", json, err); assert(0); }
    return e;
}

static void bad(const char *json, const char *expect)
{
    event_t e;
    err[0] = 0;
    if (event_parse(json, strlen(json), &e, err) || !strstr(err, expect)) {
        printf("FAIL %s: got '%s', expected '%s'\n", json, err, expect);
        assert(0);
    }
}

static void test_parse(void)
{
    /* The example from docs/events.md. */
    event_t e = parse("{\"title\": \"New Year\", \"armed\": true, \"once\": true,"
                      " \"rule\": {\"years\": \"2027\", \"months\": \"1\", \"days\": \"1\"},"
                      " \"times\": [\"00:00:00\"], \"duration\": \"00:30\","
                      " \"sound\": {\"file\": \"fanfare.flac\", \"loop\": true, \"volume\": 90}}");
    assert(!strcmp(e.title, "New Year") && e.armed && e.once && e.list);
    assert(e.rule.year_count == 1 && e.rule.months == 1 && e.rule.days == 1);
    assert(e.times.count == 1 && e.times.list[0] == 0 && e.duration_s == 1800);
    assert(e.has_sound && !strcmp(e.sound, "sounds/fanfare.flac") && e.loop && e.volume == 90);
    assert(e.period == 4 && !e.has_due);

    /* Defaults, numbers for rule fields, a pattern, unknown top-level keys. */
    e = parse("{\"title\": \"Chime\", \"list\": false, \"rule\": {\"months\": 1},"
              " \"times\": {\"minutes\": \"0\"}, \"note\": {\"kept\": [1, 2]}}");
    assert(e.armed && !e.once && !e.list && !e.has_sound && e.volume == -1);
    assert(e.times.pattern && e.times.minutes == 1 && e.rule.months == 1);
    assert(e.period == 31 * 4 * 24);
    e = parse("{\"title\": \"Market\", \"rule\": {\"weekdays\": \"sat,sun\"}, \"times\": []}");
    assert(event_times_all_day(&e.times) && e.period == 418);
    e = parse("{\"title\": \"Due\", \"once\": true, \"times\": [\"08:00\"], \"due\": \"2028-02-29T08:00:00\"}");
    assert(e.has_due && e.due_local == unix_of(2028, 2, 29, 8, 0, 0));

    bad("[]", "JSON object");
    bad("{\"title\": \"x\"", "JSON object");
    bad("{}", "title");
    bad("{\"title\": \"\"}", "title");
    bad("{\"title\": \"\xe9\xac\xa7\xe9\x90\x98\"}", "ASCII");
    bad("{\"title\": \"12345678901234567890123456789012345678901\"}", "title");
    bad("{\"title\": \"x\", \"armed\": 1}", "armed");
    bad("{\"title\": \"x\", \"rule\": {\"month\": \"1\"}}", "unknown key 'month'");
    bad("{\"title\": \"x\", \"rule\": {\"months\": \"13\"}}", "months");
    bad("{\"title\": \"x\", \"rule\": {\"months\": 1.5}}", "months");
    bad("{\"title\": \"x\", \"times\": \"08:00\"}", "times");
    bad("{\"title\": \"x\", \"times\": [8]}", "times");
    bad("{\"title\": \"x\", \"times\": {\"minute\": \"0\"}}", "unknown key 'minute'");
    bad("{\"title\": \"x\", \"times\": {}}", "times");
    bad("{\"title\": \"x\", \"duration\": \"00:30\"}", "all-day");
    bad("{\"title\": \"x\", \"times\": [\"08:00\"], \"duration\": \"0:30\"}", "duration");
    bad("{\"title\": \"x\", \"times\": [\"08:00\"], \"duration\": \"00:00\"}", "duration");
    bad("{\"title\": \"x\", \"sound\": {\"file\": \"../x.wav\"}}", "sound");
    bad("{\"title\": \"x\", \"sound\": {\"file\": \"x.mp3\"}}", "sound");
    bad("{\"title\": \"x\", \"sound\": {}}", "sound");
    bad("{\"title\": \"x\", \"sound\": {\"file\": \"x.wav\", \"volume\": 101}}", "volume");
    bad("{\"title\": \"x\", \"sound\": {\"file\": \"x.wav\", \"repeat\": true}}", "unknown key 'repeat'");
    bad("{\"title\": \"x\", \"due\": \"2027-02-29T00:00:00\"}", "due");
    bad("{\"title\": \"x\", \"due\": \"2027-01-01 00:00:00\"}", "due");
    bad("{\"title\": \"x\", \"rule\": {\"months\": \"2\", \"days\": \"30,31\"}}", "never matches");
    bad("{\"title\": \"x\", \"n\": [[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]}", "depth");
}

static void test_upcoming(void)
{
    tz_rule_t taipei;
    assert(tz_rule_parse("CST-8", &taipei));
    event_t events[] = {
        parse("{\"title\": \"Dinner\", \"times\": [\"18:00\"]}"),
        parse("{\"title\": \"Weekend market\", \"rule\": {\"weekdays\": \"sat,sun\"}}"),
        parse("{\"title\": \"Alarm\", \"times\": [\"07:30\"], \"duration\": \"08:00\"}"),
        parse("{\"title\": \"Chime\", \"list\": false, \"times\": {\"minutes\": \"0\"}}"),
        parse("{\"title\": \"Off\", \"armed\": false, \"times\": [\"13:00\"]}"),
        parse("{\"title\": \"New Year\", \"rule\": {\"months\": \"1\", \"days\": \"1\"}, \"times\": [\"00:00:00\"]}"),
        parse("{\"title\": \"Holiday\", \"rule\": {\"months\": \"10\", \"days\": \"2\"}}"),
        parse("{\"title\": \"Tea\", \"times\": [\"12:00:30\"]}"),
    };
    int64_t now = unix_of(2026, 10, 2, 4, 0, 0);          /* Friday 12:00 local */
    int64_t today = (now + 8 * 3600) / 86400;
    face_event_t out[8];
    int n = event_upcoming(events, 8, &taipei, now, out, 8);
    assert(n == 5);
    assert(!strcmp(out[0].title, "Holiday") && out[0].all_day && out[0].local_day == today);
    assert(!strcmp(out[1].title, "Alarm") && out[1].now && out[1].local_tod == 7 * 3600 + 1800);
    assert(!strcmp(out[2].title, "Tea") && !out[2].now && out[2].local_tod == 12 * 3600 + 30);
    assert(!strcmp(out[3].title, "Dinner") && out[3].local_day == today && out[3].local_tod == 18 * 3600);
    assert(!strcmp(out[4].title, "Weekend market") && out[4].all_day && out[4].local_day == today + 1);

    /* Bounded output keeps the earliest entries. */
    assert(event_upcoming(events, 8, &taipei, now, out, 3) == 3);
    assert(!strcmp(out[0].title, "Holiday") && !strcmp(out[2].title, "Tea"));

    /* After its duration the alarm moves to tomorrow; New Year enters the
     * seven-day window on 26 December. */
    now = unix_of(2026, 12, 26, 8, 0, 0);                  /* Saturday 16:00 local */
    n = event_upcoming(events, 8, &taipei, now, out, 8);
    bool new_year = false, alarm_tomorrow = false;
    for (int i = 0; i < n; ++i) {
        new_year |= !strcmp(out[i].title, "New Year") && out[i].local_day == (now + 8 * 3600) / 86400 + 6;
        alarm_tomorrow |= !strcmp(out[i].title, "Alarm") && !out[i].now;
    }
    assert(new_year && alarm_tomorrow);
}

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}

static void test_storage(void)
{
    assert(storage_file_allowed("events/new year.json"));
    assert(storage_directory_allowed("events/"));
    assert(!storage_file_allowed("events/x.txt"));
    assert(!storage_file_allowed("events/sub/x.json"));
    const char *path = "./event-validate.json";
    write_file(path, "{\"title\": \"Dinner\", \"times\": [\"18:00\"]}");
    assert(storage_validate_file("events/dinner.json", path));
    write_file(path, "{\"title\": \"Dinner\", \"times\": [\"25:00\"]}");
    assert(!storage_validate_file("events/dinner.json", path));
    assert(storage_validate_file("config/x.json", path));       /* generic JSON only */
    event_t e;
    assert(!event_file_load(path, &e, err) && strstr(err, "times"));
    assert(!event_file_load("./missing.json", &e, err));
    unlink(path);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    test_parse();
    test_upcoming();
    test_storage();
    puts("event_file: ok");
    return 0;
}
