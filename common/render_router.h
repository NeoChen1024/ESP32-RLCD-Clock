#ifndef RLCD_RENDER_ROUTER_H
#define RLCD_RENDER_ROUTER_H

#include "u8g2.h"
#include "router_model.h"
#include "time_model.h"

/* Draw the RouterDebian dashboard face into the u8g2 buffer. Does NOT call
 * sendBuffer. Uses the same fonts and geometry as the clock face so the host
 * simulator and the panel render identical pixels. clock supplies local time
 * for the top center header and its time state masks the time when INVALID. */
void render_router_face(u8g2_t *g, const router_view_t *v, const clock_model_t *clock);

#endif
