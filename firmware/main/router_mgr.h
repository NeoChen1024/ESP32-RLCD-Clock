#ifndef RLCD_FW_ROUTER_MGR_H
#define RLCD_FW_ROUTER_MGR_H

#include <stdbool.h>
#include "router_model.h"

/*
 * RouterDebian dashboard stream client. Holds one SSE connection to
 * <dashboard_url>/events while Wi-Fi is connected and updates the router
 * face model and WAN rate history with each snapshot (the dashboard's own
 * sampling interval, normally 1 Hz). The task reconnects with backoff and
 * reconnects immediately when the configured URL changes.
 */

bool router_mgr_start(void);
/* Base URL "http://host[:port]" or NULL/empty to stop streaming. */
void router_mgr_set_url(const char *url);
/* Copy the latest snapshot, history and link state for rendering. */
void router_mgr_get_view(router_view_t *out);

typedef struct {
    bool configured;
    bool connected;
    bool has_snapshot;
    uint32_t age_s;
    char url[ROUTER_URL_MAX];
    char host[ROUTER_HOST_MAX];
    char error[ROUTER_ERROR_MAX];
} router_mgr_status_t;

void router_mgr_status(router_mgr_status_t *out);

#endif
