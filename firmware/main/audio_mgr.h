#ifndef RLCD_AUDIO_MGR_H
#define RLCD_AUDIO_MGR_H
#include <stdbool.h>
#include <stdint.h>
#include "storage_files.h"

/*
 * WAV/FLAC playback on the ES8311 DAC + speaker PA (I2S0 TX, MCLK 16, BCLK 9,
 * WS 45, DOUT 8, PA enable GPIO 46; control on the shared I2C bus).
 *
 * A reader task takes the storage mutex only around each chunk read and
 * fills a PSRAM stream buffer; a writer task drains it to the codec. The
 * PA is enabled only while a file is open. Storage owners that unmount,
 * format, delete or replace a file must call audio_mgr_release_locked()
 * first so the player never holds a file across that change.
 */

typedef enum { AUDIO_IDLE = 0, AUDIO_PLAYING } audio_state_t;
typedef enum {
    AUDIO_VOLUME_SOURCE_CONFIG = 0,
    AUDIO_VOLUME_SOURCE_CLI,
    AUDIO_VOLUME_SOURCE_PLAYBACK,   /* per-event volume */
} audio_volume_source_t;

typedef struct {
    bool available;             /* codec initialized */
    audio_state_t state;
    int volume;                 /* 0..100, effective */
    audio_volume_source_t volume_source;
    uint32_t owner;             /* AUDIO_OWNER_* of the current playback */
    char volume_name[8];
    char relative[STORAGE_REL_MAX];
    char format[6];             /* "WAV" or "FLAC" */
    uint16_t source_bits;       /* file bit depth; output is 16-bit */
    uint32_t sample_rate;
    uint16_t channels;
    bool loop;                  /* repeating within AUDIO_LOOP_LIMIT_MS */
    uint32_t loops;             /* completed passes while looping */
    uint32_t position_ms;       /* within the current pass */
    uint32_t elapsed_ms;        /* total written to the codec */
    uint32_t duration_ms;       /* one pass */
    uint32_t underruns;         /* writer waited on an empty buffer */
    char last_error[64];
} audio_status_t;

bool audio_mgr_start(void);
/* Looping stops after this much audio. A single play, or a loop of a file
 * longer than the limit (which then plays exactly once), is not cut. */
#define AUDIO_LOOP_LIMIT_MS (10U * 60U * 1000U)

/* Queue playback of a managed sounds/<name>.wav or .flac file (bare name or
 * sounds/ path) from the active storage volume; replaces any current one.
 * Returns false if the request is malformed or the queue is full; open and
 * format errors are reported through last_error. */
bool audio_mgr_play(const char *name, bool loop);
/* Who started the queued or current playback: nobody, the user (CLI, HTTP),
 * or an event ring id (AUDIO_OWNER_EVENT and above, chosen by events_mgr). */
#define AUDIO_OWNER_NONE  0u
#define AUDIO_OWNER_USER  1u
#define AUDIO_OWNER_EVENT 2u
/* audio_mgr_play for a given owner. volume 0..100 applies to this playback
 * only (until a CLI volume change); -1 keeps the normal volume. */
bool audio_mgr_play_as(const char *relative, bool loop, int volume, uint32_t owner);
/* Owner of the newest queued request, else of the current playback. */
uint32_t audio_mgr_owner(void);
void audio_mgr_stop(void);
/* Volume 0..100: 0 mutes, 1..100 map linearly to -40..0 dB before the
 * PA-gain compensation. The config value applies unless a RAM-only CLI
 * override is set; reset returns to the config value. */
#define AUDIO_DEFAULT_VOLUME 80
void audio_mgr_set_config_volume(int volume);
void audio_mgr_set_volume(int volume);
void audio_mgr_reset_volume(void);
void audio_mgr_status(audio_status_t *out);
/* Storage owner holds the mutex. relative NULL releases any file on volume. */
void audio_mgr_release_locked(const char *volume, const char *relative);
#endif
