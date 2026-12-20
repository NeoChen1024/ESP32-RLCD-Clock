#include "gzip_stream.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <zlib.h>

static const uint8_t gzip_header[10] = {0x1f, 0x8b, 0x08, 0, 0, 0, 0, 0, 0, 0xff};

typedef struct {
    char data[4096];
    size_t len;
} capture_t;

static bool capture_sink(const uint8_t *data, size_t len, void *context)
{
    capture_t *c = context;
    assert(c->len + len <= sizeof c->data);
    memcpy(c->data + c->len, data, len);
    c->len += len;
    return true;
}

/* One RouterDebian part: a fresh raw-deflate compressor with a sync flush,
 * without the final-block bit or a gzip trailer. */
static size_t raw_part(const char *message, uint8_t *out, size_t cap)
{
    z_stream z;
    memset(&z, 0, sizeof z);
    assert(deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                        Z_DEFAULT_STRATEGY) == Z_OK);
    z.next_in = (Bytef *)message;
    z.avail_in = (uInt)strlen(message);
    z.next_out = out;
    z.avail_out = (uInt)cap;
    assert(deflate(&z, Z_SYNC_FLUSH) == Z_OK);
    size_t used = cap - z.avail_out;
    deflateEnd(&z);
    return used;
}

static size_t standard_gzip(const char *message, uint8_t *out, size_t cap)
{
    z_stream z;
    memset(&z, 0, sizeof z);
    assert(deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 16 + MAX_WBITS, 8,
                        Z_DEFAULT_STRATEGY) == Z_OK);
    z.next_in = (Bytef *)message;
    z.avail_in = (uInt)strlen(message);
    z.next_out = out;
    z.avail_out = (uInt)cap;
    assert(deflate(&z, Z_FINISH) == Z_STREAM_END);
    size_t used = cap - z.avail_out;
    deflateEnd(&z);
    return used;
}

static void decode_chunked(const uint8_t *stream, size_t len, size_t chunk, capture_t *out)
{
    gzip_inflater_t g;
    assert(gzip_inflater_init(&g));
    for (size_t i = 0; i < len; i += chunk) {
        size_t n = len - i < chunk ? len - i : chunk;
        assert(gzip_inflater_feed(&g, stream + i, n, capture_sink, out));
    }
    gzip_inflater_free(&g);
}

int main(void)
{
    static const char *const messages[] = {
        "data: {\"v\":1,\"host\":\"router\",\"sections\":{\"wan\":{\"schema\":1}}}\n\n",
        "data: {\"v\":1,\"host\":\"router\",\"pad\":\"xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\"}\n\n",
        ": keepalive\n\n",
    };
    char expected[1024] = "";
    for (size_t i = 0; i < sizeof messages / sizeof messages[0]; ++i) strcat(expected, messages[i]);

    /* RouterDebian format: one gzip header, then independent sync-flushed
     * deflate parts with no trailer. Any chunking must decode to the same text. */
    uint8_t stream[4096];
    size_t stream_len = 0;
    memcpy(stream, gzip_header, sizeof gzip_header);
    stream_len = sizeof gzip_header;
    for (size_t i = 0; i < sizeof messages / sizeof messages[0]; ++i) {
        size_t n = raw_part(messages[i], stream + stream_len, sizeof stream - stream_len);
        assert(n > 0);
        stream_len += n;
    }
    static const size_t chunks[] = {1, 2, 7, 31, 512, 4096};
    for (size_t i = 0; i < sizeof chunks / sizeof chunks[0]; ++i) {
        capture_t got = {0};
        decode_chunked(stream, stream_len, chunks[i], &got);
        assert(got.len == strlen(expected));
        assert(!memcmp(got.data, expected, got.len));
    }

    /* Standard gzip with final block and trailer also ends cleanly. */
    uint8_t gz[2048];
    size_t gz_len = standard_gzip(expected, gz, sizeof gz);
    capture_t got = {0};
    decode_chunked(gz, gz_len, 5, &got);
    assert(got.len == strlen(expected) && !memcmp(got.data, expected, got.len));

    /* A corrupt gzip header fails instead of passing garbage. */
    uint8_t bad[sizeof gzip_header];
    memcpy(bad, gzip_header, sizeof bad);
    bad[0] = 0;
    gzip_inflater_t g;
    assert(gzip_inflater_init(&g));
    capture_t ignored = {0};
    assert(!gzip_inflater_feed(&g, bad, sizeof bad, capture_sink, &ignored));
    gzip_inflater_free(&g);

    puts("gzip streaming header, sync-flushed parts and chunking OK");
    return 0;
}
