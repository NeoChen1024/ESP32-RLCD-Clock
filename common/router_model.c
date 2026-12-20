#include "router_model.h"
#include "cJSON.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- minimal JSON scanner: slice the sections we need before cJSON ---- */

typedef struct { const char *p, *end; } js_t;

static void js_ws(js_t *s)
{
    while (s->p < s->end && (*s->p == ' ' || *s->p == '\t' || *s->p == '\n' || *s->p == '\r')) s->p++;
}

static bool js_char(js_t *s, char c)
{
    js_ws(s);
    if (s->p < s->end && *s->p == c) { s->p++; return true; }
    return false;
}

static bool js_string_span(js_t *s, const char **content, size_t *len)
{
    js_ws(s);
    if (s->p >= s->end || *s->p != '"') return false;
    const char *start = ++s->p;
    while (s->p < s->end) {
        unsigned char c = (unsigned char)*s->p++;
        if (c == '"') {
            if (content) *content = start;
            if (len) *len = (size_t)(s->p - 1 - start);
            return true;
        }
        if (c == '\\') {
            if (s->p >= s->end) return false;
            s->p++;
        } else if (c < 0x20) {
            return false;
        }
    }
    return false;
}

static bool js_value_span(js_t *s, const char **start, size_t *len)
{
    js_ws(s);
    if (s->p >= s->end) return false;
    const char *begin = s->p;
    if (*s->p == '"') {
        if (!js_string_span(s, NULL, NULL)) return false;
    } else if (*s->p == '{' || *s->p == '[') {
        int depth = 0;
        while (s->p < s->end) {
            char c = *s->p;
            if (c == '"') {
                if (!js_string_span(s, NULL, NULL)) return false;
                continue;
            }
            s->p++;
            if (c == '{' || c == '[') depth++;
            else if (c == '}' || c == ']') {
                if (--depth == 0) break;
            }
        }
        if (depth != 0) return false;
    } else {
        while (s->p < s->end) {
            char c = *s->p;
            if (c == ',' || c == '}' || c == ']' || c == ' ' || c == '\t' || c == '\n' || c == '\r') break;
            s->p++;
        }
        if (s->p == begin) return false;
    }
    if (start) *start = begin;
    if (len) *len = (size_t)(s->p - begin);
    return true;
}

static bool key_is(const char *key, size_t len, const char *name)
{
    return strlen(name) == len && !memcmp(key, name, len);
}

static bool span_number(const char *span, size_t len, double *out)
{
    if (!len || len >= 48) return false;
    char buf[48];
    memcpy(buf, span, len);
    buf[len] = 0;
    char *end;
    errno = 0;
    double v = strtod(buf, &end);
    if (end != buf + len || errno == ERANGE) return false;
    *out = v;
    return true;
}

static bool span_integer(const char *span, size_t len, int *out)
{
    double v;
    if (!span_number(span, len, &v) || v != (int)v) return false;
    *out = (int)v;
    return true;
}

static bool span_string(const char *span, size_t len, char *out, size_t cap)
{
    cJSON *j = cJSON_ParseWithLength(span, len);
    bool ok = cJSON_IsString(j) && j->valuestring;
    if (ok && out && cap) snprintf(out, cap, "%s", j->valuestring);
    cJSON_Delete(j);
    return ok;
}

static bool num_item(const cJSON *object, const char *key, double *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(item)) return false;
    *out = item->valuedouble;
    return true;
}

/* ---- section parsers ---- */

static bool parse_wan(const cJSON *data, bool rated, router_snapshot_t *out)
{
    const cJSON *missing = cJSON_GetObjectItemCaseSensitive(data, "missing");
    const cJSON *no_rate = cJSON_GetObjectItemCaseSensitive(data, "no_rate");
    if (!cJSON_IsObject(data) || !cJSON_IsArray(missing) || !cJSON_IsArray(no_rate)) return false;
    out->has_wan = true;
    out->wan_incomplete = cJSON_GetArraySize(missing) > 0 || cJSON_GetArraySize(no_rate) > 0;
    double v;
    if (num_item(data, "rx_bytes", &v)) out->wan_rx_bytes = v;
    if (num_item(data, "tx_bytes", &v)) out->wan_tx_bytes = v;
    bool rx = num_item(data, "rx_bps", &out->wan_rx_bps);
    bool tx = num_item(data, "tx_bps", &out->wan_tx_bps);
    bool rxp = num_item(data, "rx_pps", &out->wan_rx_pps);
    bool txp = num_item(data, "tx_pps", &out->wan_tx_pps);
    out->wan_rated = rated && rx && tx && rxp && txp;
    return true;
}

