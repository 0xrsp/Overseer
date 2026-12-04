// Runs of tool calls in a row (app/chat_internal.h): found over the transcript once per change, then continued
// into the live stream once per frame. Parts are classified by what the chat draws for them.
#include "app/chat_internal.h"
#include "llm/tool_runs.h"
#include "llm/transcript.h"
#include <string.h>

static Vec<ToolRun> s_tr_runs;      // ended inside the transcript, ordered by position
static ToolRunScan s_tr_scan;       // the run open at the transcript's end
static const Transcript* s_tr;
static u32 s_tr_gen, s_tr_parts, s_tr_msgs;
static Vec<ToolRun> s_live_runs;    // the open one continued through the live stream (rebuilt per frame)
static i32 s_live_frame = -1;

static u8 classify(u8 kind, bool empty_text) {
    switch (kind) {
        case PART_TOOL_CALL: return TRC_CALL;
        case PART_TOOL_RESULT:
        case PART_THINKING: return TRC_PASS;
        case PART_TEXT: return empty_text ? TRC_PASS : TRC_BREAK;
        default: return TRC_BREAK;
    }
}

bool chat_footer_shown(u8 stop, const char* model, u64 output) {
    return stop != STOP_TOOL_USE && ((model && model[0]) || output || stop > STOP_TOOL_USE);
}

static void scan_transcript(const Transcript* t) {
    const u32 gen = chat_state()->gen;
    if (t == s_tr && gen == s_tr_gen && t->parts.count == s_tr_parts && t->msgs.count == s_tr_msgs) return;
    s_tr = t;
    s_tr_gen = gen;
    s_tr_parts = t->parts.count;
    s_tr_msgs = t->msgs.count;
    s_tr_runs.count = 0;
    s_tr_scan = {};
    s_live_frame = -1;
    for (u32 i = 0; i < t->msgs.count; ++i) {
        const Msg* m = &t->msgs.data[i];
        for (u32 k = 0; k < m->part_count && m->first_part + k < t->parts.count; ++k) {
            const u32 g = m->first_part + k;
            const Part* p = &t->parts.data[g];
            tool_runs_add(&s_tr_scan, g, classify(p->kind, !tr_s(t, p->text)[0]), &s_tr_runs);
        }
        if (m->role == ROLE_ASSISTANT && chat_footer_shown(m->stop, tr_s(t, m->model), m->usage.output))
            tool_runs_add(&s_tr_scan, ~0u, TRC_BREAK, &s_tr_runs);
    }
}

static void scan_live() {
    const i32 frame = ImGui::GetFrameCount();
    if (frame == s_live_frame) return;
    s_live_frame = frame;
    s_live_runs.count = 0;
    ToolRunScan scan = s_tr_scan;
    const StreamAccum* a = chat_live();
    const u32 base = s_tr ? s_tr->parts.count : 0;
    for (u32 b = 0; a && b < a->count && b < STREAM_MAX_BLOCKS; ++b) {
        const StreamBlock* sb = &a->blocks[b];
        const bool empty = sb->kind != PART_TOOL_CALL && !(sb->text.count && sb->text.data && sb->text.data[0]);
        tool_runs_add(&scan, base + b, classify(sb->kind, empty), &s_live_runs);
    }
    tool_runs_close(&scan, &s_live_runs);
}

static u64 run_key(u32 first) {
    ChatPart p;
    u64 h = 0xcbf29ce484222325ull;
    if (chat_seq_part(first, &p) && p.id && p.id[0])
        for (const char* s = p.id; *s; ++s) h = (h ^ (u8)*s) * 0x100000001b3ull;
    else
        h ^= (u64)first * 0x9e3779b97f4a7c15ull;
    return (h & ~1ull) | (1ull << 63);      // never 0 / ~0 (the expand set's empty / tombstone), apart from part keys
}

static bool found(const ToolRun* r, ChatRun* out) {
    out->first = r->first;
    out->last = r->last;
    out->calls = r->calls;
    out->key = run_key(r->first);
    return true;
}

bool chat_run_find(u32 seq, ChatRun* out) {
    if (seq == ~0u) return false;
    scan_transcript(chat_transcript());
    scan_live();
    for (u32 i = 0; i < s_live_runs.count; ++i)
        if (seq >= s_live_runs.data[i].first && seq <= s_live_runs.data[i].last) return found(&s_live_runs.data[i], out);
    u32 lo = 0, hi = s_tr_runs.count;      // last run starting at or before seq
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2;
        if (s_tr_runs.data[mid].first <= seq) lo = mid + 1;
        else hi = mid;
    }
    if (lo && seq <= s_tr_runs.data[lo - 1].last) return found(&s_tr_runs.data[lo - 1], out);
    return false;
}
