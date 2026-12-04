// Helpers for the OpenAI / Gemini adapter tests (declared where used):
//   llmt_replay  - feeds a recorded stream (tests/data/<name>) through an adapter in pseudo-random chunk sizes
//   llmt_path    - JSON lookup by dotted path ("input.2.summary.0.text"; numbers index arrays)
#include "core/json.h"
#include "llm/provider.h"
#include "test.h"
#include <stdlib.h>
#include <string.h>

namespace {
struct Feed {
    const ProviderAdapter* a;
    void* state;
    StreamSink sink;
};
}  // namespace

static void on_sse(void* user, const SseEvent* ev) {
    Feed* f = (Feed*)user;
    f->a->stream_sse(f->state, ev, &f->sink);
}

// seed 0 = 1-byte chunks; `limit` < file size cuts the stream short (connection lost). Returns false when the
// fixture is missing. `acc` is initialized here.
bool llmt_replay(const ProviderAdapter* a, const char* name, u32 seed, StreamAccum* acc, u32 limit) {
    char path[512];
    u32 len = 0;
    char* data = test_read_file(test_data_path(name, path, sizeof(path)), &len);
    accum_init(acc);
    if (!data || !a) {
        free(data);
        return false;
    }
    if (limit < len) len = limit;
    Feed f = { a, calloc(1, a->stream_state_size), accum_sink(acc) };
    a->stream_init(f.state);
    SseParser p;
    sse_init(&p);
    u32 x = seed * 2654435761u + 12345u;
    for (u32 i = 0; i < len;) {
        x = x * 1103515245u + 12345u;
        u32 n = seed ? 1 + (x >> 16) % 97 : 1;
        if (n > len - i) n = len - i;
        sse_feed(&p, data + i, n, on_sse, &f);
        i += n;
    }
    sse_finish(&p, on_sse, &f);
    a->stream_end(f.state, &f.sink);
    a->stream_free(f.state);
    free(f.state);
    sse_free(&p);
    free(data);
    return true;
}

u32 llmt_path(const JsonDoc* d, const char* path) {
    u32 n = 0;
    while (*path && n != JSON_NONE) {
        char seg[64];
        u32 k = 0;
        while (*path && *path != '.' && k + 1 < sizeof(seg)) seg[k++] = *path++;
        seg[k] = 0;
        if (*path == '.') ++path;
        if (json_kind(d, n) == JSON_ARRAY && seg[0] >= '0' && seg[0] <= '9') {
            u32 idx = (u32)atoi(seg);
            u32 c = json_node(d, n)->first;
            while (c != JSON_NONE && idx--) c = d->nodes.data[c].next;
            n = c;
        } else {
            n = json_get(d, n, seg);
        }
    }
    return n;
}
