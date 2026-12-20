#ifndef RLCD_ROUTER_MODEL_H
#define RLCD_ROUTER_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * RouterDebian dashboard face model. The dashboard serves a snapshot envelope
 * (contract v1) on its /events Server-Sent Events stream. Only the sections
 * that fit the face are kept: wan, system, interfaces (summary) and the
 * collector summaries frr, wireguard and vrrp. Unknown sections, newer section
 * schemas and absent sections are ignored, as the dashboard contract requires.
 */

#define ROUTER_HOST_MAX 40
#define ROUTER_ERROR_MAX 48
#define ROUTER_URL_MAX 96
#define ROUTER_HISTORY_MAX 300

typedef struct {
    bool valid;
    char host[ROUTER_HOST_MAX];
    uint64_t time_ms;

    /* wan: rx/tx rates and totals; rated is false when interval_ms is null */
    bool has_wan;
    bool wan_rated;
    bool wan_incomplete;          /* missing or no_rate interface names */
    double wan_rx_bps, wan_tx_bps, wan_rx_pps, wan_tx_pps;
    double wan_rx_bytes, wan_tx_bytes;

    /* system: values that are null or absent keep their valid flag false */
    bool has_system;
    bool cpu_valid;
    double cpu_percent;
    bool load_valid;
    double load[3];
    bool mem_valid;
    double mem_total_kib, mem_avail_kib;
    bool swap_valid;
    double swap_total_kib, swap_free_kib;
    bool rootfs_valid;
    double rootfs_total_bytes, rootfs_available_bytes;
    bool uptime_valid;
    double uptime_s;
    bool temp_valid;
    double temp_max_c;
    bool conntrack_valid;
    double conntrack_count, conntrack_max;

    /* interfaces: summary only */
    bool has_interfaces;
    unsigned if_total, if_up;

    /* collector summaries: up/total style counters */
    bool bgp_valid;
    unsigned bgp_established, bgp_total;
    bool wg_valid;
    unsigned wg_active, wg_total;  /* handshake within 180 s of time_ms */
    bool vrrp_valid;
    unsigned vrrp_master, vrrp_total;
} router_snapshot_t;

typedef struct {
    float rx[ROUTER_HISTORY_MAX];
    float tx[ROUTER_HISTORY_MAX];
    uint16_t count;               /* valid samples, <= ROUTER_HISTORY_MAX */
    uint16_t head;                /* oldest sample when full */
} router_history_t;

typedef struct {
    bool configured;              /* dashboard_url is set */
    bool connected;               /* SSE connection is open */
    uint32_t age_s;               /* seconds since last snapshot; 0 if none */
    char url[ROUTER_URL_MAX];
    char error[ROUTER_ERROR_MAX]; /* "" when no error */
} router_link_t;

typedef struct {
    router_snapshot_t snapshot;
    router_history_t history;
    router_link_t link;
} router_view_t;

void router_snapshot_init(router_snapshot_t *out);
/* Parse one RouterDebian snapshot (envelope v1). Returns false when the
 * envelope is not valid; sections that are absent, newer than schema 1 or
 * malformed are left out without failing the snapshot. */
bool router_snapshot_parse(const char *json, size_t len, router_snapshot_t *out);

/* Dashboard base URL: http://host[:port] with optional trailing slash. */
bool router_url_valid(const char *url);

void router_history_clear(router_history_t *h);
void router_history_push(router_history_t *h, double rx_bps, double tx_bps);
/* i = 0 is the oldest retained sample, count-1 the newest. */
void router_history_get(const router_history_t *h, unsigned i, double *rx_bps, double *tx_bps);

#endif
