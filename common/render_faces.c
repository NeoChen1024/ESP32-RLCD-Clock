#include "render_faces.h"
#include "display_geometry.h"
#include "time_model.h"
#include "u8g2.h"

#include <stdio.h>
#include <string.h>

/*
 * Single face. All time-scale telemetry on one 400x300 page.
 *
 * Fonts (built into u8g2):
 *   big time     : u8g2_font_inr42_mr   (42px, has ':' digits symbols)
 *   scale values : u8g2_font_VCR_OSD_mf (12x17 retro terminal)
 *   labels/mono  : u8g2_font_7x13_tr
 *   top/bottom   : u8g2_font_7x13_tr (11px, readable on 4.2" @119dpi)
 */

#define FONT_BIG     u8g2_font_inr42_mr
#define FONT_SCALE   u8g2_font_VCR_OSD_mf
#define FONT_MONO    u8g2_font_7x13_tr
#define FONT_SMALL   u8g2_font_7x13_tr

#define LABEL_X  8
#define VALUE_X  78
#define RIGHT_X  (DISP_W - 8)

#define EVENTS_Y        224
#define EVENTS_PITCH    15
#define EVENTS_WHEN_X   64
#define EVENTS_TITLE_X  134

static const char *sync_label(sync_state_t s)
{
    switch (s) {
    case SYNC_BOOT_UNS:  return "BOOT UNS";
    case SYNC_SYNCING:   return "SYNC...";
    case SYNC_NTP_OK:    return "NTP OK";
    case SYNC_HOLDOVER:  return "HOLDOVER";
    case SYNC_RTC_HOLD:  return "RTC HOLD";
    case SYNC_WIFI_LOST: return "WIFI LOST";
    case SYNC_TIME_UNSAFE: return "TIME UNS";
    }
    return "????????";
}

static void draw_str_right(u8g2_t *g, int x_right, int y, const char *s)
{
    int w = u8g2_GetStrWidth(g, s);
    u8g2_DrawStr(g, x_right - w, y, s);
}

static void draw_str_center(u8g2_t *g, int y, const char *s)
{
    u8g2_DrawStr(g, (DISP_W - u8g2_GetStrWidth(g, s)) / 2, y, s);
}

/* ---- field formatting ---- */

static void fmt_local_date(const clock_model_t *m, int tz, char *out, size_t n)
{
    int y, mo, d, wd, h, mi, s;
    civil_fields(m, tz, &y, &mo, &d, &wd, &h, &mi, &s);
    const char *wdn[] = {"MON","TUE","WED","THU","FRI","SAT","SUN"};
    snprintf(out, n, "%04d-%02d-%02d %s", y, mo, d, wdn[wd]);
    (void)h; (void)mi; (void)s;
}

static void fmt_hms(const clock_model_t *m, int tz, char *out, size_t n)
{
    int y, mo, d, wd, h, mi, s;
    civil_fields(m, tz, &y, &mo, &d, &wd, &h, &mi, &s);
    snprintf(out, n, "%02d:%02d:%02d", h, mi, s);
    (void)y; (void)mo; (void)d; (void)wd;
}

static void fmt_tz_str(int tz, char *out, size_t n)
{
    int sign = tz < 0 ? -1 : 1;
    int az = tz < 0 ? -tz : tz;
    snprintf(out, n, "%c%02d%02d", sign < 0 ? '-' : '+', az / 60, az % 60);
}

static void fmt_utc_hms(const clock_model_t *m, char *out, size_t n)
{
    int y, mo, d, wd, h, mi, s;
    civil_fields(m, 0, &y, &mo, &d, &wd, &h, &mi, &s);
    snprintf(out, n, "%02d:%02d:%02dZ", h, mi, s);
    (void)y; (void)mo; (void)d; (void)wd;
}

static void fmt_mjd_tai(const clock_model_t *m, char *out, size_t n)
{
    int64_t day, frac;
    mjd_tai(m, &day, &frac);
    snprintf(out, n, "%07lld.%07lld", (long long)day, (long long)frac);
}

static void fmt_gps(const clock_model_t *m, char *out, size_t n)
{
    int64_t w, tow;
    gps_week_tow(m, &w, &tow);
    snprintf(out, n, "W=%04lld TOW=%06lld", (long long)w, (long long)tow);
}

static void fmt_iso_week(const clock_model_t *m, char *out, size_t n)
{
    int iy, iw, iwd;
    iso_week_date(m, &iy, &iw, &iwd);
    snprintf(out, n, "%04d-W%02d-%d", iy, iw, iwd);
}

