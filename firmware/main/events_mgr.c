#include "events_mgr.h"
#include "audio_mgr.h"
#include "button_gesture.h"
#include "civil_date.h"
#include "model.h"
#include "sha1.h"
#include "sntp_mgr.h"
#include "storage_mgr.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cJSON.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "events";

#define BAD_MAX 16              /* invalid files reported by name */
#define NAMES_MAX 64            /* directory entries considered per reload */
#define TICK_MS 100
#define CATCH_UP_S 60           /* forward clock steps up to this fire what they skipped */
#define FACE_REFRESH_S 5
static const gpio_num_t s_buttons[] = {GPIO_NUM_0, GPIO_NUM_18};   /* BOOT, KEY; active low */

typedef struct {
    char name[STORAGE_REL_MAX];
    uint32_t hash[5];           /* SHA-1 of the file as loaded */
    int64_t next_unix;          /* -1: none or not computed */
    int64_t last_fired;         /* INT64_MIN: never */
    bool fired_ram;             /* a once event fired; RAM keeps it disarmed */
    bool needs_disarm;          /* its file still says armed */
    bool due_queued;            /* due written (or failed) since this load */
} slot_t;

typedef struct { char name[STORAGE_REL_MAX]; char error[EVENT_ERROR_MAX]; } bad_t;

typedef struct {
    char volume[8];
    int count, bad_count, ignored;
    event_t event[EVENTS_MAX];  /* contiguous for event_upcoming() */
    slot_t slot[EVENTS_MAX];
    bad_t bad[BAD_MAX];
} set_t;

typedef enum { JOB_NONE = 0, JOB_DISARM, JOB_DUE } job_kind_t;
typedef struct {
    job_kind_t kind;
    char volume[8];
    char name[STORAGE_REL_MAX];
    uint32_t hash[5];
    char due[48];
} job_t;

/* s_lock guards the live set and scheduler state. Lock order: storage
 * mutex, then s_lock; never take the storage mutex while holding s_lock. */
static SemaphoreHandle_t s_lock;
static set_t *s_live, *s_build;     /* PSRAM; s_build is storage-locked */
static char *s_file_buf;            /* storage-locked */
static char (*s_names)[STORAGE_REL_MAX];
static events_mgr_status_t s_status;
static bool s_dirty = true, s_have_last;
static int64_t s_last_now, s_face_at;
static char s_tz_text[TZ_RULE_TEXT_MAX];
static uint32_t s_ring_id = AUDIO_OWNER_EVENT - 1, s_ring_rank;
static char s_ring_name[STORAGE_REL_MAX];

/* The render task reads the face copy without waiting on s_lock. */
static portMUX_TYPE s_face_mux = portMUX_INITIALIZER_UNLOCKED;
static face_event_t s_face[FACE_EVENTS_MAX];
static int s_face_count;

static bool ensure_init(void)
{
    if (s_lock) return true;
    s_live = heap_caps_calloc(1, sizeof *s_live, MALLOC_CAP_SPIRAM);
    s_build = heap_caps_calloc(1, sizeof *s_build, MALLOC_CAP_SPIRAM);
    s_file_buf = heap_caps_malloc(STORAGE_JSON_MAX + 1, MALLOC_CAP_SPIRAM);
    s_names = heap_caps_malloc(NAMES_MAX * sizeof *s_names, MALLOC_CAP_SPIRAM);
    SemaphoreHandle_t lock = xSemaphoreCreateMutex();
    if (!s_live || !s_build || !s_file_buf || !s_names || !lock) {
        ESP_LOGE(TAG, "out of memory");
        return false;
    }
    s_lock = lock;
    return true;
}

/* ---- loading ---- */

/* Returns bytes read (0 when empty); *failed distinguishes I/O errors. */
static size_t read_file(const char *path, bool *failed)
{
    *failed = false;
    FILE *f = fopen(path, "rb");
    if (!f) { *failed = true; return 0; }
    size_t n = fread(s_file_buf, 1, STORAGE_JSON_MAX + 1, f);
    if (ferror(f)) *failed = true;
    if (fclose(f)) *failed = true;
    return *failed ? 0 : n;
}

static void hash_of(const char *data, size_t n, uint32_t hash[5])
{
    sha1_ctx_t c;
    sha1_init(&c);
    sha1_update(&c, data, n);
    sha1_final(&c, hash);
}

static int compare_names(const void *a, const void *b) { return strcmp(a, b); }