static bool parse_system(const cJSON *data, router_snapshot_t *out)
{
    if (!cJSON_IsObject(data)) return false;
    out->has_system = true;
    double v;
    if (num_item(data, "cpu_percent", &v)) { out->cpu_percent = v; out->cpu_valid = true; }
    const cJSON *load = cJSON_GetObjectItemCaseSensitive(data, "load");
    if (cJSON_IsArray(load) && cJSON_GetArraySize(load) >= 3) {
        bool ok = true;
        for (int i = 0; i < 3; ++i) {
            const cJSON *item = cJSON_GetArrayItem(load, i);
            if (!cJSON_IsNumber(item)) { ok = false; break; }
            out->load[i] = item->valuedouble;
        }
        out->load_valid = ok;
    }
    const cJSON *mem = cJSON_GetObjectItemCaseSensitive(data, "memory");
    if (cJSON_IsObject(mem)) {
        if (num_item(mem, "total_kib", &out->mem_total_kib) &&
            num_item(mem, "available_kib", &out->mem_avail_kib) && out->mem_total_kib > 0)
            out->mem_valid = true;
        if (num_item(mem, "swap_total_kib", &out->swap_total_kib) &&
            num_item(mem, "swap_free_kib", &out->swap_free_kib))
            out->swap_valid = true;
    }
    if (num_item(data, "root_fs_total_bytes", &out->rootfs_total_bytes) &&
        num_item(data, "root_fs_available_bytes", &out->rootfs_available_bytes) &&
        out->rootfs_total_bytes > 0)
        out->rootfs_valid = true;
    if (num_item(data, "uptime_s", &v)) { out->uptime_s = v; out->uptime_valid = true; }
    const cJSON *temps = cJSON_GetObjectItemCaseSensitive(data, "temperatures");
    if (cJSON_IsArray(temps)) {
        const cJSON *item;
        cJSON_ArrayForEach(item, temps) {
            double c;
            if (cJSON_IsObject(item) && num_item(item, "celsius", &c) &&
                (!out->temp_valid || c > out->temp_max_c)) {
                out->temp_max_c = c;
                out->temp_valid = true;
            }
        }
    }
    if (num_item(data, "conntrack_count", &v)) {
        out->conntrack_count = v;
        out->conntrack_valid = true;
        double max;
        if (num_item(data, "conntrack_max", &max)) out->conntrack_max = max;
    }
    return true;
}

static bool parse_interfaces(const cJSON *data, router_snapshot_t *out)
{
    if (!cJSON_IsArray(data)) return false;
    out->has_interfaces = true;
    const cJSON *item;
    cJSON_ArrayForEach(item, data) {
        if (!cJSON_IsObject(item)) continue;
        out->if_total++;
        const cJSON *up = cJSON_GetObjectItemCaseSensitive(item, "up");
        const cJSON *oper = cJSON_GetObjectItemCaseSensitive(item, "oper");
        const cJSON *lower = cJSON_GetObjectItemCaseSensitive(item, "lower_up");
        bool up_admin = cJSON_IsTrue(up);
        bool up_oper = cJSON_IsString(oper) && oper->valuestring &&
                       (!strcmp(oper->valuestring, "up") ||
                        (!strcmp(oper->valuestring, "unknown") && cJSON_IsTrue(lower)));
        if (up_admin && up_oper) out->if_up++;
    }
    return true;
}