/* ---- helpers ---- */

static void draw_label_value(u8g2_t *g, int y, const char *label, const char *value)
{
    u8g2_SetFont(g, FONT_MONO);
    u8g2_DrawStr(g, LABEL_X, y, label);
    u8g2_SetFont(g, FONT_SCALE);
    u8g2_DrawStr(g, VALUE_X, y, value);
}

static void draw_scale_placeholder(u8g2_t *g, int y, const char *label, const char *dash)
{
    u8g2_SetFont(g, FONT_MONO);
    u8g2_DrawStr(g, LABEL_X, y, label);
    u8g2_SetFont(g, FONT_SCALE);
    u8g2_DrawStr(g, VALUE_X, y, dash);
}

/* Up to three lines: "TODAY  18:00    Dinner", "SAT    ALL DAY  Market",
 * "NOW    07:30    Alarm". Titles are cut to the panel width. */
static void draw_events(u8g2_t *g, const clock_model_t *m)
{
    static const char *const weekdays[] = {"MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN"};
    int64_t local_s = m->unix_ms / 1000 + (int64_t)m->tz_offset_min * 60;
    int64_t today = local_s / 86400 - (local_s % 86400 < 0);
    u8g2_SetFont(g, FONT_MONO);
    for (int i = 0; i < m->event_count && i < FACE_EVENTS_MAX; ++i) {
        const face_event_t *e = &m->events[i];
        int y = EVENTS_Y + i * EVENTS_PITCH;
        const char *day = e->now ? "NOW" : e->local_day == today ? "TODAY"
                        : weekdays[((e->local_day + 3) % 7 + 7) % 7];
        char when[32];
        int32_t t = e->local_tod;
        if (e->all_day) snprintf(when, sizeof when, "ALL DAY");
        else if (t % 60) snprintf(when, sizeof when, "%02d:%02d:%02d", (int)(t / 3600), (int)(t / 60 % 60), (int)(t % 60));
        else snprintf(when, sizeof when, "%02d:%02d", (int)(t / 3600), (int)(t / 60 % 60));
        u8g2_DrawStr(g, LABEL_X, y, day);
        u8g2_DrawStr(g, EVENTS_WHEN_X, y, when);
        char title[EVENT_TITLE_MAX + 1];
        snprintf(title, sizeof title, "%s", e->title);
        for (size_t n = strlen(title); n && u8g2_GetStrWidth(g, title) > RIGHT_X - EVENTS_TITLE_X; )
            title[--n] = 0;
        u8g2_DrawStr(g, EVENTS_TITLE_X, y, title);
    }
}

/* ====================================================================== */
/* Single face                                                            */
/* ====================================================================== */