static void add_bad(set_t *set, const char *name, const char *error)
{
    if (set->bad_count == BAD_MAX) { set->ignored++; return; }
    bad_t *b = &set->bad[set->bad_count++];
    snprintf(b->name, sizeof b->name, "%s", name);
    snprintf(b->error, sizeof b->error, "%s", error);
}

void events_mgr_reload_locked(void)
{
    if (!ensure_init()) return;
    set_t *set = s_build;
    memset(set, 0, sizeof *set);
    const char *volume = storage_active_volume_locked();
    int names = 0;
    if (volume) {
        snprintf(set->volume, sizeof set->volume, "%s", volume);
        char path[STORAGE_PATH_MAX];
        snprintf(path, sizeof path, "%s/events", storage_root(volume));
        DIR *dir = opendir(path);
        struct dirent *entry;
        while (dir && (entry = readdir(dir))) {
            char relative[STORAGE_REL_MAX];
            int n = snprintf(relative, sizeof relative, "events/%s", entry->d_name);
            if (n < 0 || (size_t)n >= sizeof relative || !storage_file_allowed(relative)) continue;
            if (names == NAMES_MAX) { set->ignored++; continue; }
            snprintf(s_names[names++], STORAGE_REL_MAX, "%s", relative + 7);
        }
        if (dir) closedir(dir);
        qsort(s_names, (size_t)names, sizeof s_names[0], compare_names);
    }
    for (int i = 0; i < names; ++i) {
        char path[STORAGE_PATH_MAX], err[EVENT_ERROR_MAX];
        snprintf(path, sizeof path, "%s/events/%s", storage_root(volume), s_names[i]);
        if (set->count == EVENTS_MAX) { add_bad(set, s_names[i], "more than 32 events"); continue; }
        bool read_failed;
        size_t n = read_file(path, &read_failed);
        if (read_failed) { add_bad(set, s_names[i], "cannot read file"); continue; }
        if (!n || n > STORAGE_JSON_MAX) { add_bad(set, s_names[i], "file must be 1 byte to 16 KiB"); continue; }
        if (!event_parse(s_file_buf, n, &set->event[set->count], err)) { add_bad(set, s_names[i], err); continue; }
        slot_t *slot = &set->slot[set->count++];
        snprintf(slot->name, sizeof slot->name, "%s", s_names[i]);
        hash_of(s_file_buf, n, slot->hash);
        slot->next_unix = -1;
        slot->last_fired = INT64_MIN;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* Keep per-file runtime state: a fired occurrence never repeats, and a
     * once event whose rewrite failed stays disarmed while the file is the same. */
    for (int i = 0; i < set->count; ++i) {
        slot_t *slot = &set->slot[i];
        for (int j = 0; j < s_live->count; ++j) {
            const slot_t *old = &s_live->slot[j];
            if (strcmp(old->name, slot->name)) continue;
            slot->last_fired = old->last_fired;
            if (!memcmp(old->hash, slot->hash, sizeof slot->hash) && old->fired_ram) {
                slot->fired_ram = true;
                set->event[i].armed = false;
            }
            break;
        }
    }
    set_t *previous = s_live;
    s_live = set;
    s_build = previous;
    s_dirty = true;
    snprintf(s_status.volume, sizeof s_status.volume, "%s", set->volume);
    s_status.loaded = set->count;
    s_status.invalid = set->bad_count;
    s_status.ignored = set->ignored;
    xSemaphoreGive(s_lock);

    for (int i = 0; i < set->bad_count; ++i) ESP_LOGW(TAG, "%s: %s", set->bad[i].name, set->bad[i].error);
    ESP_LOGI(TAG, "%d event%s loaded from %s%s", set->count, set->count == 1 ? "" : "s",
             volume ? volume : "no volume", set->bad_count ? " (some invalid)" : "");
}

/* ---- scheduling (s_lock held) ---- */

static int64_t next_after(const event_t *e, int64_t after, const tz_rule_t *tz)
{
    int64_t u;
    return e->armed && event_next_unix(&e->rule, &e->times, tz, after, &u) ? u : -1;
}

/* Once events outrank everything; otherwise fewer occurrences rank higher. */
static uint32_t rank_of(const event_t *e) { return e->once ? 0 : e->period; }

static void suppressed(const event_t *e, int64_t now)
{
    snprintf(s_status.last_suppressed, sizeof s_status.last_suppressed, "%s", e->title);
    s_status.last_suppressed_unix = now;
    ESP_LOGI(TAG, "suppressed: %s", e->title);
}

static bool fire_due(set_t *set, int64_t now, const tz_rule_t *tz)
{
    int winner = -1;
    bool fired = false;
    for (int i = 0; i < set->count; ++i) {
        event_t *e = &set->event[i];
        slot_t *slot = &set->slot[i];
        if (!e->armed || slot->next_unix < 0 || slot->next_unix > now) continue;
        fired = true;
        slot->last_fired = slot->next_unix;
        snprintf(s_status.last_fired, sizeof s_status.last_fired, "%s", e->title);
        s_status.last_fired_unix = now;
        ESP_LOGI(TAG, "fired: %s (%s)", e->title, slot->name);
        if (e->once) {
            /* Suppressed or not, a once event has now happened. */
            e->armed = false;
            slot->fired_ram = slot->needs_disarm = true;
        }
        slot->next_unix = next_after(e, now, tz);
        if (!e->has_sound) continue;
        if (winner < 0 || rank_of(e) < rank_of(&set->event[winner])) {
            if (winner >= 0) suppressed(&set->event[winner], now);
            winner = i;
        } else {
            suppressed(e, now);
        }
    }
    if (winner < 0) return fired;

    const event_t *e = &set->event[winner];
    uint32_t owner = audio_mgr_owner();
    bool event_playing = owner >= AUDIO_OWNER_EVENT && owner == s_ring_id;
    if (event_playing && !strcmp(s_ring_name, set->slot[winner].name)) return fired;   /* keep playing */
    if (event_playing && rank_of(e) > s_ring_rank) { suppressed(e, now); return fired; }
    if (++s_ring_id < AUDIO_OWNER_EVENT) s_ring_id = AUDIO_OWNER_EVENT;
    s_ring_rank = rank_of(e);
    snprintf(s_ring_name, sizeof s_ring_name, "%s", set->slot[winner].name);
    snprintf(s_status.ringing_title, sizeof s_status.ringing_title, "%s", e->title);
    if (!audio_mgr_play_as(e->sound, e->loop, e->volume, s_ring_id))
        ESP_LOGW(TAG, "cannot queue %s for %s", e->sound, e->title);
    return fired;
}

static void make_job(job_t *job, job_kind_t kind, const set_t *set, const slot_t *slot)
{
    job->kind = kind;
    snprintf(job->volume, sizeof job->volume, "%s", set->volume);
    snprintf(job->name, sizeof job->name, "%s", slot->name);
    memcpy(job->hash, slot->hash, sizeof job->hash);
}

/* Disarm fired or expired once events and record due; one rewrite per tick. */
static void maintain_once(set_t *set, int64_t now, const tz_rule_t *tz, job_t *job)
{
    int64_t local_now = event_local_unix(tz, now);
    for (int i = 0; i < set->count; ++i) {
        event_t *e = &set->event[i];
        slot_t *slot = &set->slot[i];
        if (slot->needs_disarm) {
            slot->needs_disarm = false;
            make_job(job, JOB_DISARM, set, slot);
            return;
        }
        if (!e->once || !e->armed) continue;
        /* All-day events never fire; they are judged by day instead. */
        bool all_day = event_times_all_day(&e->times);
        int64_t today = civil_floor_div(local_now, 86400), day, next_local = -1;
        if (all_day && event_next_day(&e->rule, today, &day)) next_local = day * 86400;
        else if (!all_day && slot->next_unix >= 0)
            next_local = event_local_unix(tz, slot->next_unix);
        /* A missed occurrence must not wait for the next match. */
        bool missed = event_once_expired(e, local_now);
        if (next_local < 0 || missed) {
            ESP_LOGI(TAG, "expired: %s (%s)", e->title, slot->name);
            e->armed = false;
            slot->fired_ram = true;
            slot->next_unix = -1;
            make_job(job, JOB_DISARM, set, slot);
            return;
        }
        if (!e->has_due && !e->rule.year_count && !slot->due_queued) {
            slot->due_queued = true;
            time_t t = (time_t)next_local;
            struct tm tm;
            gmtime_r(&t, &tm);
            make_job(job, JOB_DUE, set, slot);
            snprintf(job->due, sizeof job->due, "%04d-%02d-%02dT%02d:%02d:%02d", tm.tm_year + 1900,
                     tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
            return;
        }
    }
}

static void set_face(const face_event_t *items, int count)
{
    taskENTER_CRITICAL(&s_face_mux);
    memcpy(s_face, items, (size_t)count * sizeof items[0]);
    s_face_count = count;
    taskEXIT_CRITICAL(&s_face_mux);
}

static void evaluate(job_t *job)
{
    sntp_mgr_status_t s = sntp_mgr_status();
    bool running = s.started && s.time_valid;
    int64_t now = s.unix_sec;
    tz_rule_t tz;
    model_tz_get(&tz, NULL);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    set_t *set = s_live;
    s_status.running = running;
    if (!running) {
        /* INVALID time stops events; nothing catches up afterwards. */
        s_have_last = false;
        for (int i = 0; i < set->count; ++i) set->slot[i].next_unix = -1;
        xSemaphoreGive(s_lock);
        set_face(NULL, 0);
        return;
    }
    bool step = !s_have_last || now < s_last_now || now - s_last_now > CATCH_UP_S;
    bool refresh_face = s_dirty || step || now - s_face_at >= FACE_REFRESH_S;
    if (s_dirty || step || strcmp(tz.text, s_tz_text)) {
        for (int i = 0; i < set->count; ++i) {
            slot_t *slot = &set->slot[i];
            int64_t after = now - 1 > slot->last_fired ? now - 1 : slot->last_fired;
            slot->next_unix = next_after(&set->event[i], after, &tz);
        }
        s_dirty = false;
        snprintf(s_tz_text, sizeof s_tz_text, "%s", tz.text);
        refresh_face = true;
    }
    s_have_last = true;
    s_last_now = now;
    if (fire_due(set, now, &tz)) refresh_face = true;
    maintain_once(set, now, &tz, job);
    uint32_t owner = audio_mgr_owner();
    s_status.ringing = owner >= AUDIO_OWNER_EVENT && owner == s_ring_id;
    face_event_t items[FACE_EVENTS_MAX];
    int count = 0;
    if (refresh_face) {
        count = event_upcoming(set->event, set->count, &tz, now, items, FACE_EVENTS_MAX);
        s_face_at = now;
    }
    xSemaphoreGive(s_lock);
    if (refresh_face) set_face(items, count);
}

/* ---- once-event rewrites (storage mutex, not s_lock) ---- */

static void note_failure(const char *name, const char *why)
{
    ESP_LOGW(TAG, "cannot rewrite events/%s: %s", name, why);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_status.write_failures++;
    snprintf(s_status.last_write_error, sizeof s_status.last_write_error, "%.40s: %s", name, why);
    xSemaphoreGive(s_lock);
}

static bool write_text(const char *root, const char *relative, const char *text)
{
    int fd = storage_txn_begin(root, relative);
    if (fd < 0) return false;
    size_t n = strlen(text);
    bool ok = write(fd, text, n) == (ssize_t)n && !fsync(fd);
    if (close(fd)) ok = false;
    if (ok && !storage_txn_commit(root)) return true;
    storage_txn_recover(root);
    return false;
}

static void run_job(const job_t *job)
{
    if (!storage_lock(5000)) { note_failure(job->name, "storage busy"); return; }
    const char *volume = storage_active_volume_locked();
    /* Loaded names fit STORAGE_REL_MAX with the prefix; the slack keeps
     * the compiler's length analysis quiet. */
    char relative[STORAGE_REL_MAX + 8], path[STORAGE_PATH_MAX + 8];
    snprintf(relative, sizeof relative, "events/%s", job->name);
    const char *why = NULL;
    bool reload = false;
    if (!volume || strcmp(volume, job->volume)) {
        why = "active volume changed";
    } else {
        snprintf(path, sizeof path, "%s/%s", storage_root(volume), relative);
        bool read_failed;
        size_t n = read_file(path, &read_failed);
        uint32_t hash[5];
        if (n) hash_of(s_file_buf, n, hash);
        cJSON *json = n && n <= STORAGE_JSON_MAX && !memcmp(hash, job->hash, sizeof hash)
                    ? cJSON_ParseWithLength(s_file_buf, n) : NULL;
        if (read_failed) why = "cannot read file";
        else if (!n || n > STORAGE_JSON_MAX) why = "file must be 1 byte to 16 KiB";
        else if (!json) reload = true;   /* replaced since it was loaded: use the new file */
        else {
            cJSON *value = job->kind == JOB_DISARM ? cJSON_CreateFalse() : cJSON_CreateString(job->due);
            const char *key = job->kind == JOB_DISARM ? "armed" : "due";
            if (cJSON_GetObjectItemCaseSensitive(json, key)) cJSON_ReplaceItemInObjectCaseSensitive(json, key, value);
            else cJSON_AddItemToObject(json, key, value);
            char *text = cJSON_Print(json);
            if (text && write_text(storage_root(volume), relative, text)) {
                reload = true;
                if (job->kind == JOB_DUE) ESP_LOGI(TAG, "%s: due %s", job->name, job->due);
                else ESP_LOGI(TAG, "%s: disarmed", job->name);
            } else {
                why = "write failed";
            }
            cJSON_free(text);
        }
        cJSON_Delete(json);
    }
    /* On failure the RAM state stands; reloading would only retry each tick. */
    if (why) note_failure(job->name, why);
    if (reload) events_mgr_reload_locked();
    storage_unlock();
}

/* ---- buttons and task ---- */

static void poll_buttons(void)
{
    _Static_assert(sizeof s_buttons / sizeof s_buttons[0] == BUTTON_GESTURE_COUNT,
                   "update BUTTON_GESTURE_COUNT");
    static button_gesture_t gesture;
    bool down[BUTTON_GESTURE_COUNT];
    for (size_t i = 0; i < BUTTON_GESTURE_COUNT; ++i)
        down[i] = gpio_get_level(s_buttons[i]) == 0;
    button_gesture_event_t event = button_gesture_poll(&gesture, down, esp_timer_get_time() / 1000);
    if (event.short_mask && audio_mgr_owner() != AUDIO_OWNER_NONE) {
        ESP_LOGI(TAG, "button short press: stopping playback");
        audio_mgr_stop();
    }
    if (event.long_mask) {
        rlcd_face_t next = model_face_get(NULL) == RLCD_FACE_CLOCK ? RLCD_FACE_ROUTER : RLCD_FACE_CLOCK;
        ESP_LOGI(TAG, "button long press: face %s", rlcd_face_name(next));
        model_face_set(next);
    }
}

static void events_task(void *arg)
{
    (void)arg;
    time_t evaluated = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        poll_buttons();
        /* sntp_mgr_status() is a tcpip_thread round trip: once per wall
         * second is enough, and catches the second within one tick. */
        time_t now = time(NULL);
        if (now == evaluated) continue;
        evaluated = now;
        job_t job = {0};
        evaluate(&job);
        if (job.kind != JOB_NONE) run_job(&job);
    }
}

bool events_mgr_start(void)
{
    if (!ensure_init()) return false;
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << GPIO_NUM_0) | (1ULL << GPIO_NUM_18),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&io) != ESP_OK) ESP_LOGW(TAG, "button GPIO setup failed");
    if (xTaskCreate(events_task, "events", 6144, NULL, 4, NULL) != pdPASS) return false;
    s_status.started = true;
    return true;
}

