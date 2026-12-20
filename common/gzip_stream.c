#include "gzip_stream.h"
#include <string.h>

bool gzip_inflater_init(gzip_inflater_t *g)
{
    if (!g) return false;
    memset(g, 0, sizeof *g);
    int ret = inflateInit2(&g->z, 16 + MAX_WBITS);
    if (ret != Z_OK) {
        memset(g, 0, sizeof *g);
        return false;
    }
    g->initialized = true;
    return true;
}

void gzip_inflater_free(gzip_inflater_t *g)
{
    if (!g) return;
    if (g->initialized) inflateEnd(&g->z);
    memset(g, 0, sizeof *g);
}

bool gzip_inflater_feed(gzip_inflater_t *g, const uint8_t *data, size_t len,
                        gzip_sink_fn sink, void *context)
{
    if (!g || !g->initialized || !sink) return false;
    if (g->finished || !len) return true;
    g->z.next_in = (Bytef *)data;
    g->z.avail_in = (uInt)len;
    uint8_t out[512];
    for (;;) {
        g->z.next_out = out;
        g->z.avail_out = (uInt)sizeof out;
        int ret = inflate(&g->z, Z_SYNC_FLUSH);
        size_t produced = sizeof out - g->z.avail_out;
        if (ret == Z_STREAM_END) {
            if (produced && !sink(out, produced, context)) return false;
            g->finished = true;
            return true;
        }
        if (ret != Z_OK && ret != Z_BUF_ERROR) return false;
        if (produced && !sink(out, produced, context)) return false;
        if (g->z.avail_in == 0 && g->z.avail_out > 0) break;
        if (produced == 0 && ret == Z_BUF_ERROR) break;
    }
    return true;
}