static bool parse_frr(const cJSON *data, router_snapshot_t *out)
{
    if (!cJSON_IsObject(data)) return false;
    const cJSON *bgp = cJSON_GetObjectItemCaseSensitive(data, "bgp");
    if (!cJSON_IsArray(bgp)) return false;
    out->bgp_valid = true;
    const cJSON *peer;
    cJSON_ArrayForEach(peer, bgp) {
        if (!cJSON_IsObject(peer)) continue;
        out->bgp_total++;
        const cJSON *state = cJSON_GetObjectItemCaseSensitive(peer, "state");
        if (cJSON_IsString(state) && state->valuestring && !strcmp(state->valuestring, "Established"))
            out->bgp_established++;
    }
    return true;
}

static bool parse_wireguard(const cJSON *data, router_snapshot_t *out)
{
    if (!cJSON_IsObject(data)) return false;
    const cJSON *error = cJSON_GetObjectItemCaseSensitive(data, "error");
    if (cJSON_IsString(error) && error->valuestring && error->valuestring[0]) return false;
    const cJSON *devices = cJSON_GetObjectItemCaseSensitive(data, "devices");
    if (!cJSON_IsArray(devices)) return false;
    out->wg_valid = true;
    double now_s = (double)out->time_ms / 1000.0;
    const cJSON *device;
    cJSON_ArrayForEach(device, devices) {
        if (!cJSON_IsObject(device)) continue;
        const cJSON *peers = cJSON_GetObjectItemCaseSensitive(device, "peers");
        if (!cJSON_IsArray(peers)) continue;
        const cJSON *peer;
        cJSON_ArrayForEach(peer, peers) {
            if (!cJSON_IsObject(peer)) continue;
            out->wg_total++;
            double handshake;
            if (out->time_ms && num_item(peer, "latest_handshake_s", &handshake) &&
                now_s - handshake <= 180.0)
                out->wg_active++;
        }
    }
    return true;
}

static bool parse_vrrp(const cJSON *data, router_snapshot_t *out)
{
    if (!cJSON_IsArray(data)) return false;
    out->vrrp_valid = true;
    const cJSON *item;
    cJSON_ArrayForEach(item, data) {
        if (!cJSON_IsObject(item)) continue;
        out->vrrp_total++;
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "master")))
            out->vrrp_master++;
    }
    return true;
}

static bool parse_sections(js_t *s, router_snapshot_t *out)
{
    if (!js_char(s, '{')) return false;
    js_ws(s);
    if (s->p < s->end && *s->p == '}') { s->p++; return true; }
    for (;;) {
        const char *name;
        size_t name_len;
        if (!js_string_span(s, &name, &name_len) || !js_char(s, ':')) return false;
        if (!js_char(s, '{')) return false;
        bool has_schema = false, has_data = false, rated = false;
        int schema = 0;
        const char *data_span = NULL;
        size_t data_len = 0;
        js_ws(s);
        if (s->p < s->end && *s->p == '}') {
            s->p++;
        } else {
            for (;;) {
                const char *key;
                size_t key_len;
                if (!js_string_span(s, &key, &key_len) || !js_char(s, ':')) return false;
                const char *val;
                size_t val_len;
                if (!js_value_span(s, &val, &val_len)) return false;
                if (key_is(key, key_len, "schema")) {
                    has_schema = span_integer(val, val_len, &schema);
                } else if (key_is(key, key_len, "data")) {
                    has_data = true;
                    data_span = val;
                    data_len = val_len;
                } else if (key_is(key, key_len, "interval_ms")) {
                    rated = !(val_len == 4 && !memcmp(val, "null", 4));
                }
                js_ws(s);
                if (s->p < s->end && *s->p == ',') { s->p++; continue; }
                if (js_char(s, '}')) break;
                return false;
            }
        }
        if (has_schema && schema == 1 && has_data) {
            cJSON *data = cJSON_ParseWithLength(data_span, data_len);
            if (data) {
                if (key_is(name, name_len, "wan")) parse_wan(data, rated, out);
                else if (key_is(name, name_len, "system")) parse_system(data, out);
                else if (key_is(name, name_len, "interfaces")) parse_interfaces(data, out);
                else if (key_is(name, name_len, "frr")) parse_frr(data, out);
                else if (key_is(name, name_len, "wireguard")) parse_wireguard(data, out);
                else if (key_is(name, name_len, "vrrp")) parse_vrrp(data, out);
                cJSON_Delete(data);
            }
        }
        js_ws(s);
        if (s->p < s->end && *s->p == ',') { s->p++; continue; }
        if (js_char(s, '}')) return true;
        return false;
    }
}

