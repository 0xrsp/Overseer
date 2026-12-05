// One provider request: HTTP (WinHTTP async) or the replay transport → SSE parser → adapter → s->live.
#include "agent/loop_internal.h"
#include "agent/replay.h"
#include "core/json.h"
#include "net/http.h"
#include "agent/ratelimit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 ERR_BODY_MAX = 64 * 1024;
constexpr f64 RETRY_AFTER_MAX = 120.0;

struct Feed {
    AgentSession* s;
    StreamAccum* accum;             // target
    bool live;                      // accum is s->live (UI-visible: lock + wake)
    const ProviderAdapter* ad;
    void* state;
    SseParser sse;
    StreamSink sink;
    u32 status;
    Vec<char> err_body;
    char retry_after[32], retry_after_ms[32];
    RateLimits limits;
    bool have_limits;
    HttpResult res;
    HANDLE done;
};

void on_stream_event(void* user, const StreamEvent* ev) {
    Feed* f = (Feed*)user;
    if (!f->live) {
        accum_on_event(f->accum, ev);
        return;
    }
    AgentSession* s = f->s;
    AcquireSRWLockExclusive(&s->lock);
    accum_on_event(f->accum, ev);
    ReleaseSRWLockExclusive(&s->lock);
    loop_wake(s, false);
}

void on_sse(void* user, const SseEvent* ev) {
    Feed* f = (Feed*)user;
    f->ad->stream_sse(f->state, ev, &f->sink);
}

bool ok_status(u32 status) { return status >= 200 && status < 300; }

void h_response(void* user, u32 status, const char* headers) {
    Feed* f = (Feed*)user;
    f->status = status;
    if (headers) {
        http_header_get(headers, "retry-after", f->retry_after, sizeof(f->retry_after));
        http_header_get(headers, "retry-after-ms", f->retry_after_ms, sizeof(f->retry_after_ms));
        f->have_limits = ratelimit_parse(headers, tr_now_ms(), &f->limits);
    }
}

// Rate limits of this response → the (root) session's status and the per-account table.
void store_limits(Feed* f) {
    if (!f->have_limits) return;
    AgentSession* r = loop_root(f->s);
    AcquireSRWLockExclusive(&r->lock);
    ratelimit_merge(&r->status.limits, &f->limits);
    ReleaseSRWLockExclusive(&r->lock);
    ratelimit_store(f->s->cur.account.id, &f->limits);
    loop_wake(r, false);
}

void h_data(void* user, const char* bytes, u32 len) {
    Feed* f = (Feed*)user;
    if (ok_status(f->status)) {
        sse_feed(&f->sse, bytes, len, on_sse, f);
    } else if (f->err_body.count < ERR_BODY_MAX) {
        const u32 room = ERR_BODY_MAX - f->err_body.count;
        buf_append(&f->err_body, bytes, len < room ? len : room);
    }
}

void h_done(void* user, const HttpResult* r) {
    Feed* f = (Feed*)user;
    f->res = *r;
    SetEvent(f->done);
}

f64 parse_retry_after(const Feed* f) {
    f64 v = 0;
    if (f->retry_after_ms[0]) {
        v = atof(f->retry_after_ms) / 1000.0;
    } else if (f->retry_after[0]) {
        bool digits = true;
        for (const char* c = f->retry_after; *c; ++c) digits &= (*c >= '0' && *c <= '9') || *c == '.';
        if (digits) v = atof(f->retry_after);
    }
    if (!(v > 0)) return 0;
    return v > RETRY_AFTER_MAX ? RETRY_AFTER_MAX : v;
}

void end_stream(Feed* f) {
    sse_finish(&f->sse, on_sse, f);
    f->ad->stream_end(f->state, &f->sink);
}

// Classifies a finished 2xx stream from what the accumulator saw.
void classify_stream(const Feed* f, bool transport_error, ReqResult* out) {
    const AgentSession* s = f->s;
    const StreamAccum* a = f->accum;
    if (s->cancel) { out->outcome = RO_CANCELLED; return; }
    if (a->error) {
        out->outcome = a->retryable || transport_error ? RO_RETRY : RO_ERROR;
        snprintf(out->error, sizeof(out->error), "%s", a->error_msg[0] ? a->error_msg : "the response stream failed");
        return;
    }
    out->outcome = RO_OK;
}

