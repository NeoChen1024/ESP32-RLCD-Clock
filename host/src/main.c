#define _DEFAULT_SOURCE
#include "sdl3_backend.h"
#include "event_file.h"
#include "face.h"
#include "leap_table.h"
#include "router_model.h"
#include "router_client.h"
#include "time_model.h"
#include "render_faces.h"
#include "render_router.h"
#include "u8g2.h"

#include <SDL3/SDL.h>
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FRAME_HZ 15
#define FRAME_MS (1000 / FRAME_HZ)   /* ~66 ms */

typedef struct {
    sync_state_t sync;
    bool wifi_lost;
    bool low_battery;
    rlcd_face_t face;
} sim_controls_t;

static void usage(FILE *out, const char *program)
{
    fprintf(out,
            "Usage: %s [--scale N] [--pbm PATH] [--bmp PATH] [--png PATH]\n"
            "          [--events DIR] [--tz RULE] [--at YYYY-MM-DDTHH:MM:SS]\n"
            "          [--leap FILE] [--low-battery VOLTS]\n"
            "          [--face clock|router] [--router-json FILE]\n"
            "          [--router-url URL] [--router-wait SECONDS]\n"
            "       %s --help\n"
            "--events reads <name>.json event files from DIR into the upcoming list.\n"
            "--tz sets a POSIX TZ rule instead of the system zone; --at starts the\n"
            "clock at that local time. --leap uses a leap-seconds.list for TAI-UTC.\n"
            "--low-battery shows the low-battery screen with that voltage.\n"
            "--face router shows the RouterDebian face; --router-json loads one\n"
            "snapshot, or an SSE/JSON-lines capture to build the WAN history.\n"
            "--router-url streams /events live from a RouterDebian dashboard; in\n"
            "headless mode --router-wait SECONDS collects that much history first.\n",
            program, program);
}

/* Simulated platform state layered over the host clock. */
typedef struct {
    bool have_tz;
    tz_rule_t tz;
    int64_t clock_offset_ms;
    const char *events_dir;
    bool have_leap;
    leap_table_t leap;
    int event_count;
    event_t events[EVENTS_MAX];
    router_view_t router;
} sim_world_t;

static int compare_names(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Load DIR/<name>.json in name order, like the firmware; report invalid files. */
static void load_events(sim_world_t *w)
{
    w->event_count = 0;
    DIR *dir = opendir(w->events_dir);
    if (!dir) { fprintf(stderr, "events: cannot open %s\n", w->events_dir); return; }
    char *names[256];
    int n = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) && n < 256) {
        char relative[STORAGE_REL_MAX];
        int len = snprintf(relative, sizeof relative, "events/%s", entry->d_name);
        if (len < 0 || (size_t)len >= sizeof relative || !storage_file_allowed(relative)) continue;
        names[n++] = strdup(entry->d_name);
    }
    closedir(dir);
    qsort(names, (size_t)n, sizeof names[0], compare_names);
    for (int i = 0; i < n; ++i) {
        char path[1024], err[EVENT_ERROR_MAX];
        snprintf(path, sizeof path, "%s/%s", w->events_dir, names[i]);
        if (w->event_count == EVENTS_MAX) fprintf(stderr, "events: %s ignored (limit %d)\n", names[i], EVENTS_MAX);
        else if (event_file_load(path, &w->events[w->event_count], err)) ++w->event_count;
        else fprintf(stderr, "events: %s: %s\n", names[i], err);
        free(names[i]);
    }
    fprintf(stderr, "events: %d loaded from %s\n", w->event_count, w->events_dir);
}

static void apply_router_snapshot(router_view_t *view, const router_snapshot_t *snap)
{
    view->snapshot = *snap;
    view->link.connected = true;
    if (snap->has_wan && snap->wan_rated)
        router_history_push(&view->history, snap->wan_rx_bps, snap->wan_tx_bps);
}

