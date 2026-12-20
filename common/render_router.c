#include "render_router.h"
#include "display_geometry.h"
#include "ui_fonts.h"
#include <stdio.h>
#include <string.h>

#define FONT_SCALE UI_FONT_MEDIUM
#define FONT_MONO  UI_FONT_SMALL

/*
 * Fixed-cell layout: nothing that changes may move other text.
 * - WAN RX/TX rates use Terminus 18; all other values and labels use
 *   Terminus 12 (6x12 bitmap mono).
 * - Every value has a fixed right edge and is right-aligned, so its last
 *   character stays in place when the number or unit changes.
 * - Labels and values live in reserved cells; unknown or absent values
 *   render as "--" instead of changing the layout.
 * - The WAN rows use three columns (rate, pps, total) so the middle of the
 *   panel is not wasted; the system grid uses four columns of three rows.
 *   The instrument's SHTC3, Wi-Fi and battery values sit in the top bar,
 *   each preceded by a 12x12 bitmap icon.
 * - The tight cells are:
 *   WAN rate  "99.9 Mbit/s"   = 110 px in Terminus 18 (cell 8..184)
 *   WAN pps   "999.94 Mpps"   =  66 px in Terminus 12 (right 300)
 *   WAN total "16384.0 PiB"   =  60 px in Terminus 12 (right 392)
 *   LOAD 1m   "1234.56"       =  42 px in Terminus 12 (cell 100..188)
 *   UPTIME    "999d 23h"      =  48 px in Terminus 12 (cell 4..92)
 */
#define RIGHT_X   (DISP_W - 8)
#define RATE_RIGHT   184
#define PPS_RIGHT    300
#define TOTAL_RIGHT  392

/*
 * Second-row fields: width = 12 px icon + 2 px gap + widest value. The four
 * telemetry groups and the link state are five fixed columns with equal 27 px
 * gaps; each telemetry value is right-justified inside its own field.
 */
#define TOP_TEMP_X  6
#define TOP_TEMP_W  56  /* "+125.0C" = 7 cells */
#define TOP_RH_X    89
#define TOP_RH_W    38  /* "100%" = 4 cells */
#define TOP_WIFI_X  154
#define TOP_WIFI_W  56  /* "-100dBm" = 7 cells */
#define TOP_BATT_X  237
#define TOP_BATT_W  44  /* "3.91V" = 5 cells */
#define TOP_STATUS_X 308
#define TOP_STATUS_W 86 /* 12 icon + 2 gap + "OFFLINE 999s" (72) */
#define TOP_FIELD_ICON_Y 21
#define TOP_FIELD_BASELINE 32

#define GRAPH_X   8
#define GRAPH_Y   84
#define GRAPH_W   384
#define GRAPH_H   153
#define PLOT_X0   12
#define PLOT_X1   388
#define PLOT_TOP  101
#define PLOT_BOT  218
#define SYS_RULE_Y 242

#define COL1_LABEL_X 4
#define COL1_RIGHT   92
#define COL2_LABEL_X 100
#define COL2_RIGHT   188
#define COL3_LABEL_X 196
#define COL3_RIGHT   284
#define COL4_LABEL_X 292
#define COL4_RIGHT   392

