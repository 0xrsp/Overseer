// Demo transcript + fake live stream (app/demo_transcript.h). Content exercises every renderer path: headings,
// nested / task lists, a table, code in several languages, thinking, tool calls with results (one an error),
// a notice, attachments and a long message.
#include "app/demo_transcript.h"
#include "app/app.h"
#include "app/chat_view.h"
#include "core/timer.h"
#include "llm/stream.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static Transcript s_tr;
static bool s_built;

static const char FILE_SRC[] =
    "// net/http.cpp (excerpt)\n"
    "HttpResult http_send(HttpClient* c, const HttpRequest* req) {\n"
    "    HttpResult r = {};\n"
    "    if (!open_request(c, req, &r)) return r;\n"
    "    if (!WinHttpSendRequest(r.handle, nullptr, 0, nullptr, 0, 0, 0)) {\n"
    "        r.error = GetLastError();\n"
    "        return r;\n"
    "    }\n"
    "    read_response(&r);\n"
    "    return r;   // 429 / 503 are returned as-is\n"
    "}\n";

static const char FINAL_REPLY[] =
    "## Retries with backoff\n"
    "\n"
    "`http_send` now retries **transient** failures with exponential backoff and jitter. Requests that already "
    "streamed bytes to the caller are *never* retried, so an SSE reply can't be duplicated.\n"
    "\n"
    "### What changed\n"
    "\n"
    "1. A retry loop around `send_once` in `net/http.cpp`:\n"
    "   - retries `429`, `500`, `502`, `503`, `504` and connection resets\n"
    "   - honours `Retry-After` (seconds or an HTTP date), capped at 60 s\n"
    "   - stops early when the request was cancelled\n"
    "2. New fields on `HttpClient` with defaults that match the previous behaviour for non-idempotent calls.\n"
    "3. Unit tests with a fake transport (no network).\n"
    "\n"
    "| Setting | Default | Notes |\n"
    "|:--|--:|:-:|\n"
    "| `max_attempts` | 4 | includes the first try |\n"
    "| `base_delay_ms` | 250 | doubled per attempt |\n"
    "| `max_delay_ms` | 8000 | upper bound per wait |\n"
    "| `jitter` | 0.2 | \xC2\xB1 fraction of the delay |\n"
    "\n"
    "```cpp\n"
    "static u32 backoff_ms(const HttpClient* c, u32 attempt, u32 retry_after_ms) {\n"
    "    if (retry_after_ms) return retry_after_ms < 60000 ? retry_after_ms : 60000;\n"
    "    u64 d = (u64)c->base_delay_ms << (attempt < 16 ? attempt : 16);   // 250, 500, 1000, ...\n"
    "    if (d > c->max_delay_ms) d = c->max_delay_ms;\n"
    "    const f64 j = 1.0 + c->jitter * (rand01() * 2.0 - 1.0);\n"
    "    return (u32)(d * j);\n"
    "}\n"
    "```\n"
    "\n"
    "To try it against a local server that fails on purpose:\n"
    "\n"
    "```python\n"
    "from http.server import BaseHTTPRequestHandler, HTTPServer\n"
    "\n"
    "class Flaky(BaseHTTPRequestHandler):\n"
    "    count = 0\n"
    "    def do_GET(self):\n"
    "        Flaky.count += 1\n"
    "        code = 503 if Flaky.count % 3 else 200  # two failures, then success\n"
    "        self.send_response(code)\n"
    "        self.end_headers()\n"
    "\n"
    "HTTPServer((\"127.0.0.1\", 8080), Flaky).serve_forever()\n"
    "```\n"
    "\n"
    "and run the tests:\n"
    "\n"
    "```powershell\n"
    "cmake --build --preset release -- -j 6\n"
    "build\\release\\ade-tests.exe net -v   # only the net tests\n"
    "Get-Content $env:TEMP\\ade-tests.log | Select-String -Pattern 'retry'\n"
    "```\n"
    "\n"
    "> **Note:** streaming responses are only retried before the first byte arrives; after that a failure is "
    "reported to the agent loop, which decides whether to resend the turn.\n"
    "\n"
    "### Follow-ups\n"
    "\n"
    "- [x] Retry loop and `Retry-After`\n"
    "- [x] Tests with a fake transport\n"
    "- [ ] Expose the settings in the account editor\n"
    "- [ ] ~~Per-host circuit breaker~~ (not needed yet)\n"
    "\n"
    "See [RFC 9110 \xC2\xA7 10.2.3](https://www.rfc-editor.org/rfc/rfc9110#field.retry-after) for the header format.\n";

