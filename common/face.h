#ifndef RLCD_FACE_H
#define RLCD_FACE_H

#include <stdbool.h>
#include <string.h>

/* Instrument faces selected by config ("face"), the CLI, or the host
 * simulator. The clock face is the original time-scale instrument; the
 * router face shows a RouterDebian dashboard snapshot stream. */
typedef enum {
    RLCD_FACE_CLOCK = 0,
    RLCD_FACE_ROUTER,
} rlcd_face_t;

static inline const char *rlcd_face_name(rlcd_face_t face)
{
    return face == RLCD_FACE_ROUTER ? "router" : "clock";
}

static inline bool rlcd_face_parse(const char *text, rlcd_face_t *out)
{
    if (!text || !out) return false;
    if (!strcmp(text, "clock")) { *out = RLCD_FACE_CLOCK; return true; }
    if (!strcmp(text, "router")) { *out = RLCD_FACE_ROUTER; return true; }
    return false;
}

#endif
