#include "render.h"

#include "model.h"
#include "render_faces.h"
#include "render_router.h"
#include "router_mgr.h"
#include "time_model.h"

/*
 * Face renderer: fill the platform model, then draw the shared single face.
 * The u8g2 draw calls are identical to the host simulator (render_faces.c is
 * compiled verbatim from host/src/), so the panel and host screenshots match.
 */

void render_frame(u8g2_t *g)
{
    clock_model_t m;
    time_model_now(&m);
    if (model_face_get(NULL) == RLCD_FACE_ROUTER) {
        static router_view_t view;
        router_mgr_get_view(&view);
        render_router_face(g, &view, &m);
        return;
    }
    render_face(g, &m);
}