static const char LONG_REPLY[] =
    "Here is the longer explanation you asked for, so you can judge whether the defaults fit your workload.\n"
    "\n"
    "Exponential backoff spreads retries out over time: every failed attempt doubles the wait, which gives an "
    "overloaded server room to recover instead of being hit again immediately by every client at once. Jitter adds "
    "a random fraction to each wait so that clients which failed at the same moment don't retry in lock step; "
    "without it, a burst of failures turns into a burst of retries at exactly the same instants, which is the "
    "classic thundering-herd problem. The cap keeps the worst case bounded: with four attempts and an 8 second cap "
    "the longest a request can spend waiting is about 250 + 500 + 1000 ms plus jitter, well under the agent's "
    "turn timeout.\n"
    "\n"
    "A few things are deliberately **not** retried:\n"
    "\n"
    "- `400`, `401`, `403`, `404` \xE2\x80\x94 retrying can't fix the request\n"
    "- requests with a body that was already consumed by a streaming upload\n"
    "- anything after the caller saw response bytes (the SSE case above)\n"
    "  - nested detail: the agent loop handles those by resending the *whole* turn\n"
    "  - which is safe because tool results are idempotent on our side\n"
    "\n"
    "#### Tuning\n"
    "\n"
    "If you run many sessions in parallel against one account, lower `max_attempts` to 3 and raise "
    "`base_delay_ms` to 500 so a rate limit backs everyone off quickly. For a local model server the defaults are "
    "fine; it rarely returns 503 at all.\n"
    "\n"
    "***\n"
    "\n"
    "Line one with a hard break  \n"
    "line two right below it, and a very_long_identifier_name_that_keeps_going_and_going_to_test_wrapping_without_spaces_"
    "in_the_middle_of_a_paragraph_ok.\n";

static const char LIVE_THINKING[] =
    "The user wants the retry settings summarised. The table from the last reply covers the defaults; I should add "
    "how a caller overrides them per request and mention the idempotency rule.";

static const char LIVE_TEXT[] =
    "Sure \xE2\x80\x94 a caller can override the defaults per request:\n"
    "\n"
    "```ts\n"
    "const res = await client.send(req, {\n"
    "  retry: { maxAttempts: 6, baseDelayMs: 100 },   // a chatty local server\n"
    "  signal: controller.signal,\n"
    "});\n"
    "if (!res.ok) throw new Error(`HTTP ${res.status}`);\n"
    "```\n"
    "\n"
    "| Setting | Default | Per request |\n"
    "|---|---:|:-:|\n"
    "| `maxAttempts` | 4 | yes |\n"
    "| `baseDelayMs` | 250 | yes |\n"
    "| `maxDelayMs` | 8000 | no |\n"
    "\n"
    "Retries only apply to **idempotent** requests (GET, HEAD, PUT, DELETE) unless `retryUnsafe` is set.";

// ---- transcript ----------------------------------------------------------------------------------------

static void thinking(Transcript* t, u32 m, const char* text) {
    if (Part* p = tr_add_part(t, m, PART_THINKING)) {
        const u32 off = tr_str(t, text);
        p = &t->parts.data[t->parts.count - 1];
        p->text = off;
    }
}

