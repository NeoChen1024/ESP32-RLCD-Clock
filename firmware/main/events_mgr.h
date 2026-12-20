#ifndef RLCD_EVENTS_MGR_H
#define RLCD_EVENTS_MGR_H
#include <stdbool.h>
#include <stdint.h>
#include "event_file.h"

/*
 * Scheduled events (docs/events.md) from the active volume's events/.
 *
 * Reloads run under the storage mutex: boot, uploads, deletes, copies,
 * explicit reloads and volume changes (through config_mgr's reload chain).
 * A scheduler task evaluates the set while the time state is not INVALID,
 * rings the highest-priority due event through audio_mgr, rewrites once
 * events (armed false, due) through the storage journal, and polls the BOOT
 * (GPIO0) and KEY (GPIO18) buttons: a short press stops playback and a long
 * press toggles the face (RAM-only override until reset or reboot).
 */

/* Caller holds the storage mutex. */
void events_mgr_reload_locked(void);
/* Scheduler and button task; call after config_mgr_start(). */
bool events_mgr_start(void);
/* Upcoming-list entries for the face. */
int events_mgr_upcoming(face_event_t out[FACE_EVENTS_MAX]);

typedef struct {
    bool started;
    bool running;               /* time state is not INVALID */
    char volume[8];             /* active volume of the loaded set */
    int loaded, invalid, ignored;
    bool ringing;               /* an event's sound is playing */
    char ringing_title[EVENT_TITLE_MAX + 1];
    char last_fired[EVENT_TITLE_MAX + 1];
    int64_t last_fired_unix;    /* 0: none */
    char last_suppressed[EVENT_TITLE_MAX + 1];
    int64_t last_suppressed_unix;
    uint32_t write_failures;
    char last_write_error[80];
} events_mgr_status_t;
void events_mgr_status(events_mgr_status_t *out);

typedef struct {
    char name[STORAGE_REL_MAX];  /* file name inside events/ */
    bool valid;
    char error[EVENT_ERROR_MAX]; /* invalid files */
    event_t event;               /* valid files; armed is false once fired */
    int64_t next_unix;           /* -1: none, or not running */
} events_mgr_entry_t;
/* Visit valid then invalid files, each in name order, with copies. */
void events_mgr_foreach(void (*visit)(const events_mgr_entry_t *entry, void *context), void *context);
#endif