int events_mgr_upcoming(face_event_t out[FACE_EVENTS_MAX])
{
    taskENTER_CRITICAL(&s_face_mux);
    int count = s_face_count;
    memcpy(out, s_face, (size_t)count * sizeof out[0]);
    taskEXIT_CRITICAL(&s_face_mux);
    return count;
}

void events_mgr_status(events_mgr_status_t *out)
{
    memset(out, 0, sizeof *out);
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_status;
    if (!out->ringing) out->ringing_title[0] = 0;
    xSemaphoreGive(s_lock);
}

void events_mgr_foreach(void (*visit)(const events_mgr_entry_t *entry, void *context), void *context)
{
    static events_mgr_entry_t entry;   /* guarded by s_lock */
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_live->count; ++i) {
        memset(&entry, 0, sizeof entry);
        snprintf(entry.name, sizeof entry.name, "%s", s_live->slot[i].name);
        entry.valid = true;
        entry.event = s_live->event[i];
        entry.next_unix = s_status.running ? s_live->slot[i].next_unix : -1;
        visit(&entry, context);
    }
    for (int i = 0; i < s_live->bad_count; ++i) {
        memset(&entry, 0, sizeof entry);
        snprintf(entry.name, sizeof entry.name, "%s", s_live->bad[i].name);
        snprintf(entry.error, sizeof entry.error, "%s", s_live->bad[i].error);
        entry.next_unix = -1;
        visit(&entry, context);
    }
    xSemaphoreGive(s_lock);
}