/* --router-json: one JSON snapshot, or SSE data: lines / JSON lines. */
static bool load_router_data(const char *path, router_view_t *view)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return false; }
    router_snapshot_init(&view->snapshot);
    router_history_clear(&view->history);
    memset(&view->link, 0, sizeof view->link);
    view->link.configured = true;
    snprintf(view->link.url, sizeof view->link.url, "%s", "http://192.0.2.1:8180");
    if (fseek(f, 0, SEEK_END) || ftell(f) < 0) { fclose(f); return false; }
    long size = ftell(f);
    rewind(f);
    char *data = malloc((size_t)size + 1);
    if (!data || fread(data, 1, (size_t)size, f) != (size_t)size) {
        free(data);
        fclose(f);
        return false;
    }
    fclose(f);
    data[size] = 0;
    int loaded = 0;
    router_snapshot_t snap;
    if (router_snapshot_parse(data, (size_t)size, &snap)) {
        apply_router_snapshot(view, &snap);
        loaded = 1;
    } else {
        char *line = data;
        while (line <= data + size) {
            char *nl = strchr(line, '\n');
            size_t len = nl ? (size_t)(nl - line) : strlen(line);
            while (len && line[len - 1] == '\r') line[--len] = 0;
            const char *p = line;
            line[len] = 0;
            if (!strncmp(p, "data:", 5)) {
                p += 5;
                if (*p == ' ') p++;
            } else if (*p == ':' || !*p) {
                p = "";
            }
            if (*p && router_snapshot_parse(p, strlen(p), &snap)) {
                apply_router_snapshot(view, &snap);
                loaded++;
            }
            if (!nl) break;
            line = nl + 1;
        }
    }
    free(data);
    if (!loaded) {
        fprintf(stderr, "router-json: no valid RouterDebian snapshot in %s\n", path);
        view->link.configured = false;
        return false;
    }
    return true;
}

static void apply_world(clock_model_t *m, const sim_world_t *w)
{
    m->unix_ms += w->clock_offset_ms;
    int64_t unix_s = m->unix_ms / 1000;
    tz_rule_t fixed;
    const tz_rule_t *tz = &w->tz;
    if (w->have_tz) m->tz_offset_min = tz_rule_offset_minutes(&w->tz, unix_s, NULL);
    else { tz_rule_fixed(m->tz_offset_min, &fixed); tz = &fixed; }
    if (w->have_leap) {
        m->tai_minus_utc_s = leap_table_tai_minus_utc(&w->leap, unix_s);
        m->leap = unix_s >= w->leap.expires_unix_s ? LEAP_TABLE_EXPIRED : LEAP_TABLE_CURRENT;
    }
    m->event_count = (uint8_t)event_upcoming(w->events, w->event_count, tz, unix_s,
                                             m->events, FACE_EVENTS_MAX);
}

/* --at: local wall time in the --tz rule (else the system offset). */
static bool parse_at(const char *text, sim_world_t *w)
{
    int y, mo, d, h, mi, s;
    char tail;
    if (sscanf(text, "%4d-%2d-%2dT%2d:%2d:%2d%c", &y, &mo, &d, &h, &mi, &s, &tail) != 6) return false;
    struct tm tm = {.tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d,
                    .tm_hour = h, .tm_min = mi, .tm_sec = s};
    int64_t local = (int64_t)timegm(&tm);
    int64_t unix_s;
    if (w->have_tz) {
        unix_s = tz_rule_local_to_unix(&w->tz, local, NULL);
    } else {
        tm.tm_isdst = -1;
        unix_s = (int64_t)mktime(&tm);
    }
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    w->clock_offset_ms = unix_s * 1000 - ((int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000);
    return true;
}

/* The low-battery screen in place of the face, as the firmware draws it. */
static void render_frame_for(u8g2_t *g, const clock_model_t *m, const router_view_t *rv,
                             rlcd_face_t face, float low_battery_v)
{
    if (low_battery_v < 0) {
        if (face == RLCD_FACE_ROUTER) render_router_face(g, rv, m);
        else render_face(g, m);
        return;
    }
    char since[32] = "";
    if (m->time_valid) {
        civil_time_t c;
        civil_fields(m, m->tz_offset_min, &c);
        snprintf(since, sizeof since, "%04d-%02d-%02d %02d:%02d", c.year, c.month, c.day, c.hour, c.minute);
    }
    render_low_battery(g, low_battery_v, 10, since);
}

static bool parse_scale(const char *text, int *scale)
{
    char *end;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno != 0 || *text == '\0' || *end != '\0' || value < 1 || value > 8)
        return false;
    *scale = (int)value;
    return true;
}

static bool sync_is_valid(sync_state_t sync)
{
    return sync == SYNC_NTP_OK || sync == SYNC_HOLDOVER || sync == SYNC_WIFI_LOST ||
           sync == SYNC_RTC_HOLD;
}

static sync_state_t next_sync_state(sync_state_t sync)
{
    static const sync_state_t next[] = {
        SYNC_SYNCING, SYNC_NTP_OK, SYNC_HOLDOVER, SYNC_RTC_HOLD,
        SYNC_BOOT_UNS, SYNC_TIME_UNSAFE, SYNC_BOOT_UNS,
    };
    _Static_assert(sizeof next / sizeof next[0] == SYNC_TIME_UNSAFE + 1, "update next_sync_state");
    return next[sync];
}

