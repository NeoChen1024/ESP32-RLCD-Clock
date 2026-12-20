#include "config_mgr.h"
#include "leap_mgr.h"
#include "events_mgr.h"
#include "audio_mgr.h"
#include "power_mgr.h"
#include "wifi_secrets.h"
#include "model.h"
#include "router_mgr.h"
#include "sntp_mgr.h"
#include "storage_mgr.h"
#include "esp_log.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "config";
static config_selection_t s_selected;

static bool fail(char err[CONFIG_ERROR_MAX], const char *text)
{
    if (err) snprintf(err, CONFIG_ERROR_MAX, "%s", text);
    return false;
}

bool config_mgr_parse(const char *text, size_t length, config_selection_t *parsed,
                      char err[CONFIG_ERROR_MAX])
{
    if (!storage_json_bounded(text, length)) return fail(err, "expected a JSON object (depth <=16)");
    cJSON *json = cJSON_ParseWithLength(text, length);
    if (!cJSON_IsObject(json)) { cJSON_Delete(json); return fail(err, "expected a JSON object"); }
    memset(parsed, 0, sizeof *parsed);
    const char *problem = NULL;
    int offset = 480;
    cJSON *legacy = cJSON_GetObjectItemCaseSensitive(json, "tz_offset_minutes");
    if (legacy) {
        if (!cJSON_IsNumber(legacy) || legacy->valuedouble < -840 || legacy->valuedouble > 840 ||
            legacy->valuedouble != (int)legacy->valuedouble)
            problem = "tz_offset_minutes: whole minutes east of UTC, -840..840";
        else offset = (int)legacy->valuedouble;
    }
    if (!problem && !tz_rule_fixed(offset, &parsed->tz)) problem = "tz_offset_minutes: unusable offset";
    cJSON *rule = cJSON_GetObjectItemCaseSensitive(json, "tz");
    if (!problem && rule && (!cJSON_IsString(rule) || !rule->valuestring ||
                             !tz_rule_parse(rule->valuestring, &parsed->tz)))
        problem = "tz: expected a POSIX TZ rule such as CST-8 or CET-1CEST,M3.5.0,M10.5.0/3";
    parsed->audio_volume = AUDIO_DEFAULT_VOLUME;
    cJSON *volume = cJSON_GetObjectItemCaseSensitive(json, "audio_volume");
    if (!problem && volume) {
        if (!cJSON_IsNumber(volume) || volume->valuedouble < 0 || volume->valuedouble > 100 ||
            volume->valuedouble != (int)volume->valuedouble)
            problem = "audio_volume: whole number 0..100";
        else parsed->audio_volume = (int)volume->valuedouble;
    }
    parsed->battery_divider = POWER_DIVIDER_DEFAULT;
    cJSON *divider = cJSON_GetObjectItemCaseSensitive(json, "battery_divider");
    if (!problem && divider) {
        if (!cJSON_IsNumber(divider) || divider->valuedouble < POWER_DIVIDER_MIN ||
            divider->valuedouble > POWER_DIVIDER_MAX)
            problem = "battery_divider: number 2.7..3.3";
        else parsed->battery_divider = (float)divider->valuedouble;
    }
    cJSON *server = cJSON_GetObjectItemCaseSensitive(json, "ntp_server");
    if (!problem && server && !cJSON_IsNull(server)) {
        size_t n = cJSON_IsString(server) && server->valuestring ? strlen(server->valuestring) : 0;
        bool ok = n && n < sizeof parsed->ntp_server;
        for (const unsigned char *p = ok ? (const unsigned char *)server->valuestring : NULL; p && *p; ++p)
            if (!((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') ||
                  (*p >= 'a' && *p <= 'z') || *p == '.' || *p == '-')) ok = false;
        if (!ok) problem = "ntp_server: hostname or IPv4 address (letters, digits, . and -), or omitted";
        else memcpy(parsed->ntp_server, server->valuestring, n + 1);
    }
    cJSON *face = cJSON_GetObjectItemCaseSensitive(json, "face");
    if (!problem && face && !cJSON_IsNull(face)) {
        rlcd_face_t value;
        if (!cJSON_IsString(face) || !face->valuestring || !rlcd_face_parse(face->valuestring, &value))
            problem = "face: \"clock\" or \"router\"";
        else parsed->face = value;
    }
    cJSON *dash = cJSON_GetObjectItemCaseSensitive(json, "dashboard_url");
    if (!problem && dash && !cJSON_IsNull(dash)) {
        size_t n = cJSON_IsString(dash) && dash->valuestring ? strlen(dash->valuestring) : 0;
        if (!n || n >= sizeof parsed->dashboard_url || !router_url_valid(dash->valuestring)) {
            problem = "dashboard_url: http://host[:port], or omitted";
        } else {
            if (dash->valuestring[n - 1] == '/') n--;
            memcpy(parsed->dashboard_url, dash->valuestring, n);
            parsed->dashboard_url[n] = 0;
        }
    }
    cJSON_Delete(json);
    return problem ? fail(err, problem) : true;
}

static bool parse_config(const char *path, config_selection_t *parsed, char err[CONFIG_ERROR_MAX])
{
    FILE *f = fopen(path, "rb");
    if (!f) return fail(err, "cannot open file");
    char *buf = malloc(STORAGE_JSON_MAX + 1);
    if (!buf) { fclose(f); return fail(err, "out of memory"); }
    size_t length = fread(buf, 1, STORAGE_JSON_MAX + 1, f);
    bool read_ok = !ferror(f);
    if (fclose(f)) read_ok = false;
    bool ok;
    if (!read_ok) ok = fail(err, "cannot read file");
    else if (length < 2 || length > STORAGE_JSON_MAX) ok = fail(err, "file must be 2 bytes to 16 KiB");
    else ok = config_mgr_parse(buf, length, parsed, err);
    free(buf);
    return ok;
}
bool config_mgr_file_valid(const char *path, char err[CONFIG_ERROR_MAX])
{
    config_selection_t parsed;
    return parse_config(path, &parsed, err);
}
static bool candidate(const char *path, void *context)
{
    config_selection_t *parsed = context;
    return parse_config(path, parsed, NULL);
}
bool config_mgr_reload_locked(void)
{
    /* Only the active volume counts; there is no fallback to the other. */
    const char *volume = storage_active_volume_locked();
    config_selection_t next = {.audio_volume = AUDIO_DEFAULT_VOLUME,
                               .battery_divider = POWER_DIVIDER_DEFAULT};
    tz_rule_fixed(480, &next.tz);
    if (volume) {
        config_selection_t parsed;
        char selected[STORAGE_REL_MAX];
        int result = storage_config_select(storage_root(volume), candidate, &parsed, selected);
        if (result < 0) ESP_LOGW(TAG, "cannot scan %s config directory", volume);
        if (result == 1) {
            next = parsed;
            next.found = true;
            snprintf(next.path, sizeof next.path, "%s", selected);
        }
        snprintf(next.volume, sizeof next.volume, "%s", volume);
    }
    model_tz_set_config(&next.tz);
    model_face_set_config(next.face);
    audio_mgr_set_config_volume(next.audio_volume);
    power_mgr_set_battery_divider(next.battery_divider);
    sntp_mgr_set_config_server(next.ntp_server[0] ? next.ntp_server : NULL);
    router_mgr_set_url(next.dashboard_url[0] ? next.dashboard_url : NULL);
    s_selected = next;
    if (next.found) ESP_LOGI(TAG, "selected %s/%s (TZ %s, NTP %s)",
                            next.volume, next.path, next.tz.text,
                            next.ntp_server[0] ? next.ntp_server : "DHCP/fallback");
    else ESP_LOGI(TAG, "no usable config on %s; default TZ and DHCP/fallback NTP",
                  volume ? volume : "any volume");
    leap_mgr_reload_locked();
    wifi_secrets_reload_locked();
    events_mgr_reload_locked();
    return next.found;
}
int config_mgr_cleanup_locked(const char *volume, bool apply, char kept[STORAGE_REL_MAX],
                              void (*visit)(const char *relative, void *context), void *context)
{
    kept[0] = 0;
    if (!storage_mounted_locked(volume)) return CONFIG_CLEANUP_UNMOUNTED;
    config_selection_t parsed;
    int selected = storage_config_select(storage_root(volume), candidate, &parsed, kept);
    if (selected < 0) return -1;
    if (!selected) return CONFIG_CLEANUP_NO_VALID;
    int removed = storage_config_cleanup(storage_root(volume), kept, apply, visit, context);
    if (apply && removed != 0) {
        if (removed < 0) ESP_LOGW(TAG, "cleanup %s failed; some older versions may remain", volume);
        else ESP_LOGI(TAG, "cleanup %s: kept %s, removed %d older version%s", volume, kept,
                      removed, removed == 1 ? "" : "s");
        config_mgr_reload_locked();
    }
    return removed;
}
void config_mgr_current_locked(config_selection_t *out) { *out = s_selected; }
bool config_mgr_reload(void)
{
    if (!storage_lock(5000)) return false;
    bool loaded = config_mgr_reload_locked();
    storage_unlock();
    return loaded;
}
void config_mgr_start(void)
{
    config_mgr_reload();
}
