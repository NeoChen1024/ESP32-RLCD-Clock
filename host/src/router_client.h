#ifndef RLCD_HOST_ROUTER_CLIENT_H
#define RLCD_HOST_ROUTER_CLIENT_H

#include <stdbool.h>
#include "router_model.h"

/*
 * Host simulator RouterDebian dashboard client: one HTTP SSE connection to
 * <url>/events with optional gzip decompression, mirroring the firmware
 * router manager. The newest snapshot and WAN history are copied under a
 * mutex for the render loop.
 */

bool host_router_client_start(const char *url);
void host_router_client_get(router_view_t *out);
void host_router_client_stop(void);

#endif