void run_http(Feed* f, const ReqSpec* rq, ReqResult* out) {
    AgentSession* s = f->s;
    f->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!f->done) {
        out->outcome = RO_ERROR;
        snprintf(out->error, sizeof(out->error), "can't create an event");
        return;
    }
    HttpRequest req = {};
    req.method = "POST";
    req.url = rq->url;
    req.headers = rq->headers;
    req.body = rq->body;
    req.body_len = rq->body_len;
    HttpHandlers h = { f, h_response, h_data, h_done };
    HttpCall* c = http_start(&req, &h);
    if (!c) {
        CloseHandle(f->done);
        out->outcome = RO_ERROR;
        snprintf(out->error, sizeof(out->error), "out of memory");
        return;
    }
    EnterCriticalSection(&s->call_cs);
    s->call = c;
    LeaveCriticalSection(&s->call_cs);
    if (s->cancel) http_cancel(c);
    for (;;) {
        const DWORD r = WaitForSingleObject(f->done, 16);
        loop_wake_flush(s);
        if (r == WAIT_OBJECT_0) break;
    }
    EnterCriticalSection(&s->call_cs);
    s->call = nullptr;
    LeaveCriticalSection(&s->call_cs);
    http_release(c);
    CloseHandle(f->done);

    const HttpResult* r = &f->res;
    out->http_status = f->status;
    store_limits(f);
    if (s->cancel || r->cancelled) { out->outcome = RO_CANCELLED; return; }
    out->retry_after = parse_retry_after(f);
    if (ok_status(f->status)) {
        end_stream(f);
        classify_stream(f, r->win32_error != 0 || r->timed_out, out);
        http_redact_secrets(out->error, rq->headers);   // stream errors may quote raw server text
        return;
    }
    if (!f->status) {       // no response: connection / TLS / timeout problems are worth retrying
        out->outcome = RO_RETRY;
        if (r->timed_out) snprintf(out->error, sizeof(out->error), "the request timed out");
        else if (r->error[0]) snprintf(out->error, sizeof(out->error), "%s", r->error);
        else http_error_text(r->win32_error, out->error, sizeof(out->error));
        return;
    }
    bool retryable = false;
    f->ad->parse_error(f->status, f->err_body.data ? f->err_body.data : "", f->err_body.count, out->error, sizeof(out->error),
                       &retryable);
    if (!out->error[0]) snprintf(out->error, sizeof(out->error), "HTTP %u", f->status);
    http_redact_secrets(out->error, rq->headers);   // a gateway may echo the key back; the error lands in the transcript
    out->outcome = retryable ? RO_RETRY : RO_ERROR;
}

void run_replay(Feed* f, const Vec<char>* data, ReqResult* out) {
    AgentSession* s = f->s;
    for (u32 off = 0; off < data->count && !s->cancel;) {
        const u32 n = data->count - off < REPLAY_CHUNK ? data->count - off : REPLAY_CHUNK;
        sse_feed(&f->sse, data->data + off, n, on_sse, f);
        off += n;
        if (off < data->count && loop_wait_cancel(s, REPLAY_GAP_MS)) break;
        loop_wake_flush(s);
    }
    if (s->cancel) { out->outcome = RO_CANCELLED; return; }
    end_stream(f);
    classify_stream(f, false, out);
}

}  // namespace

void loop_live_reset(AgentSession* s) {
    AcquireSRWLockExclusive(&s->lock);
    accum_free(s->live);
    accum_init(s->live);
    s->live_active = true;
    ReleaseSRWLockExclusive(&s->lock);
}

void loop_request(AgentSession* s, const ReqSpec* rq, ReqResult* out) {
    *out = {};
    Feed f = {};
    f.s = s;
    f.live = !rq->accum || rq->accum == s->live;
    f.accum = f.live ? s->live : rq->accum;
    if (f.live) {
        loop_live_reset(s);
    } else {
        accum_free(f.accum);
        accum_init(f.accum);
    }
    f.ad = rq->ad;
    Vec<char> recording = {};
    if (rq->replay_dir) {
        if (!replay_load(rq->replay_dir, rq->replay_n, &recording, out->error, sizeof(out->error))) {
            out->outcome = RO_ERROR;
            vec_free(&recording);
            return;
        }
        const u8 prov = replay_sniff(recording.data, recording.count);
        if (prov != PROV_NONE && prov != f.ad->provider && provider_adapter(prov)) f.ad = provider_adapter(prov);
    }
    f.state = calloc(1, f.ad->stream_state_size ? f.ad->stream_state_size : 1);
    if (!f.state) {
        out->outcome = RO_ERROR;
        snprintf(out->error, sizeof(out->error), "out of memory");
        vec_free(&recording);
        return;
    }
    f.ad->stream_init(f.state);
    sse_init(&f.sse);
    f.sink = StreamSink{ &f, on_stream_event };
    if (rq->replay_dir) run_replay(&f, &recording, out);
    else run_http(&f, rq, out);
    f.ad->stream_free(f.state);
    free(f.state);
    sse_free(&f.sse);
    vec_free(&f.err_body);
    vec_free(&recording);
    loop_wake(s, true);
}
