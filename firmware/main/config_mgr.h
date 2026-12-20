#ifndef RLCD_CONFIG_MGR_H
#define RLCD_CONFIG_MGR_H
#include <stdbool.h>
#include <stddef.h>
#include "face.h"
#include "router_model.h"
#include "storage_files.h"
#include "tz_rule.h"

typedef struct {
    bool found;          /* a valid version exists on the active volume */
    char volume[8];      /* active volume ("" when none is mounted) */
    char path[STORAGE_REL_MAX];
    tz_rule_t tz;   /* "tz" POSIX rule, else legacy tz_offset_minutes, else UTC+8 */
    char ntp_server[64];
    int audio_volume;   /* 0..100, AUDIO_DEFAULT_VOLUME when absent */
    float battery_divider;  /* POWER_DIVIDER_MIN..MAX, POWER_DIVIDER_DEFAULT when absent */
    rlcd_face_t face;   /* RLCD_FACE_CLOCK when absent */
    char dashboard_url[ROUTER_URL_MAX]; /* "" when streaming is disabled */
} config_selection_t;

/* Semantic validation of supported fields in a JSON config object.
 * Unknown fields are retained for future config schemas. When both "tz" and
 * the legacy "tz_offset_minutes" are present, both must be valid and "tz"
 * applies. */
#define CONFIG_ERROR_MAX 112
/* err (may be NULL) names the first problem field. */
bool config_mgr_file_valid(const char *path, char err[CONFIG_ERROR_MAX]);
bool config_mgr_parse(const char *text, size_t length, config_selection_t *parsed,
                      char err[CONFIG_ERROR_MAX]);
/* Boot or explicit reload; these functions acquire the storage mutex.
 * A reload also reselects the leap-seconds.list table (leap_mgr.h), the
 * known Wi-Fi networks (wifi_secrets.h) and the events (events_mgr.h), so
 * volume mount changes refresh all of them. */
void config_mgr_start(void);
bool config_mgr_reload(void);
/* Storage owner must already hold the shared mutex. */
bool config_mgr_reload_locked(void);
void config_mgr_current_locked(config_selection_t *out);

/* Remove config versions older than the one this volume would select on
 * its own; newer (invalid) versions and other volumes are untouched. With
 * apply false, only lists them. kept receives the retained version. */
#define CONFIG_CLEANUP_UNMOUNTED  (-2)
#define CONFIG_CLEANUP_NO_VALID   (-3)
int config_mgr_cleanup_locked(const char *volume, bool apply, char kept[STORAGE_REL_MAX],
                              void (*visit)(const char *relative, void *context), void *context);
#endif