static void finish(Transcript* t, u32 m, u8 stop, u64 in, u64 out, u64 cache_read) {
    Msg* msg = &t->msgs.data[m];
    msg->stop = stop;
    msg->usage.input = in;
    msg->usage.output = out;
    msg->usage.cache_read = cache_read;
}

// A 320 x 180 mock screenshot (PNG) for the attached image's thumbnail.
static const char DEMO_PNG_B64[] =
    "iVBORw0KGgoAAAANSUhEUgAAAUAAAAC0CAIAAABqhmJGAAACT0lEQVR42u3cIQ6DMACGUU6yZA4xWTG9C2CmJpZlcgdC7wYcAcVV"
    "5pD4HaCVBVrykiergE/9pE243oBKNR4BCBgQMCBgEDAgYGDfgOfPMyk+uYxdUnzyPd2TvBIQMAhYwCBgAYOAAQGDgAUMAhYw+JED"
    "BAwIGBAwIGAQMCBgIHvA7SUAlRIwCBgQMCBgEDAgYEDAQI6AT+cWWI+AQcACBgEDBQXcfweogoAFjIAFDAIWMAhYwAhYwCBgAYOA"
    "7cBgBxYwCBgQMAhYwCBgAYOAATsw9lgBCxgBCxgELGAEjIARsIAFjIAFDAK2A4OABQwCFjAIGBAwCFjAIGDADgyWbQGDgAUMAgYB"
    "CxgELGAQsPeHgO3AgIBBwAIGAQMCBgELGAQsYDhSwL/Xgx35vgUsYAEjYASMgBEwAhYwAhawgBEwAsYODAIWMAhYwCBgQMAgYAGD"
    "gAG3UsLm9z8KGAQsYBCwgBGwgAWMgAUMAhYwAhawHRgELGAQMCBgELCAQcCAgAE7sPUSAQtYwAhYwCBgASNgAQsYAetTwAhYwGAH"
    "BgELGAQMCBgELGAQsIBBwIAdGI6/5AsYBCxgBCxgELCAQcACBgGDgO3AgIBBwAIGAQMCBgELGAQsYLADYxdFwAhYwAJGwAJGwAgY"
    "ASNgBCxgASNgOzAgYBCwgEHAAgYBAwIGAQsYBAwIGBAwCFjAIGCgtICBcggYBAwIGBAwCBgQMCBgQMAgYEDAgIBBwICAAQEDAgYB"
    "AwIGBAwIGAQMCBgQMAgYEDAgYEDAIGBAwEBOf+icEojkoGP+AAAAAElFTkSuQmCC";

