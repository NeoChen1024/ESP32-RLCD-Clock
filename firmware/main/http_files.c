#include "http_files.h"
#include "http_events.h"
#include "http_config.h"
#include "storage_mgr.h"
#include "storage_files.h"
#include "config_mgr.h"
#include "event_file.h"
#include "events_mgr.h"
#include "leap_mgr.h"
#include "model.h"
#include "wifi_secrets.h"
#include "audio_mgr.h"
#include "cJSON.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static QueueHandle_t s_requests;
static SemaphoreHandle_t s_slots;
static TaskHandle_t s_worker;
extern const unsigned char files_html_start[] asm("_binary_files_html_start");
extern const unsigned char files_html_end[] asm("_binary_files_html_end");

esp_err_t http_files_send_page(httpd_req_t *req, const unsigned char *start,
                               const unsigned char *end, const char *content_type)
{
    httpd_resp_set_type(req, content_type);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)start, end - start - 1);
}
esp_err_t http_files_json(httpd_req_t *req, cJSON *json, const char *status)
{
    char *text = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if (!text) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    esp_err_t err = httpd_resp_sendstr(req, text);
    free(text);
    return err;
}
esp_err_t http_files_error(httpd_req_t *req, const char *status, const char *message)
{
    cJSON *j = cJSON_CreateObject();
    if (j) cJSON_AddStringToObject(j, "error", message);
    http_files_json(req, j, status);
    return ESP_FAIL; /* close this session, including any unread request body */
}
static esp_err_t success(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t volumes(httpd_req_t *req)
{
    cJSON *j = cJSON_CreateObject(), *array = cJSON_AddArrayToObject(j, "volumes");
    const char *names[] = {"flash", "sd"};
    const char *active = storage_active_volume_locked();
    for (unsigned i = 0; i < 2; ++i) {
        cJSON *v = cJSON_CreateObject();
        cJSON_AddStringToObject(v, "name", names[i]);
        cJSON_AddStringToObject(v, "mount", storage_root(names[i]));
        cJSON_AddBoolToObject(v, "mounted", storage_mounted_locked(names[i]));
        cJSON_AddBoolToObject(v, "active", active && !strcmp(active, names[i]));
        uint64_t total, available;
        if (storage_space_locked(names[i], &total, &available)) {
            cJSON_AddNumberToObject(v, "total_bytes", (double)total);
            cJSON_AddNumberToObject(v, "free_bytes", (double)available);
        }
        cJSON_AddItemToArray(array, v);
    }
    return http_files_json(req, j, "200 OK");
}
static esp_err_t active_config(httpd_req_t *req)
{
    config_selection_t active;
    config_mgr_current_locked(&active);
    cJSON *j = cJSON_CreateObject();
    if (active.volume[0]) cJSON_AddStringToObject(j, "active_volume", active.volume);
    else cJSON_AddNullToObject(j, "active_volume");
    cJSON_AddBoolToObject(j, "found", active.found);
    if (active.found) {
        cJSON_AddStringToObject(j, "volume", active.volume);
        cJSON_AddStringToObject(j, "path", active.path);
    }
    cJSON_AddStringToObject(j, "tz", active.tz.text);
    cJSON_AddStringToObject(j, "ntp_server", active.ntp_server);
    cJSON_AddNumberToObject(j, "audio_volume", active.audio_volume);
    cJSON_AddNumberToObject(j, "battery_divider", active.battery_divider);
    wifi_secrets_info_t secrets;
    wifi_secrets_current_locked(&secrets);
    cJSON *wifi = cJSON_AddObjectToObject(j, "wifi_secrets");
    if (wifi) {
        if (secrets.found) cJSON_AddStringToObject(wifi, "volume", secrets.volume);
        else cJSON_AddNullToObject(wifi, "volume");
        cJSON_AddNumberToObject(wifi, "networks", secrets.count);
    }
    model_leap_info_t leap;
    model_leap_info(&leap);
    cJSON *table = cJSON_AddObjectToObject(j, "leap");
    if (table) {
        cJSON_AddStringToObject(table, "volume", leap.loaded ? leap.volume : "builtin");
        if (leap.loaded) cJSON_AddNumberToObject(table, "expires_unix", (double)leap.expires_unix_s);
    }
    return http_files_json(req, j, "200 OK");
}
typedef struct { char *name; double size; } list_entry_t;
static int name_compare(const void *a, const void *b)
{
    return strcmp(((const list_entry_t *)a)->name, ((const list_entry_t *)b)->name);
}
static void add_entry(cJSON *entries, const char *name, bool dir, double size)
{
    cJSON *entry = cJSON_CreateObject();
    cJSON_AddStringToObject(entry, "name", name);
    cJSON_AddStringToObject(entry, "type", dir ? "directory" : "file");
    cJSON_AddNumberToObject(entry, "size", size);
    cJSON_AddItemToArray(entries, entry);
}
static esp_err_t listing(httpd_req_t *req, const char *volume, const char *root, const char *relative)
{
    cJSON *j = cJSON_CreateObject(), *entries = cJSON_AddArrayToObject(j, "entries");
    cJSON_AddStringToObject(j, "volume", volume);
    cJSON_AddStringToObject(j, "path", relative);
    char path[STORAGE_PATH_MAX];
    if (!*relative) {
        add_entry(entries, "config", true, 0);
        add_entry(entries, "events", true, 0);
        add_entry(entries, "sounds", true, 0);
        add_entry(entries, "time", true, 0);
        add_entry(entries, "secrets", true, 0);
    } else {
        snprintf(path, sizeof path, "%s/%.*s", root, (int)strlen(relative) - 1, relative);
        DIR *dir = opendir(path);
        if (!dir && errno != ENOENT) { cJSON_Delete(j); return http_files_error(req, "500 Internal Server Error", "cannot list directory"); }
        if (dir) {
            struct dirent *ent;
            unsigned count = 0;
            bool truncated = false;
            bool oom = false;
            list_entry_t *items = calloc(256, sizeof *items);
            if (!items) { closedir(dir); cJSON_Delete(j); return http_files_error(req, "500 Internal Server Error", "out of memory"); }
            while ((ent = readdir(dir))) {
                char rel[STORAGE_REL_MAX];
                int n = snprintf(rel, sizeof rel, "%s%s", relative, ent->d_name);
                if (n < 0 || (size_t)n >= sizeof rel || !storage_file_allowed(rel)) continue;
                snprintf(path, sizeof path, "%s/%s", root, rel);
                struct stat st;
                if (stat(path, &st) || !S_ISREG(st.st_mode)) continue;
                if (count < 256) {
                    char *copy = strdup(ent->d_name);
                    if (!copy) { oom = true; break; }
                    items[count++] = (list_entry_t){ copy, (double)st.st_size };
                } else {
                    truncated = true;
                    unsigned min = 0;
                    for (unsigned i = 1; i < count; ++i) if (strcmp(items[i].name, items[min].name) < 0) min = i;
                    if (strcmp(ent->d_name, items[min].name) > 0) {
                        char *copy = strdup(ent->d_name);
                        if (!copy) { oom = true; break; }
                        free(items[min].name);
                        items[min] = (list_entry_t){ copy, (double)st.st_size };
                    }
                }
            }
            closedir(dir);
            if (oom) {
                for (unsigned i = 0; i < count; ++i) free(items[i].name);
                free(items); cJSON_Delete(j);
                return http_files_error(req, "500 Internal Server Error", "out of memory");
            }
            qsort(items, count, sizeof *items, name_compare);
            for (unsigned i = 0; i < count; ++i) {
                add_entry(entries, items[i].name, false, items[i].size);
                free(items[i].name);
            }
            free(items);
            cJSON_AddBoolToObject(j, "truncated", truncated);
        }
    }
    return http_files_json(req, j, "200 OK");
}
/* Briefly release the storage mutex between transfer chunks so the audio
 * reader (higher priority) can refill its buffer. Returns false if a mount,
 * unmount or format happened meanwhile; open files must then be abandoned. */
static bool yield_storage(void)
{
    uint32_t generation = storage_generation_locked();
    storage_unlock();
    while (!storage_lock(1000)) {}
    return storage_generation_locked() == generation;
}
/* 120 s plus one second per 128 KiB, so a 64 MiB WAV gets about 10 min. */
static int64_t transfer_budget_us(uint64_t bytes)
{
    return (120LL + (int64_t)(bytes / (128 * 1024))) * 1000000;
}
static esp_err_t download(httpd_req_t *req, const char *path, const char *relative)
{
    FILE *f = fopen(path, "rb");
    if (!f) return http_files_error(req, errno == ENOENT ? "404 Not Found" : "500 Internal Server Error", "file unavailable");
    struct stat st;
    if (fstat(fileno(f), &st) || !S_ISREG(st.st_mode)) { fclose(f); return http_files_error(req, "404 Not Found", "not a regular file"); }
    char disposition[STORAGE_REL_MAX + 40];
    const char *name = strrchr(relative, '/'); name = name ? name + 1 : relative;
    snprintf(disposition, sizeof disposition, "attachment; filename=\"%s\"", name);
    httpd_resp_set_hdr(req, "Content-Disposition", disposition);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    size_t rel_len = strlen(relative);
    httpd_resp_set_type(req, !strncmp(relative, "sounds/", 7)
                             ? (rel_len > 5 && !strcmp(relative + rel_len - 5, ".flac") ? "audio/flac" : "audio/wav")
                         : !strncmp(relative, "time/", 5) ? "text/plain; charset=us-ascii" : "application/json");
    char buffer[4096];
    esp_err_t result = ESP_OK;
    size_t n;
    int64_t deadline = esp_timer_get_time() + transfer_budget_us((uint64_t)st.st_size);
    while ((n = fread(buffer, 1, sizeof buffer, f))) {
        if (esp_timer_get_time() >= deadline || httpd_resp_send_chunk(req, buffer, n) != ESP_OK) { result = ESP_FAIL; break; }
        if (!yield_storage()) { result = ESP_FAIL; break; }
    }
    if (ferror(f)) result = ESP_FAIL;
    if (fclose(f)) result = ESP_FAIL;
    if (result == ESP_OK) result = httpd_resp_send_chunk(req, NULL, 0);
    return result;
}
static void reload_for_relative_locked(const char *relative)
{
    if (!strncmp(relative, "config/", 7)) config_mgr_reload_locked();
    if (!strncmp(relative, "time/", 5)) leap_mgr_reload_locked();
    if (!strncmp(relative, "secrets/", 8)) wifi_secrets_reload_locked();
    if (!strncmp(relative, "events/", 7)) events_mgr_reload_locked();
}
/* Shared tail of upload and copy: the staged file is closed and fsynced
 * (ok) or failed with fail_status/fail_text. Validate, release a playing
 * file, commit through the journal and reload what changed. */
static esp_err_t commit_staged(httpd_req_t *req, const char *volume, const char *root,
                               const char *relative, bool ok, const char *fail_status,
                               const char *fail_text)
{
    char staged[STORAGE_PATH_MAX];
    snprintf(staged, sizeof staged, "%s/.rlcd-txn/upload", root);
    if (ok && !strncmp(relative, "config/", 7)) {
        static char reason[CONFIG_ERROR_MAX + 16];   /* the storage lock is held */
        char err[CONFIG_ERROR_MAX];
        if (!config_mgr_file_valid(staged, err)) {
            ok = false; fail_status = "422 Unprocessable Content";
            snprintf(reason, sizeof reason, "invalid config: %s", err);
            fail_text = reason;
        }
    }
    if (ok && !strncmp(relative, "secrets/", 8) && !wifi_secrets_file_valid(staged)) {
        ok = false; fail_status = "422 Unprocessable Content";
        fail_text = "invalid wifi.json: networks must list up to 8 unique SSIDs (1-32 bytes); "
                    "password omitted, 8-63 printable ASCII or 64 hex digits";
    }
    if (ok && !strncmp(relative, "events/", 7)) {
        static event_t event;            /* the storage lock is held */
        static char reason[EVENT_ERROR_MAX + 16];
        char err[EVENT_ERROR_MAX];
        if (!event_file_load(staged, &event, err)) {
            ok = false; fail_status = "422 Unprocessable Content";
            snprintf(reason, sizeof reason, "invalid event: %s", err);
            fail_text = reason;
        }
    }
    if (ok) audio_mgr_release_locked(volume, relative);   /* never replace a file being played */
    if (ok && storage_txn_commit(root)) {
        ok = false;
        if (errno == EINVAL) {
            fail_status = "422 Unprocessable Content";
            fail_text = !strncmp(relative, "time/", 5)
                ? "expected leap-seconds.list with #$, #@ and a matching #h SHA-1 line"
                : !strncmp(relative, "sounds/", 7)
                ? "expected a decodable WAV (16-bit PCM) or FLAC, mono/stereo, 8-48 kHz"
                : "expected a JSON object (depth <=16)";
        }
        else fail_text = "file replacement failed";
    }
    if (!ok) {
        if (storage_txn_recover(root)) fail_text = "transaction recovery required; data preserved for inspection";
        return http_files_error(req, fail_status, fail_text);
    }
    reload_for_relative_locked(relative);
    return success(req);
}

/* Checks shared by upload and copy before anything is staged. */
static esp_err_t check_destination(httpd_req_t *req, const char *volume, const char *root,
                                   const char *relative, uint64_t bytes)
{
    if (!bytes || bytes > storage_file_limit(relative))
        return http_files_error(req, "413 Content Too Large", "JSON and leap table limit 16 KiB; WAV/FLAC limit 64 MiB; empty files rejected");
    uint64_t total, available;
    if (!storage_space_locked(volume, &total, &available)) return http_files_error(req, "503 Service Unavailable", "cannot query storage");
    if (available < bytes + 65536ULL) return http_files_error(req, "507 Insufficient Storage", "need room for complete temporary upload and metadata");
    if (!strncmp(relative, "config/", 7)) {
        char destination[STORAGE_PATH_MAX];
        snprintf(destination, sizeof destination, "%s/%s", root, relative);
        struct stat existing;
        if (!stat(destination, &existing)) return http_files_error(req, "409 Conflict", "config versions cannot be overwritten");
        if (errno != ENOENT) return http_files_error(req, "500 Internal Server Error", "cannot check config version");
    }
    return ESP_OK;
}

static esp_err_t upload(httpd_req_t *req, const char *volume, const char *root, const char *relative)
{
    if (httpd_req_get_hdr_value_len(req, "Transfer-Encoding")) return http_files_error(req, "400 Bad Request", "use a Content-Length upload");
    esp_err_t checked = check_destination(req, volume, root, relative, req->content_len);
    if (checked != ESP_OK) return checked;
    int fd = storage_txn_begin(root, relative);
    if (fd < 0) return http_files_error(req, "500 Internal Server Error", "cannot begin upload transaction");
    char buffer[4096];
    size_t remaining = req->content_len;
    bool ok = true;
    const char *fail_status = "500 Internal Server Error", *fail_text = "write failed";
    int64_t deadline = esp_timer_get_time() + transfer_budget_us(req->content_len);
    while (remaining && ok) {
        if (esp_timer_get_time() >= deadline) { ok = false; fail_status = "408 Request Timeout"; fail_text = "upload deadline exceeded"; break; }
        int n = httpd_req_recv(req, buffer, remaining < sizeof buffer ? remaining : sizeof buffer);
        if (n <= 0) { ok = false; fail_status = "408 Request Timeout"; fail_text = "upload interrupted"; break; }
        ok = write(fd, buffer, n) == n;
        remaining -= n;
        if (ok && !yield_storage()) {
            /* The volume changed under us: the staged upload is gone or stale. */
            close(fd);
            return http_files_error(req, "503 Service Unavailable", "storage changed during upload; retry");
        }
    }
    if (ok) ok = fsync(fd) == 0;
    if (close(fd)) ok = false;
    return commit_staged(req, volume, root, relative, ok, fail_status, fail_text);
}

/* POST /fs/copy {"from": "sd"|"flash", "to": "flash"|"sd", "path": "<managed file>"}:
 * copy one managed file to the other volume with the same validation and
 * replacement rules as an upload (config versions are never overwritten). */
static esp_err_t copy(httpd_req_t *req)
{
    char body[256];
    if (!req->content_len || req->content_len >= sizeof body) return http_files_error(req, "400 Bad Request", "expected a small JSON body");
    size_t got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n <= 0) return http_files_error(req, "408 Request Timeout", "request body interrupted");
        got += (size_t)n;
    }
    cJSON *json = cJSON_ParseWithLength(body, got);
    cJSON *from = cJSON_IsObject(json) ? cJSON_GetObjectItemCaseSensitive(json, "from") : NULL;
    cJSON *to = cJSON_IsObject(json) ? cJSON_GetObjectItemCaseSensitive(json, "to") : NULL;
    cJSON *path = cJSON_IsObject(json) ? cJSON_GetObjectItemCaseSensitive(json, "path") : NULL;
    char src[8] = "", dst[8] = "", relative[STORAGE_REL_MAX] = "";
    if (cJSON_IsString(from) && cJSON_IsString(to) && cJSON_IsString(path) &&
        strlen(from->valuestring) < sizeof src && strlen(to->valuestring) < sizeof dst &&
        strlen(path->valuestring) < sizeof relative) {
        strcpy(src, from->valuestring); strcpy(dst, to->valuestring); strcpy(relative, path->valuestring);
    }
    cJSON_Delete(json);
    if ((strcmp(src, "sd") && strcmp(src, "flash")) || (strcmp(dst, "sd") && strcmp(dst, "flash")) ||
        !strcmp(src, dst) || !storage_file_allowed(relative))
        return http_files_error(req, "400 Bad Request", "need from/to as sd|flash (different) and a managed file path");
    if (!storage_mounted_locked(src) || !storage_mounted_locked(dst)) return http_files_error(req, "503 Service Unavailable", "both volumes must be mounted");
    const char *src_root = storage_root(src), *dst_root = storage_root(dst);
    char source[STORAGE_PATH_MAX];
    snprintf(source, sizeof source, "%s/%s", src_root, relative);
    FILE *in = fopen(source, "rb");
    struct stat st;
    if (!in || fstat(fileno(in), &st) || !S_ISREG(st.st_mode)) {
        if (in) fclose(in);
        return http_files_error(req, "404 Not Found", "source file unavailable");
    }
    esp_err_t checked = check_destination(req, dst, dst_root, relative, (uint64_t)st.st_size);
    if (checked != ESP_OK) { fclose(in); return checked; }
    int fd = storage_txn_begin(dst_root, relative);
    if (fd < 0) { fclose(in); return http_files_error(req, "500 Internal Server Error", "cannot begin copy transaction"); }
    char buffer[4096];
    size_t n;
    bool ok = true;
    int64_t deadline = esp_timer_get_time() + transfer_budget_us((uint64_t)st.st_size);
    while (ok && (n = fread(buffer, 1, sizeof buffer, in)) > 0) {
        ok = write(fd, buffer, n) == (ssize_t)n && esp_timer_get_time() < deadline;
        if (ok && !yield_storage()) {
            close(fd); fclose(in);
            return http_files_error(req, "503 Service Unavailable", "storage changed during copy; retry");
        }
    }
    if (ferror(in)) ok = false;
    if (fclose(in)) ok = false;
    if (ok) ok = fsync(fd) == 0;
    if (close(fd)) ok = false;
    return commit_staged(req, dst, dst_root, relative, ok, "500 Internal Server Error", "copy failed");
}
static void cleanup_visit(const char *relative, void *context)
{
    cJSON_AddItemToArray(context, cJSON_CreateString(relative));
}
/* GET previews and POST applies config cleanup for one volume. */
static esp_err_t cleanup(httpd_req_t *req, const char *volume)
{
    if (req->method == HTTP_POST && req->content_len) return http_files_error(req, "400 Bad Request", "cleanup takes no body");
    cJSON *j = cJSON_CreateObject(), *list = cJSON_CreateArray();
    if (!j || !list) { cJSON_Delete(j); cJSON_Delete(list); return http_files_error(req, "500 Internal Server Error", "out of memory"); }
    bool apply = req->method == HTTP_POST;
    char kept[STORAGE_REL_MAX];
    int result = config_mgr_cleanup_locked(volume, apply, kept, cleanup_visit, list);
    if (result == CONFIG_CLEANUP_UNMOUNTED) { cJSON_Delete(j); cJSON_Delete(list); return http_files_error(req, "503 Service Unavailable", "volume is not mounted"); }
    if (result == -1 && !apply) { cJSON_Delete(j); cJSON_Delete(list); return http_files_error(req, "500 Internal Server Error", "cannot scan config directory"); }
    cJSON_AddStringToObject(j, "volume", volume);
    if (kept[0]) cJSON_AddStringToObject(j, "kept", kept);
    else cJSON_AddNullToObject(j, "kept");
    cJSON_AddItemToObject(j, apply ? "removed" : "remove", list);
    cJSON_AddBoolToObject(j, "applied", apply);
    if (result == CONFIG_CLEANUP_NO_VALID)
        cJSON_AddStringToObject(j, "note", "No valid config version on this volume; nothing to remove.");
    if (result == -1) {
        cJSON_AddStringToObject(j, "error", "Delete stopped by a filesystem error; remaining older versions were kept.");
        return http_files_json(req, j, "500 Internal Server Error");
    }
    return http_files_json(req, j, "200 OK");
}
static esp_err_t perform(httpd_req_t *req)
{
    if (!strncmp(req->uri, "/events/", 8)) return http_events_perform_locked(req);
    if (!strncmp(req->uri, "/config/", 8)) return http_config_perform_locked(req);
    if (!strcmp(req->uri, "/fs/") && req->method == HTTP_GET) return volumes(req);
    if (!strcmp(req->uri, "/fs/active") && req->method == HTTP_GET) return active_config(req);
    if (!strcmp(req->uri, "/fs/sd/cleanup") || !strcmp(req->uri, "/fs/flash/cleanup")) {
        const char *volume = req->uri[4] == 's' ? "sd" : "flash";
        if (req->method != HTTP_GET && req->method != HTTP_POST) return http_files_error(req, "405 Method Not Allowed", "use GET to preview or POST to clean up");
        return cleanup(req, volume);
    }
    if (!strcmp(req->uri, "/fs/copy")) {
        if (req->method != HTTP_POST) return http_files_error(req, "405 Method Not Allowed", "use POST to copy");
        return copy(req);
    }
    if (req->method == HTTP_POST) return http_files_error(req, "405 Method Not Allowed", "POST is only used for cleanup and copy");
    char volume[8], relative[STORAGE_REL_MAX];
    if (!storage_parse_uri(req->uri, volume, relative)) return http_files_error(req, "400 Bad Request", "invalid managed file path");
    if (!storage_mounted_locked(volume)) return http_files_error(req, "503 Service Unavailable", "volume is not mounted");
    const char *root = storage_root(volume);
    if (storage_txn_recover(root)) return http_files_error(req, "500 Internal Server Error", "transaction recovery required");
    if (storage_directory_allowed(relative)) {
        if (req->method != HTTP_GET) return http_files_error(req, "405 Method Not Allowed", "directories are read-only");
        return listing(req, volume, root, relative);
    }
    char path[STORAGE_PATH_MAX]; snprintf(path, sizeof path, "%s/%s", root, relative);
    if (req->method == HTTP_GET) {
        /* Secrets are write-only over HTTP: upload or delete, never read. */
        if (!strncmp(relative, "secrets/", 8)) return http_files_error(req, "403 Forbidden", "secrets are write-only");
        return download(req, path, relative);
    }
    if (req->method == HTTP_PUT) return upload(req, volume, root, relative);
    if (req->method == HTTP_DELETE) {
        audio_mgr_release_locked(volume, relative);
        if (unlink(path)) return http_files_error(req, errno == ENOENT ? "404 Not Found" : "500 Internal Server Error", "delete failed");
        reload_for_relative_locked(relative);
        return success(req);
    }
    return http_files_error(req, "405 Method Not Allowed", "unsupported method");
}
static void file_worker(void *arg)
{
    (void)arg;
    httpd_req_t *req;
    for (;;) {
        (void)xQueueReceive(s_requests, &req, portMAX_DELAY);
        esp_err_t result;
        if (!storage_lock(1000)) result = http_files_error(req, "503 Service Unavailable", "storage busy");
        else { result = perform(req); storage_unlock(); }
        int fd = httpd_req_to_sockfd(req);
        httpd_handle_t server = req->handle;
        httpd_req_async_handler_complete(req);
        if (result != ESP_OK) httpd_sess_trigger_close(server, fd);
        xSemaphoreGive(s_slots);
    }
}
static esp_err_t enqueue(httpd_req_t *req)
{
    if (xSemaphoreTake(s_slots, 0) != pdTRUE) return http_files_error(req, "503 Service Unavailable", "file transfer queue full");
    httpd_req_t *copy;
    if (httpd_req_async_handler_begin(req, &copy) != ESP_OK) {
        xSemaphoreGive(s_slots);
        return http_files_error(req, "503 Service Unavailable", "cannot allocate request");
    }
    if (xQueueSend(s_requests, &copy, 0) != pdTRUE) {
        http_files_error(copy, "503 Service Unavailable", "file transfer queue full");
        httpd_req_async_handler_complete(copy);
        xSemaphoreGive(s_slots);
        return ESP_FAIL;
    }
    return ESP_OK;
}
static esp_err_t page(httpd_req_t *req)
{
    return http_files_send_page(req, files_html_start, files_html_end, "text/html; charset=utf-8");
}
bool http_files_register(httpd_handle_t server)
{
    s_requests = xQueueCreate(2, sizeof(httpd_req_t *));
    s_slots = xSemaphoreCreateCounting(2, 2);
    if (!s_requests || !s_slots) goto fail;
    if (xTaskCreate(file_worker, "http_files", 12288, NULL, 4, &s_worker) != pdPASS) goto fail;
    const httpd_uri_t routes[] = {
        { .uri = "/files", .method = HTTP_GET, .handler = page },
        { .uri = "/fs/*", .method = HTTP_GET, .handler = enqueue },
        { .uri = "/fs/*", .method = HTTP_PUT, .handler = enqueue },
        { .uri = "/fs/*", .method = HTTP_DELETE, .handler = enqueue },
        { .uri = "/fs/*", .method = HTTP_POST, .handler = enqueue },
        { .uri = "/events", .method = HTTP_GET, .handler = http_events_page },
        { .uri = "/events/*", .method = HTTP_GET, .handler = enqueue },
        { .uri = "/events/*", .method = HTTP_POST, .handler = enqueue },
        { .uri = "/config", .method = HTTP_GET, .handler = http_config_page },
        { .uri = "/config/*", .method = HTTP_POST, .handler = enqueue },
    };
    for (unsigned i = 0; i < sizeof routes / sizeof routes[0]; ++i)
        if (httpd_register_uri_handler(server, &routes[i]) != ESP_OK) goto fail;
    return true;
fail:
    if (s_worker) vTaskDelete(s_worker);
    if (s_requests) vQueueDelete(s_requests);
    if (s_slots) vSemaphoreDelete(s_slots);
    return false;
}