void router_snapshot_init(router_snapshot_t *out)
{
    memset(out, 0, sizeof *out);
}

bool router_snapshot_parse(const char *json, size_t len, router_snapshot_t *out)
{
    if (!json || !len || !out) return false;
    router_snapshot_t tmp;
    router_snapshot_init(&tmp);
    js_t s = { .p = json, .end = json + len };
    if (!js_char(&s, '{')) return false;
    js_ws(&s);
    if (s.p < s.end && *s.p == '}') return false;
    bool have_v = false, have_sections = false;
    const char *sections_start = NULL;
    size_t sections_len = 0;
    for (;;) {
        const char *key;
        size_t key_len;
        if (!js_string_span(&s, &key, &key_len) || !js_char(&s, ':')) return false;
        if (key_is(key, key_len, "v")) {
            const char *val;
            size_t val_len;
            if (!js_value_span(&s, &val, &val_len)) return false;
            double v;
            if (!span_number(val, val_len, &v) || v != 1.0) return false;
            have_v = true;
        } else if (key_is(key, key_len, "sections")) {
            const char *val;
            size_t val_len;
            if (!js_value_span(&s, &val, &val_len)) return false;
            sections_start = val;
            sections_len = val_len;
            have_sections = true;
        } else if (key_is(key, key_len, "host")) {
            const char *val;
            size_t val_len;
            if (!js_value_span(&s, &val, &val_len)) return false;
            if (!(val_len == 4 && !memcmp(val, "null", 4))) {
                if (!span_string(val, val_len, tmp.host, sizeof tmp.host)) return false;
            }
        } else if (key_is(key, key_len, "time_ms")) {
            const char *val;
            size_t val_len;
            if (!js_value_span(&s, &val, &val_len)) return false;
            double v;
            if (!span_number(val, val_len, &v) || v < 0) return false;
            tmp.time_ms = (uint64_t)v;
        } else if (!js_value_span(&s, NULL, NULL)) {
            return false;
        }
        js_ws(&s);
        if (s.p < s.end && *s.p == ',') { s.p++; continue; }
        if (js_char(&s, '}')) break;
        return false;
    }
    js_ws(&s);
    if (s.p != s.end || !have_v || !have_sections) return false;
    js_t sections = { .p = sections_start, .end = sections_start + sections_len };
    if (!parse_sections(&sections, &tmp)) return false;
    tmp.valid = true;
    *out = tmp;
    return true;
}

bool router_url_valid(const char *url)
{
    if (!url || strncmp(url, "http://", 7)) return false;
    const char *p = url + 7;
    const char *host_start = p;
    size_t host = 0;
    while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
           (*p >= '0' && *p <= '9') || *p == '.' || *p == '-') {
        p++;
        host++;
    }
    if (!host || host_start[0] == '.' || host_start[0] == '-' ||
        p[-1] == '.' || p[-1] == '-') return false;
    if (*p == ':') {
        p++;
        if (*p < '0' || *p > '9') return false;
        long port = 0;
        while (*p >= '0' && *p <= '9') {
            port = port * 10 + (*p++ - '0');
            if (port > 65535) return false;
        }
        if (port < 1) return false;
    }
    if (*p == '/' && p[1] == 0) return true;
    return *p == 0;
}

void router_history_clear(router_history_t *h)
{
    memset(h, 0, sizeof *h);
}

void router_history_push(router_history_t *h, double rx_bps, double tx_bps)
{
    unsigned slot;
    if (h->count < ROUTER_HISTORY_MAX) {
        slot = h->count++;
    } else {
        slot = h->head;
        h->head = (uint16_t)((h->head + 1) % ROUTER_HISTORY_MAX);
    }
    h->rx[slot] = (float)rx_bps;
    h->tx[slot] = (float)tx_bps;
}

void router_history_get(const router_history_t *h, unsigned i, double *rx_bps, double *tx_bps)
{
    unsigned slot = (h->head + i) % ROUTER_HISTORY_MAX;
    if (rx_bps) *rx_bps = h->rx[slot];
    if (tx_bps) *tx_bps = h->tx[slot];
}