static void add_round(Transcript* t, u64 base_ms) {
    u32 m = tr_add_msg(t, ROLE_USER);
    tr_add_text(t, m,
                "Our HTTP client gives up on the first `503`. Can you add retries with exponential backoff? Keep the "
                "change inside `net/http.cpp` if possible.");
    if (Part* p = tr_add_part(t, m, PART_IMAGE)) {
        const u32 mt = tr_str(t, "image/png"), nm = tr_str(t, "failing-request.png"), data = tr_str(t, DEMO_PNG_B64);
        p = &t->parts.data[t->parts.count - 1];
        p->text = mt;
        p->name = nm;
        p->data = data;
    }
    {
        const u32 tx = tr_str(t, "Attached file: client.log\n\n12:00:01 GET /v1/messages -> 503\n12:00:01 giving up (no retry)"),
                  nm = tr_str(t, "client.log");
        if (Part* p = tr_add_part(t, m, PART_TEXT)) {
            p->text = tx;
            p->name = nm;
        }
    }
    t->msgs.data[m].time_ms = base_ms;

    m = tr_add_msg(t, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "claude-opus-5-5");
    thinking(t, m,
             "Need to see how `http_send` handles errors today before changing anything. Two things to check:\n\n"
             "1. where the status code is read\n2. whether streaming responses go through the same path\n\n"
             "If streaming shares the path, retries must stop once bytes reached the caller.");
    tr_add_text(t, m, "I'll look at how requests are sent today first.");
    tr_add_tool_call(t, m, "toolu_01", "read_file", "{\"path\":\"src/net/http.cpp\",\"offset\":30,\"limit\":40}");
    tr_add_tool_call(t, m, "toolu_02", "grep", "{\"pattern\":\"http_send(\",\"path\":\"src\",\"glob\":\"*.cpp\"}");
    finish(t, m, STOP_TOOL_USE, 3120, 214, 18400);
    t->msgs.data[m].time_ms = base_ms + 4000;

    m = tr_add_msg(t, ROLE_USER);
    tr_add_tool_result(t, m, "toolu_01", FILE_SRC, (u32)strlen(FILE_SRC), false);
    const char* err = "grep: regex parse error: unclosed group at position 9\n    http_send(\n             ^";
    tr_add_tool_result(t, m, "toolu_02", err, (u32)strlen(err), true);

    m = tr_add_msg(t, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "claude-opus-5-5");
    tr_add_text(t, m, "The pattern needs escaping \xE2\x80\x94 searching for the literal name instead.");
    tr_add_tool_call(t, m, "toolu_03", "grep", "{\"pattern\":\"http_send\",\"literal\":true,\"path\":\"src\"}");
    finish(t, m, STOP_TOOL_USE, 3600, 96, 21500);

    m = tr_add_msg(t, ROLE_USER);
    const char* hits = "src/net/http.cpp:42:HttpResult http_send(HttpClient* c, const HttpRequest* req) {\n"
                       "src/agent/loop.cpp:118:    HttpResult r = http_send(&s->http, &req);\n"
                       "src/llm/models_fetch.cpp:57:    const HttpResult r = http_send(c, &list_req);";
    tr_add_tool_result(t, m, "toolu_03", hits, (u32)strlen(hits), false);

    m = tr_add_msg(t, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "claude-opus-5-5");
    tr_add_tool_call(t, m, "toolu_04", "edit_file",
                     "{\"path\":\"src/net/http.cpp\",\"old_string\":\"    read_response(&r);\\n    return r;\","
                     "\"new_string\":\"    for (u32 attempt = 0;; ++attempt) {\\n        read_response(&r);\\n"
                     "        if (!should_retry(c, &r, attempt)) break;\\n        Sleep(backoff_ms(c, attempt, r.retry_after_ms));\\n    }\\n    return r;\"}");
    tr_add_tool_call(t, m, "toolu_05", "run_tests", "{\"command\":\"build\\\\release\\\\ade-tests.exe net\",\"timeout_ms\":120000}");
    finish(t, m, STOP_TOOL_USE, 4100, 402, 22000);

    m = tr_add_msg(t, ROLE_USER);
    const char* edit = "Applied 1 edit to src/net/http.cpp (+18 \xE2\x88\x92""3)\n--- a/src/net/http.cpp\n+++ b/src/net/http.cpp\n"
                       "@@ -48,3 +48,8 @@\n-    read_response(&r);\n-    return r;\n+    for (u32 attempt = 0;; ++attempt) {\n"
                       "+        read_response(&r);\n+        if (!should_retry(c, &r, attempt)) break;\n+    }\n+    return r;";
    tr_add_tool_result(t, m, "toolu_04", edit, (u32)strlen(edit), false);
    const char* tests = "ok   net: SSE basic                    0.1 ms\nok   net: retry backoff schedule       0.0 ms\n"
                        "ok   net: Retry-After parsing          0.0 ms\n3 tests, 41 checks, 0 failures";
    tr_add_tool_result(t, m, "toolu_05", tests, (u32)strlen(tests), false);

    m = tr_add_msg(t, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "claude-opus-5-5");
    tr_add_text(t, m, FINAL_REPLY);
    finish(t, m, STOP_END, 5200, 1310, 22000);
    t->msgs.data[m].time_ms = base_ms + 61000;

    m = tr_add_msg(t, ROLE_USER);
    tr_add_notice(t, m, "Switched to GPT-5.5 \xC2\xB7 Work account (OpenAI)");
    m = tr_add_msg(t, ROLE_USER);
    tr_add_text(t, m, "Thanks! Can you explain the defaults in more detail?");
    t->msgs.data[m].time_ms = base_ms + 120000;

    m = tr_add_msg(t, ROLE_ASSISTANT, PROV_OPENAI, 2, "gpt-5.5");
    thinking(t, m, "Explain backoff, jitter, the cap and what isn't retried. Keep it practical.");
    tr_add_text(t, m, LONG_REPLY);
    finish(t, m, STOP_END, 9800, 880, 0);
    t->msgs.data[m].time_ms = base_ms + 140000;
}

