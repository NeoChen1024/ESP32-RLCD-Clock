#ifndef RLCD_GZIP_STREAM_H
#define RLCD_GZIP_STREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <zlib.h>

/*
 * Streaming gzip decompressor for the RouterDebian dashboard event stream.
 * The dashboard sends one gzip header and then, for each snapshot, a raw
 * deflate part ended by a sync flush (no gzip trailer, because the stream
 * stays open). The inflater keeps the deflate state across parts and passes
 * every decompressed byte to a sink callback.
 */

typedef bool (*gzip_sink_fn)(const uint8_t *data, size_t len, void *context);

typedef struct {
    z_stream z;
    bool initialized;
    bool finished;
} gzip_inflater_t;

/* Start a gzip (RFC 1952) inflater. Returns false on allocation failure. */
bool gzip_inflater_init(gzip_inflater_t *g);
void gzip_inflater_free(gzip_inflater_t *g);
/* Decode compressed bytes. The sink returns false to stop with an error.
 * Returns false when the stream is corrupt or the sink stops. */
bool gzip_inflater_feed(gzip_inflater_t *g, const uint8_t *data, size_t len,
                        gzip_sink_fn sink, void *context);

#endif