static void render_face_single(u8g2_t *g, const clock_model_t *m)
{
    int tz = m->tz_offset_min;
    char buf[80];

    /* ---- Top bar (7x13, baseline y=16) ---- */
    u8g2_SetFont(g, FONT_SMALL);
    if (m->time_valid) fmt_local_date(m, tz, buf, sizeof buf);
    else snprintf(buf, sizeof buf, "TIME UNSYNC");
    u8g2_DrawStr(g, 4, 16, buf);

    char topbar_right[40];
    snprintf(topbar_right, sizeof topbar_right, "[wifi] %s", sync_label(m->sync));
    draw_str_right(g, RIGHT_X, 16, topbar_right);

    /* ---- Main time (big, centered) ---- */
    u8g2_SetFont(g, FONT_BIG);
    if (m->time_valid) fmt_hms(m, tz, buf, sizeof buf);
    else snprintf(buf, sizeof buf, "--:--:--");
    int tw = u8g2_GetStrWidth(g, buf);
    u8g2_DrawStr(g, (DISP_W - tw) / 2, 70, buf);

    /* tz offset + UTC time under the big time (inr42 has a 21px descender,
     * so the big time reaches ~y91; place this line below it) */
    u8g2_SetFont(g, FONT_MONO);
    char tzbuf[16]; fmt_tz_str(tz, tzbuf, sizeof tzbuf);
    char utcbuf[16];
    if (m->time_valid) fmt_utc_hms(m, utcbuf, sizeof utcbuf);
    else snprintf(utcbuf, sizeof utcbuf, "--:--:--Z");
    snprintf(buf, sizeof buf, "%s   UTC %s", tzbuf, utcbuf);
    int uw = u8g2_GetStrWidth(g, buf);
    u8g2_DrawStr(g, (DISP_W - uw) / 2, 106, buf);

    /* separator */
    u8g2_DrawHLine(g, 8, 118, DISP_W - 16);

    /* ---- Time-scale rows ---- */
    int y = 142;
    /* TAI and GPS depend on TAI-UTC: '*' marks values from an expired table. */
    bool leap_expired = m->time_valid && m->leap == LEAP_TABLE_EXPIRED;

    /* ISO week date (own row) */
    u8g2_SetFont(g, FONT_MONO);
    u8g2_DrawStr(g, LABEL_X, y, "ISO");
    char isobuf[20];
    if (m->time_valid) fmt_iso_week(m, isobuf, sizeof isobuf);
    else snprintf(isobuf, sizeof isobuf, "---- W-- -");
    u8g2_SetFont(g, FONT_SCALE);
    u8g2_DrawStr(g, VALUE_X, y, isobuf);

    /* MJD(TAI) — signature field */
    y += 30;
    if (m->time_valid) {
        char mjdbuf[24]; fmt_mjd_tai(m, mjdbuf, sizeof mjdbuf);
        draw_label_value(g, y, leap_expired ? "MJDTAI*" : "MJDTAI", mjdbuf);
    } else {
        draw_scale_placeholder(g, y, "MJDTAI", "--------.-------");
    }

    /* GPS week / TOW */
    y += 30;
    if (m->time_valid) {
        char gpsbuf[24]; fmt_gps(m, gpsbuf, sizeof gpsbuf);
        draw_label_value(g, y, leap_expired ? "GPS*" : "GPS", gpsbuf);
    } else {
        draw_scale_placeholder(g, y, "GPS", "W---- TOW------");
    }

    /* ---- Upcoming events (band between GPS and telemetry) ---- */
    if (m->time_valid) draw_events(g, m);

    /* ---- Telemetry (bottom, 7x13 at 15px line pitch) ---- */
    u8g2_DrawHLine(g, 8, 266, DISP_W - 16);
    u8g2_SetFont(g, FONT_SMALL);
    char temp[16], humidity[16], battery[16];
    if (m->temp_humi_valid) {
        snprintf(temp, sizeof temp, "%+.1fC", m->temp_c);
        snprintf(humidity, sizeof humidity, "%.0f%%", m->rh_pct);
    } else {
        snprintf(temp, sizeof temp, "n/a");
        snprintf(humidity, sizeof humidity, "n/a");
    }
    if (m->batt_valid) snprintf(battery, sizeof battery, "%.2fV", m->batt_v);
    else snprintf(battery, sizeof battery, "n/a");
    snprintf(buf, sizeof buf, "[tmp] %s   [rh] %s   [bat] %s",
             temp, humidity, battery);
    u8g2_DrawStr(g, 4, 282, buf);

    char tel2[48];
    snprintf(tel2, sizeof tel2, "ntp +%lus   wifi %d dBm",
             (unsigned long)m->ntp_age_s, m->wifi_rssi_dbm);
    u8g2_DrawStr(g, 4, 297, tel2);
    /* Leap table status only when it needs attention. */
    if (leap_expired) draw_str_right(g, RIGHT_X, 297, "LEAP EXP");
    else if (m->leap == LEAP_BUILTIN) draw_str_right(g, RIGHT_X, 297, "leap bi");
}

void render_face(u8g2_t *g, const clock_model_t *m)
{
    u8g2_ClearBuffer(g);
    render_face_single(g, m);
}

void render_low_battery(u8g2_t *g, float volts, int check_minutes, const char *since)
{
    char buf[64];
    u8g2_ClearBuffer(g);
    u8g2_SetFont(g, FONT_BIG);
    draw_str_center(g, 62, "LOW");
    draw_str_center(g, 122, "BATTERY");
    u8g2_DrawHLine(g, 8, 146, DISP_W - 16);
    if (volts >= 0) snprintf(buf, sizeof buf, "%.2fV", volts);
    else snprintf(buf, sizeof buf, "n/a");
    draw_str_center(g, 208, buf);
    u8g2_DrawHLine(g, 8, 232, DISP_W - 16);
    u8g2_SetFont(g, FONT_SMALL);
    draw_str_center(g, 252, "Charge to resume. Clock and events are stopped.");
    snprintf(buf, sizeof buf, "Checks every %d min; press KEY to check now.", check_minutes);
    draw_str_center(g, 270, buf);
    if (since && *since) {
        snprintf(buf, sizeof buf, "since %s", since);
        draw_str_center(g, 288, buf);
    }
}