// Dev: ADE_DEMO_TEXT=<UTF-8 markdown file> makes the demo transcript just that file as one assistant reply, without
// the live stream (font / script checks: emoji, CJK, ...).
static bool s_text_only;

static bool add_text_file(Transcript* t) {
    wchar_t path[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"ADE_DEMO_TEXT", path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    static char buf[64 * 1024];
    DWORD got = 0;
    const bool ok = ReadFile(h, buf, sizeof(buf) - 1, &got, nullptr) != 0;
    CloseHandle(h);
    if (!ok) return false;
    buf[got] = 0;
    const u32 m = tr_add_msg(t, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "claude-opus-5-5");
    tr_add_text(t, m, buf);
    finish(t, m, STOP_END, 0, 0, 0);
    return true;
}

static void build() {
    s_built = true;
    s_text_only = add_text_file(&s_tr);
    if (s_text_only) return;
    const u64 now = tr_now_ms();
    add_round(&s_tr, now - 600000);
    char v[16];
    const DWORD n = GetEnvironmentVariableA("ADE_DEMO_MESSAGES", v, sizeof(v));
    const u32 want = n > 0 && n < sizeof(v) ? (u32)atoi(v) : 0;
    while (want && s_tr.msgs.count < want && s_tr.msgs.count < 200000) add_round(&s_tr, now - 600000);
    if (s_tr.msgs.count) {      // a user question for the live reply below
        const u32 m = tr_add_msg(&s_tr, ROLE_USER);
        tr_add_text(&s_tr, m, "And how does a caller change them for a single request?");
    }
}

const Transcript* demo_transcript() {
    if (!s_built) build();
    return &s_tr;
}

// ---- fake live stream ----------------------------------------------------------------------------------

static StreamAccum* s_acc;
static bool s_running, s_started_once;
static f64 s_t0;
static u32 s_fed_think, s_fed_text;
static u8 s_phase;          // 0 thinking, 1 text, 2 done

static void ev(u8 kind, u32 index, const char* text = nullptr, u32 len = 0, u8 part = 0, u8 stop = 0) {
    StreamEvent e = {};
    e.kind = kind;
    e.index = index;
    e.text = text;
    e.len = len;
    e.part_kind = part;
    e.stop = stop;
    accum_on_event(s_acc, &e);
}

static void start_stream() {
    if (!s_acc) {
        s_acc = (StreamAccum*)calloc(1, sizeof(StreamAccum));
        if (!s_acc) return;
    } else {
        accum_free(s_acc);
    }
    accum_init(s_acc);
    s_t0 = timer_now();
    s_fed_think = s_fed_text = 0;
    s_phase = 0;
    s_running = true;
    const char* model = "gpt-5.5";
    ev(SEV_START, 0, model, (u32)strlen(model));
    ev(SEV_BLOCK_START, 0, nullptr, 0, PART_THINKING);
}

static u32 utf8_cut(const char* s, u32 len, u32 n) {
    if (n >= len) return len;
    while (n > 0 && ((u8)s[n] & 0xC0) == 0x80) --n;
    return n;
}

static void finish_stream(u8 stop) {
    if (s_phase < 2) {
        ev(SEV_BLOCK_STOP, s_phase);
        Usage u = { 10400, 260, 9800, 0, 0 };
        StreamEvent e = {};
        e.kind = SEV_USAGE;
        e.usage = u;
        accum_on_event(s_acc, &e);
        ev(SEV_STOP, 0, nullptr, 0, 0, stop);
    }
    demo_transcript();
    const u32 m = accum_commit(s_acc, &s_tr, PROV_OPENAI, 2);
    if (m != ~0u) s_tr.msgs.data[m].time_ms = tr_now_ms();
    s_running = false;
    s_phase = 2;
}

const StreamAccum* demo_live(bool* running) {
    if (!s_started_once) {
        s_started_once = true;
        demo_transcript();
        if (!s_text_only) start_stream();
    }
    *running = s_running;
    if (!s_running || !s_acc) return nullptr;
    const f64 t = timer_now() - s_t0;
    if (s_phase == 0) {
        const u32 len = (u32)strlen(LIVE_THINKING);
        const u32 want = utf8_cut(LIVE_THINKING, len, (u32)(t * 450.0));
        if (want > s_fed_think) ev(SEV_DELTA, 0, LIVE_THINKING + s_fed_think, want - s_fed_think);
        s_fed_think = want > s_fed_think ? want : s_fed_think;
        if (s_fed_think >= len && t > 0.45) {
            ev(SEV_BLOCK_STOP, 0);
            ev(SEV_BLOCK_START, 1, nullptr, 0, PART_TEXT);
            s_phase = 1;
        }
    }
    if (s_phase == 1) {
        const u32 len = (u32)strlen(LIVE_TEXT);
        const f64 tt = t - 0.45;
        const u32 want = utf8_cut(LIVE_TEXT, len, tt > 0 ? (u32)(tt * 160.0) : 0);
        if (want > s_fed_text) ev(SEV_DELTA, 1, LIVE_TEXT + s_fed_text, want - s_fed_text);
        s_fed_text = want > s_fed_text ? want : s_fed_text;
        if (s_fed_text >= len) {
            finish_stream(STOP_END);
            *running = false;
            return nullptr;
        }
    }
    app_wake_in(1.0 / 30.0);
    return s_acc;
}

void demo_send(const char* text) {
    demo_transcript();
    if (s_running) finish_stream(STOP_CANCELLED);
    const u32 m = tr_add_msg(&s_tr, ROLE_USER);
    tr_add_text(&s_tr, m, text);
    s_tr.msgs.data[m].time_ms = tr_now_ms();
    s_started_once = true;
    start_stream();
}

void demo_stop() {
    if (s_running) finish_stream(STOP_CANCELLED);
}

void demo_composer(ChatComposerModel* m) {
    static const char* const ACCOUNTS[] = { "Personal \xC2\xB7 Anthropic", "Work \xC2\xB7 OpenAI", "Gemini API key", "Local \xC2\xB7 Ollama" };
    static const char* const MODELS[] = { "Claude Opus 5.5", "Claude Sonnet 5.5", "GPT-5.5", "Gemini 3 Pro" };
    static const char* const EFFORT[] = { "Low", "Medium", "High", "Max" };
    static const char* const MODES[] = { "Ask before edits", "Auto-edit", "Plan only", "Full access" };
    chat_selector_set(&m->sel[CHAT_SEL_ACCOUNT], ACCOUNTS, 4, 1);
    chat_selector_set(&m->sel[CHAT_SEL_MODEL], MODELS, 4, 2);
    chat_selector_set(&m->sel[CHAT_SEL_EFFORT], EFFORT, 4, 2);
    chat_selector_set(&m->sel[CHAT_SEL_MODE], MODES, 4, 0);
    m->sel[CHAT_SEL_ACCOUNT].enabled[3] = false;
    snprintf(m->sel[CHAT_SEL_EFFORT].tooltip, sizeof(m->sel[CHAT_SEL_EFFORT].tooltip), "Reasoning effort");
}