static void apply_sim_controls(clock_model_t *model, const sim_controls_t *controls)
{
    model->sync = controls->wifi_lost ? SYNC_WIFI_LOST : controls->sync;
    model->time_valid = sync_is_valid(controls->sync);
    model->wifi_rssi_dbm = controls->wifi_lost ? -100 : -57;
    model->batt_v = controls->low_battery ? 3.20f : 3.91f;
}

int main(int argc, char **argv)
{
    int scale = 3;
    const char *pbm_path = NULL;
    const char *bmp_path = NULL;
    const char *png_path = NULL;
    const char *at = NULL;
    const char *router_json = NULL;
    const char *router_url = NULL;
    int router_wait = 0;
    rlcd_face_t initial_face = RLCD_FACE_CLOCK;
    float low_battery_v = -1;
    static sim_world_t world;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0) {
            usage(stdout, argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--scale") == 0) {
            if (i + 1 >= argc || !parse_scale(argv[++i], &scale)) {
                fprintf(stderr, "--scale expects an integer from 1 to 8\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--pbm") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--pbm expects a path\n");
                return 2;
            }
            pbm_path = argv[++i];
        } else if (strcmp(argv[i], "--bmp") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--bmp expects a path\n");
                return 2;
            }
            bmp_path = argv[++i];
        } else if (strcmp(argv[i], "--png") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--png expects a path\n");
                return 2;
            }
            png_path = argv[++i];
        } else if (strcmp(argv[i], "--events") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--events expects a directory\n");
                return 2;
            }
            world.events_dir = argv[++i];
        } else if (strcmp(argv[i], "--tz") == 0) {
            if (i + 1 >= argc || !tz_rule_parse(argv[i + 1], &world.tz)) {
                fprintf(stderr, "--tz expects a POSIX TZ rule such as CST-8\n");
                return 2;
            }
            world.have_tz = true;
            ++i;
        } else if (strcmp(argv[i], "--leap") == 0) {
            if (i + 1 >= argc || !leap_table_load(argv[i + 1], &world.leap)) {
                fprintf(stderr, "--leap expects a verified leap-seconds.list\n");
                return 2;
            }
            world.have_leap = true;
            ++i;
        } else if (strcmp(argv[i], "--low-battery") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--low-battery expects a voltage such as 3.05\n");
                return 2;
            }
            char *end;
            low_battery_v = strtof(argv[i + 1], &end);
            if (*end || low_battery_v < 0 || low_battery_v > 9.99f) {
                fprintf(stderr, "--low-battery expects a voltage such as 3.05\n");
                return 2;
            }
            ++i;
        } else if (strcmp(argv[i], "--at") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--at expects YYYY-MM-DDTHH:MM:SS\n");
                return 2;
            }
            at = argv[++i];
        } else if (strcmp(argv[i], "--face") == 0) {
            if (i + 1 >= argc || !rlcd_face_parse(argv[i + 1], &initial_face)) {
                fprintf(stderr, "--face expects clock or router\n");
                return 2;
            }
            ++i;
        } else if (strcmp(argv[i], "--router-json") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--router-json expects a file\n");
                return 2;
            }
            router_json = argv[++i];
        } else if (strcmp(argv[i], "--router-url") == 0) {
            if (i + 1 >= argc || !router_url_valid(argv[i + 1])) {
                fprintf(stderr, "--router-url expects http://host[:port]\n");
                return 2;
            }
            router_url = argv[++i];
        } else if (strcmp(argv[i], "--router-wait") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--router-wait expects seconds\n");
                return 2;
            }
            char *end;
            long seconds = strtol(argv[i + 1], &end, 10);
            if (*end || seconds < 0 || seconds > 3600) {
                fprintf(stderr, "--router-wait expects seconds from 0 to 3600\n");
                return 2;
            }
            router_wait = (int)seconds;
            ++i;
        } else {
            fprintf(stderr, "unknown option: %s\n", argv[i]);
            usage(stderr, argv[0]);
            return 2;
        }
    }

    if (at && !parse_at(at, &world)) {
        fprintf(stderr, "--at expects YYYY-MM-DDTHH:MM:SS\n");
        return 2;
    }
    if (world.events_dir) load_events(&world);
    if (router_json && router_url) {
        fprintf(stderr, "--router-json and --router-url cannot be combined\n");
        return 2;
    }
    if (router_url) {
        if (!host_router_client_start(router_url)) {
            fprintf(stderr, "cannot start RouterDebian stream at %s\n", router_url);
            return 1;
        }
    } else if (router_json) {
        if (!load_router_data(router_json, &world.router)) return 2;
    } else {
        router_snapshot_init(&world.router.snapshot);
        router_history_clear(&world.router.history);
        memset(&world.router.link, 0, sizeof world.router.link);
        if (initial_face == RLCD_FACE_ROUTER) {
            world.router.link.configured = true;
            snprintf(world.router.link.url, sizeof world.router.link.url, "http://192.0.2.1:8180");
            snprintf(world.router.link.error, sizeof world.router.link.error, "no --router-url or --router-json data");
        }
    }

    if (pbm_path || bmp_path || png_path) {
        /* Headless: render one frame and save, no SDL window. */
        u8g2_t u8g2;
        sdl3_backend_setup_u8g2(&u8g2);
        u8g2_InitDisplay(&u8g2);
        u8g2_SetPowerSave(&u8g2, 0);
        if (router_url) {
            if (router_wait > 0) {
                struct timespec ts = {.tv_sec = router_wait};
                nanosleep(&ts, NULL);
            } else {
                for (int i = 0; i < 100; ++i) {
                    host_router_client_get(&world.router);
                    if (world.router.snapshot.valid) break;
                    struct timespec ts = {.tv_nsec = 50 * 1000 * 1000L};
                    nanosleep(&ts, NULL);
                }
            }
            host_router_client_get(&world.router);
        }
        clock_model_t model;
        time_model_now(&model);
        apply_world(&model, &world);
        render_frame_for(&u8g2, &model, &world.router, initial_face, low_battery_v);
        u8g2_SendBuffer(&u8g2);
        bool ok = true;
        if (pbm_path) ok &= sdl3_backend_save_pbm(pbm_path);
        if (bmp_path) ok &= sdl3_backend_save_bmp(bmp_path);
        if (png_path) ok &= sdl3_backend_save_png(png_path);
        return ok ? 0 : 1;
    }

    if (!sdl3_backend_init(scale)) {
        fprintf(stderr, "backend init failed\n");
        return 1;
    }

    u8g2_t u8g2;
    sdl3_backend_setup_u8g2(&u8g2);
    u8g2_InitDisplay(&u8g2);
    u8g2_SetPowerSave(&u8g2, 0);
    u8g2_ClearBuffer(&u8g2);

    clock_model_t model;
    sim_controls_t controls = {
        .sync = SYNC_NTP_OK,
        .wifi_lost = false,
        .low_battery = false,
        .face = initial_face,
    };

    Uint64 perf_freq = SDL_GetPerformanceFrequency();

    for (;;) {
        Uint64 t0 = SDL_GetPerformanceCounter();

        /* ---- input ---- */
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT) goto done;
            if (e.type == SDL_EVENT_KEY_DOWN) {
                switch (e.key.key) {
                case SDLK_ESCAPE: goto done;
                case SDLK_S:
                    (void)sdl3_backend_save_pbm("rlcd_screenshot.pbm");
                    break;
                case SDLK_N:
                    controls.sync = next_sync_state(controls.sync);
                    break;
                case SDLK_W:
                    controls.wifi_lost = !controls.wifi_lost;
                    break;
                case SDLK_B:
                    controls.low_battery = !controls.low_battery;
                    break;
                case SDLK_E:
                    if (world.events_dir) load_events(&world);
                    break;
                case SDLK_F:
                    controls.face = controls.face == RLCD_FACE_CLOCK ? RLCD_FACE_ROUTER : RLCD_FACE_CLOCK;
                    break;
                default: break;
                }
            }
        }

        /* ---- model + render ---- */
        time_model_now(&model);
        apply_world(&model, &world);
        apply_sim_controls(&model, &controls);
        if (router_url) host_router_client_get(&world.router);
        render_frame_for(&u8g2, &model, &world.router, controls.face, low_battery_v);
        u8g2_SendBuffer(&u8g2);

        /* ---- 15 Hz frame cap ---- */
        Uint64 t1 = SDL_GetPerformanceCounter();
        Sint64 elapsed_ms = (Sint64)((t1 - t0) * 1000 / perf_freq);
        if (elapsed_ms < FRAME_MS) {
            SDL_Delay((Uint32)(FRAME_MS - elapsed_ms));
        }
    }

done:
    sdl3_backend_shutdown();
    return 0;
}