/* 12x12 XBM icons for the top-bar instrument telemetry. */
static const uint8_t temp_icon[24] = {
    0x00, 0x00, 0x60, 0x00, 0x60, 0x00, 0x60, 0x00,
    0x60, 0x00, 0x60, 0x00, 0xf0, 0x00, 0xf8, 0x01,
    0xf8, 0x01, 0xf8, 0x01, 0xf0, 0x00, 0x00, 0x00,
};
static const uint8_t rh_icon[24] = {
    0xe0, 0x00, 0xf0, 0x01, 0xf0, 0x01, 0xf8, 0x03,
    0xf8, 0x03, 0xfc, 0x07, 0xfc, 0x07, 0xfc, 0x07,
    0xfc, 0x07, 0xf8, 0x03, 0xf0, 0x01, 0xe0, 0x00,
};
static const uint8_t wifi_icon[24] = {
    0x00, 0x00, 0x00, 0x00, 0xfc, 0x03, 0x06, 0x06,
    0xfb, 0x0d, 0x0d, 0x0b, 0xf4, 0x02, 0x08, 0x01,
    0x60, 0x00, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const uint8_t batt_icon[24] = {
    0x00, 0x00, 0x00, 0x00, 0xfe, 0x01, 0x02, 0x01,
    0x02, 0x01, 0x02, 0x07, 0x02, 0x07, 0x02, 0x01,
    0x02, 0x01, 0xfe, 0x01, 0x00, 0x00, 0x00, 0x00,
};
/* Link state icons: heartbeat pulse (LIVE), clock (stale), broken link. */
static const uint8_t link_live_icon[24] = {
    0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x20, 0x00,
    0x30, 0x00, 0x50, 0x00, 0x48, 0x00, 0x4f, 0x0e,
    0x40, 0x01, 0x80, 0x01, 0x80, 0x00, 0x00, 0x00,
};
static const uint8_t link_stale_icon[24] = {
    0xf8, 0x01, 0x04, 0x02, 0x22, 0x04, 0x22, 0x04,
    0x21, 0x08, 0xe1, 0x09, 0x01, 0x08, 0x01, 0x08,
    0x02, 0x04, 0x02, 0x04, 0x04, 0x02, 0xf8, 0x01,
};
static const uint8_t link_offline_icon[24] = {
    0x98, 0x07, 0xdc, 0x0f, 0xde, 0x0c, 0x00, 0x0c,
    0x08, 0x0e, 0x1c, 0x07, 0x8e, 0x03, 0x07, 0x01,
    0x03, 0x00, 0xb3, 0x07, 0xbf, 0x03, 0x9e, 0x01,
};

static void draw_right(u8g2_t *g, int x_right, int y, const char *s)
{
    u8g2_DrawStr(g, x_right - ui_text_advance(g, s), y, s);
}

static void draw_center(u8g2_t *g, int y, const char *s)
{
    u8g2_DrawStr(g, (DISP_W - ui_text_advance(g, s)) / 2, y, s);
}

static void draw_center_clipped(u8g2_t *g, int y, const char *text)
{
    char buf[ROUTER_URL_MAX + 16];
    snprintf(buf, sizeof buf, "%s", text);
    for (size_t n = strlen(buf); n && ui_text_advance(g, buf) > DISP_W - 16;) buf[--n] = 0;
    draw_center(g, y, buf);
}

/* Draw at x and cut the text so it ends before max_x (labels and route text). */
static void draw_clipped(u8g2_t *g, int x, int y, int max_x, const char *text)
{
    char buf[128];
    snprintf(buf, sizeof buf, "%s", text);
    for (size_t n = strlen(buf); n && x + ui_text_advance(g, buf) > max_x;) buf[--n] = 0;
    u8g2_DrawStr(g, x, y, buf);
}

static void top_field(u8g2_t *g, int x, int width, const uint8_t *icon, const char *value)
{
    u8g2_DrawXBMP(g, x, TOP_FIELD_ICON_Y, 12, 12, icon);
    draw_right(g, x + width, TOP_FIELD_BASELINE, value);
}

static void fmt_bits(double v, char *out, size_t n)
{
    static const char *const unit[] = {"bit/s", "kbit/s", "Mbit/s", "Gbit/s", "Tbit/s"};
    int i = 0;
    while (v >= 1000.0 && i < 4) { v /= 1000.0; i++; }
    if (i == 0) snprintf(out, n, "%.0f %s", v, unit[i]);
    else if (v < 10) snprintf(out, n, "%.2f %s", v, unit[i]);
    else if (v < 100) snprintf(out, n, "%.1f %s", v, unit[i]);
    else snprintf(out, n, "%.0f %s", v, unit[i]);
}

static void fmt_pps(double v, char *out, size_t n)
{
    if (v >= 1e9) snprintf(out, n, "%.2f Gpps", v / 1e9);
    else if (v >= 1e6) snprintf(out, n, "%.2f Mpps", v / 1e6);
    else if (v >= 1e3) snprintf(out, n, "%.1f kpps", v / 1e3);
    else snprintf(out, n, "%.0f pps", v);
}

static void fmt_bytes(double v, char *out, size_t n)
{
    static const char *const unit[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
    int i = 0;
    while (v >= 1024.0 && i < 5) { v /= 1024.0; i++; }
    if (i == 0) snprintf(out, n, "%.0f %s", v, unit[i]);
    else snprintf(out, n, "%.1f %s", v, unit[i]);
}

static void fmt_duration(double s, char *out, size_t n)
{
    unsigned long sec = (unsigned long)s;
    unsigned long d = sec / 86400, h = sec % 86400 / 3600, m = sec % 3600 / 60;
    if (d) snprintf(out, n, "%lud %luh", d, h);
    else if (h) snprintf(out, n, "%luh %lum", h, m);
    else if (m) snprintf(out, n, "%lum", m);
    else snprintf(out, n, "%lus", sec);
}

static void fmt_count(double v, char *out, size_t n)
{
    if (v >= 1e12) snprintf(out, n, "%.2fT", v / 1e12);
    else if (v >= 1e9) snprintf(out, n, "%.2fG", v / 1e9);
    else if (v >= 1e6) snprintf(out, n, "%.2fM", v / 1e6);
    else if (v >= 1e4) snprintf(out, n, "%.0fk", v / 1e3);
    else snprintf(out, n, "%.0f", v);
}

static void fmt_used_pct(double total, double free_value, char *out, size_t n)
{
    if (total > 0) snprintf(out, n, "%.0f%%", 100.0 * (total - free_value) / total);
    else snprintf(out, n, "0%%");
}

static void fmt_local_time(const clock_model_t *clock, char *out, size_t n)
{
    static const char *const weekday[] = {"MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN"};
    if (!clock || !clock->time_valid) {
        snprintf(out, n, "AD ----/--/-- [---] --:--:--+--:--");
        return;
    }
    civil_time_t c;
    civil_fields(clock, clock->tz_offset_min, &c);
    int offset = clock->tz_offset_min;
    char sign = offset < 0 ? '-' : '+';
    int abs_offset = offset < 0 ? -offset : offset;
    snprintf(out, n, "AD %04d/%02d/%02d [%s] %02d:%02d:%02d%c%02d:%02d",
             c.year, c.month, c.day, weekday[c.weekday],
             c.hour, c.minute, c.second, sign, abs_offset / 60, abs_offset % 60);
}

typedef enum { LINK_LIVE, LINK_STALE, LINK_OFFLINE } link_state_t;

static link_state_t link_status(const router_view_t *v, char *out, size_t n)
{
    if (!v->link.configured) { snprintf(out, n, "NO URL"); return LINK_OFFLINE; }
    if (!v->snapshot.valid) {
        if (v->link.connected) snprintf(out, n, "WAITING");
        else snprintf(out, n, "%s", v->link.error[0] ? v->link.error : "CONNECTING");
        return LINK_OFFLINE;
    }
    if (v->link.connected) {
        if (v->link.age_s > 3) {
            snprintf(out, n, "LIVE %lus", (unsigned long)v->link.age_s);
            return LINK_STALE;
        }
        snprintf(out, n, "LIVE");
        return LINK_LIVE;
    }
    if (v->link.age_s > 999) snprintf(out, n, "OFFLINE");
    else snprintf(out, n, "OFFLINE %lus", (unsigned long)v->link.age_s);
    return LINK_OFFLINE;
}

static const uint8_t *link_icon(link_state_t state)
{
    if (state == LINK_LIVE) return link_live_icon;
    if (state == LINK_STALE) return link_stale_icon;
    return link_offline_icon;
}

static void draw_no_data(u8g2_t *g, const router_view_t *v)
{
    char msg[ROUTER_URL_MAX + 16];
    u8g2_ClearBuffer(g);
    u8g2_SetFont(g, FONT_SCALE);
    draw_center(g, 100, "ROUTERDEBIAN DASHBOARD");
    u8g2_SetFont(g, FONT_MONO);
    if (!v->link.configured) {
        draw_center(g, 126, "No dashboard URL configured");
        draw_center(g, 142, "Set dashboard_url in settings");
    } else {
        if (v->link.error[0]) snprintf(msg, sizeof msg, "%s", v->link.error);
        else snprintf(msg, sizeof msg, "waiting for a snapshot");
        draw_center_clipped(g, 126, msg);
        snprintf(msg, sizeof msg, "%s/events", v->link.url);
        draw_center_clipped(g, 142, msg);
    }
}

/* Dotted polyline: one pixel on, one off along the path. The phase carries
 * across samples so short segments still form a continuous dotted curve. */
static void draw_dotted(u8g2_t *g, int x0, int y0, int x1, int y1,
                        unsigned *phase, bool include_start)
{
    int dx = x1 - x0, dy = y1 - y0;
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    int steps = ax > ay ? ax : ay;
    if (steps == 0) {
        if (!(*phase & 1u)) u8g2_DrawPixel(g, (u8g2_uint_t)x0, (u8g2_uint_t)y0);
        ++*phase;
        return;
    }
    for (int s = include_start ? 0 : 1; s <= steps; ++s) {
        if (!(*phase & 1u)) {
            int x = x0 + (int)((double)dx * s / steps + (dx >= 0 ? 0.5 : -0.5));
            int y = y0 + (int)((double)dy * s / steps + (dy >= 0 ? 0.5 : -0.5));
            u8g2_DrawPixel(g, (u8g2_uint_t)x, (u8g2_uint_t)y);
        }
        ++*phase;
    }
}

static void draw_wan_graph(u8g2_t *g, const router_view_t *v)
{
    const router_history_t *h = &v->history;
    u8g2_DrawFrame(g, GRAPH_X, GRAPH_Y, GRAPH_W, GRAPH_H);
    u8g2_SetFont(g, FONT_MONO);
    u8g2_DrawStr(g, PLOT_X0, 96, "WAN last 300 samples");
    double max = 0;
    for (unsigned i = 0; i < h->count; ++i) {
        double rx, tx;
        router_history_get(h, i, &rx, &tx);
        if (rx > max) max = rx;
        if (tx > max) max = tx;
    }
    char buf[32];
    if (h->count) {
        if (max <= 0) max = 1;
        fmt_bits(max, buf, sizeof buf);
        size_t n = strlen(buf);
        snprintf(buf + n, sizeof buf - n, " max");
    } else {
        snprintf(buf, sizeof buf, "-- max");
    }
    draw_right(g, PLOT_X1, 96, buf);

    const double x_span = PLOT_X1 - PLOT_X0;
    const double y_span = PLOT_BOT - PLOT_TOP;
    const double step = x_span / (ROUTER_HISTORY_MAX - 1);
    int prev_x = -1, prev_y = 0, prev_tx_y = 0;
    unsigned dot_phase = 0;
    for (unsigned i = 0; i < h->count; ++i) {
        double rx, tx;
        router_history_get(h, i, &rx, &tx);
        int x = (int)(PLOT_X1 - (double)(h->count - 1 - i) * step + 0.5);
        int y_rx = PLOT_BOT - (int)(rx / max * y_span + 0.5);
        int y_tx = PLOT_BOT - (int)(tx / max * y_span + 0.5);
        if (y_rx < PLOT_TOP) y_rx = PLOT_TOP;
        if (y_rx > PLOT_BOT) y_rx = PLOT_BOT;
        if (y_tx < PLOT_TOP) y_tx = PLOT_TOP;
        if (y_tx > PLOT_BOT) y_tx = PLOT_BOT;
        if (prev_x >= 0) {
            u8g2_DrawLine(g, (u8g2_uint_t)prev_x, (u8g2_uint_t)prev_y,
                          (u8g2_uint_t)x, (u8g2_uint_t)y_rx);
            draw_dotted(g, prev_x, prev_tx_y, x, y_tx, &dot_phase, false);
        } else {
            draw_dotted(g, x, y_tx, x, y_tx, &dot_phase, true);
        }
        u8g2_DrawPixel(g, (u8g2_uint_t)x, (u8g2_uint_t)y_rx);
        prev_x = x;
        prev_y = y_rx;
        prev_tx_y = y_tx;
    }
    u8g2_DrawStr(g, PLOT_X0, 231, "RX line   TX dots");
    if (!v->snapshot.has_wan) draw_right(g, PLOT_X1, 231, "no WAN section");
    else if (!v->snapshot.wan_rated) draw_right(g, PLOT_X1, 231, "rates pending");
}

static void cell_value(u8g2_t *g, int y, int label_x, int right_x,
                       const char *label, const char *value)
{
    u8g2_SetFont(g, FONT_MONO);
    u8g2_DrawStr(g, label_x, y, label);
    draw_right(g, right_x, y, value);
}

void render_router_face(u8g2_t *g, const router_view_t *v, const clock_model_t *clock)
{
    if (!v->snapshot.valid) {
        draw_no_data(g, v);
        return;
    }
    const router_snapshot_t *s = &v->snapshot;
    char buf[96], value[32];
    char temp[24] = "--", rh[24] = "--", wifi[24] = "--", batt[24] = "--";
    if (clock && clock->temp_humi_valid) {
        snprintf(temp, sizeof temp, "%+.1fC", clock->temp_c);
        snprintf(rh, sizeof rh, "%.0f%%", clock->rh_pct);
    }
    if (clock && clock->wifi_rssi_dbm != 0)
        snprintf(wifi, sizeof wifi, "%ddBm", clock->wifi_rssi_dbm);
    if (clock && clock->batt_valid)
        snprintf(batt, sizeof batt, "%.2fV", clock->batt_v);
    u8g2_ClearBuffer(g);

    /* Row 1: hostname left, date/time right-aligned (30 hostname chars fit). */
    u8g2_SetFont(g, FONT_MONO);
    draw_clipped(g, 4, 13, 184, s->host[0] ? s->host : "router");
    fmt_local_time(clock, buf, sizeof buf);
    draw_right(g, RIGHT_X, 13, buf);
    u8g2_DrawHLine(g, 4, 19, DISP_W - 8);
    /* Row 2: four telemetry fields and the link state as five fixed columns. */
    top_field(g, TOP_TEMP_X, TOP_TEMP_W, temp_icon, temp);
    top_field(g, TOP_RH_X, TOP_RH_W, rh_icon, rh);
    top_field(g, TOP_WIFI_X, TOP_WIFI_W, wifi_icon, wifi);
    top_field(g, TOP_BATT_X, TOP_BATT_W, batt_icon, batt);
    link_state_t link = link_status(v, buf, sizeof buf);
    u8g2_DrawXBMP(g, TOP_STATUS_X, TOP_FIELD_ICON_Y, 12, 12, link_icon(link));
    u8g2_DrawStr(g, TOP_STATUS_X + 14, TOP_FIELD_BASELINE, buf);
    u8g2_DrawHLine(g, 4, 38, DISP_W - 8);

    /* WAN rows: rate (big), pps and total (small) in three fixed columns. */
    u8g2_SetFont(g, FONT_MONO);
    u8g2_DrawStr(g, 8, 57, "RX");
    u8g2_DrawStr(g, 8, 75, "TX");
    char rx_bytes[24] = "--", tx_bytes[24] = "--";
    if (s->has_wan) {
        fmt_bytes(s->wan_rx_bytes, rx_bytes, sizeof rx_bytes);
        fmt_bytes(s->wan_tx_bytes, tx_bytes, sizeof tx_bytes);
    }
    if (s->has_wan && s->wan_rated) {
        u8g2_SetFont(g, FONT_SCALE);
        fmt_bits(s->wan_rx_bps, value, sizeof value);
        draw_right(g, RATE_RIGHT, 57, value);
        fmt_bits(s->wan_tx_bps, value, sizeof value);
        draw_right(g, RATE_RIGHT, 75, value);
        u8g2_SetFont(g, FONT_MONO);
        fmt_pps(s->wan_rx_pps, value, sizeof value);
        draw_right(g, PPS_RIGHT, 57, value);
        fmt_pps(s->wan_tx_pps, value, sizeof value);
        draw_right(g, PPS_RIGHT, 75, value);
    } else {
        u8g2_SetFont(g, FONT_SCALE);
        draw_right(g, RATE_RIGHT, 57, "--");
        draw_right(g, RATE_RIGHT, 75, "--");
        u8g2_SetFont(g, FONT_MONO);
        draw_right(g, PPS_RIGHT, 57, "--");
        draw_right(g, PPS_RIGHT, 75, "--");
    }
    u8g2_SetFont(g, FONT_MONO);
    draw_right(g, TOTAL_RIGHT, 57, rx_bytes);
    draw_right(g, TOTAL_RIGHT, 75, tx_bytes);

    draw_wan_graph(g, v);

    /* System grid: four fixed columns, three rows, all mono values. */
    u8g2_DrawHLine(g, 4, SYS_RULE_Y, DISP_W - 8);

    char cpu[24] = "--", l1[24] = "--", mem[24] = "--", rtemp[24] = "--";
    char uptime[24] = "--", ct[24] = "--", bgp[24] = "--", wg[24] = "--";
    char vrrp[24] = "--", ifs[24] = "--", swap[24] = "--", root[24] = "--";
    if (s->cpu_valid) snprintf(cpu, sizeof cpu, "%.0f%%", s->cpu_percent);
    if (s->load_valid) snprintf(l1, sizeof l1, "%.2f", s->load[0]);
    if (s->mem_valid) fmt_used_pct(s->mem_total_kib, s->mem_avail_kib, mem, sizeof mem);
    if (s->temp_valid) snprintf(rtemp, sizeof rtemp, "%.1fC", s->temp_max_c);
    if (s->uptime_valid) fmt_duration(s->uptime_s, uptime, sizeof uptime);
    if (s->conntrack_valid) fmt_count(s->conntrack_count, ct, sizeof ct);
    if (s->bgp_valid) snprintf(bgp, sizeof bgp, "%u/%u", s->bgp_established, s->bgp_total);
    if (s->wg_valid) snprintf(wg, sizeof wg, "%u/%u", s->wg_active, s->wg_total);
    if (s->vrrp_valid) snprintf(vrrp, sizeof vrrp, "%u/%u", s->vrrp_master, s->vrrp_total);
    if (s->has_interfaces) snprintf(ifs, sizeof ifs, "%u/%u", s->if_up, s->if_total);
    if (s->swap_valid) fmt_used_pct(s->swap_total_kib, s->swap_free_kib, swap, sizeof swap);
    if (s->rootfs_valid)
        fmt_used_pct(s->rootfs_total_bytes, s->rootfs_available_bytes, root, sizeof root);

    cell_value(g, 256, COL1_LABEL_X, COL1_RIGHT, "CPU", cpu);
    cell_value(g, 256, COL2_LABEL_X, COL2_RIGHT, "LOAD 1m", l1);
    cell_value(g, 256, COL3_LABEL_X, COL3_RIGHT, "MEM", mem);
    cell_value(g, 256, COL4_LABEL_X, COL4_RIGHT, "RTMP", rtemp);
    cell_value(g, 271, COL1_LABEL_X, COL1_RIGHT, "UPTIME", uptime);
    cell_value(g, 271, COL2_LABEL_X, COL2_RIGHT, "CT", ct);
    cell_value(g, 271, COL3_LABEL_X, COL3_RIGHT, "SWAP", swap);
    cell_value(g, 271, COL4_LABEL_X, COL4_RIGHT, "ROOT", root);
    cell_value(g, 286, COL1_LABEL_X, COL1_RIGHT, "BGP", bgp);
    cell_value(g, 286, COL2_LABEL_X, COL2_RIGHT, "WG", wg);
    cell_value(g, 286, COL3_LABEL_X, COL3_RIGHT, "VRRP", vrrp);
    cell_value(g, 286, COL4_LABEL_X, COL4_RIGHT, "IF", ifs);
}
