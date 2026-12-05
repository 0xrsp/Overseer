// Compaction, pure part (agent/compact.h): threshold, summary request text, summary message + marker.
#include "agent/compact.h"
#include "project/prompt.h"
#include <stdio.h>
#include <string.h>

namespace {

constexpr u32 ARGS_CUT = 1500;          // tool call arguments shown to the summarizer
constexpr u32 RESULT_CUT = 4000;        // tool results
constexpr u32 TEXT_CUT = 64 * 1024;     // one text part

const char* const INSTRUCTIONS =
    "Summarize the conversation below between a user and an AI coding agent. The agent will continue the work with "
    "ONLY your summary as context (its earlier messages, tool calls and tool results will be gone), so the summary "
    "must let it carry on without asking the user to repeat anything.\n\n"
    "Write a dense, factual Markdown summary with these sections (skip a section only when it would be empty):\n"
    "1. **User goals and requests**: every request, requirement and constraint the user stated, the latest ones "
    "first; quote the user's exact words where precision matters (names, numbers, wording to use).\n"
    "2. **Decisions**: what was decided and why, including approaches that were tried and rejected.\n"
    "3. **Files**: every file read, created, edited or deleted (full paths), what changed in each, and the key "
    "identifiers / snippets needed to continue.\n"
    "4. **Commands and results**: important commands run and their outcome (builds, tests, git state).\n"
    "5. **Errors**: errors met and how they were fixed, or that they are still open.\n"
    "6. **Current state**: exactly what was being worked on at the end and where it stopped (mid-edit, waiting for "
    "a test, ...).\n"
    "7. **Open todos / next steps**: the remaining work in order, including anything promised to the user.\n\n"
    "Be specific (paths, function names, values); leave out pleasantries and detail that no longer matters. Never "
    "invent anything that isn't in the conversation. Don't call tools and don't continue the work yourself: output "
    "only the summary.";

void cut_append(Vec<char>* out, const char* s, u32 len, u32 cap) {
    if (len <= cap) {
        buf_append(out, s, len);
        return;
    }
    u32 n = cap;
    while (n > 0 && ((u8)s[n] & 0xC0) == 0x80) --n;     // keep whole UTF-8 sequences
    buf_append(out, s, n);
    buf_printf(out, " [... %u more bytes cut]", len - n);
}

const char* call_name(const Transcript* t, u32 msg, const char* id) {
    if (!msg || !id[0]) return "tool";
    const u32 a = msg - 1;
    if (t->msgs.data[a].role != ROLE_ASSISTANT) return "tool";
    for (u32 i = 0; i < t->msgs.data[a].part_count; ++i) {
        const Part* p = tr_part(t, a, i);
        if (p->kind == PART_TOOL_CALL && !strcmp(tr_s(t, p->id), id)) return tr_s(t, p->name);
    }
    return "tool";
}

bool is_marker(const Transcript* t, const Part* p) { return p->kind == PART_NOTICE && p->id && !strcmp(tr_s(t, p->id), COMPACT_MARKER_ID); }

void render_msg(const Transcript* t, u32 m, Vec<char>* out) {
    const Msg* msg = &t->msgs.data[m];
    bool header = false;
    auto head = [&]() {
        if (header) return;
        header = true;
        buf_printf(out, "### %s\n", msg->role == ROLE_USER ? "User" : "Assistant");
    };
    for (u32 i = 0; i < msg->part_count; ++i) {
        const Part* p = tr_part(t, m, i);
        const char* text = tr_s(t, p->text);
        switch (p->kind) {
            case PART_TEXT:
                // An instructions note: the transcript after compaction carries the current ones again (loop_prompt.cpp).
                if (!text[0] || (!p->name && prompt_note_rest(text))) break;
                head();
                cut_append(out, text, (u32)strlen(text), TEXT_CUT);
                buf_append(out, "\n", 1);
                break;
            case PART_TOOL_CALL: {
                if (p->flags & PF_SERVER_TOOL) break;
                head();
                const char* args = tr_s(t, p->args);
                buf_printf(out, "[tool call %s: ", tr_s(t, p->name));
                cut_append(out, args, (u32)strlen(args), ARGS_CUT);
                buf_append(out, "]\n", 2);
                break;
            }
            case PART_TOOL_RESULT:
                head();
                buf_printf(out, "[%s result of %s]\n", (p->flags & PF_ERROR) ? "error" : "tool", call_name(t, m, tr_s(t, p->id)));
                cut_append(out, text, (u32)strlen(text), RESULT_CUT);
                buf_append(out, "\n", 1);
                break;
            case PART_IMAGE:
            case PART_DOCUMENT:
                head();
                buf_printf(out, "[%s attached: %s]\n", p->kind == PART_IMAGE ? "image" : "document", p->name ? tr_s(t, p->name) : "");
                break;
            default: break;     // thinking (provider-private), notices (UI only)
        }
    }
    if (header) buf_append(out, "\n", 1);
}

}  // namespace

bool compact_over(const Usage* u, u32 context) {
    if (!context || !u) return false;
    const u64 used = u->input + u->cache_read + u->cache_write + u->output;
    return (f64)used > (f64)context * COMPACT_THRESHOLD;
}

const char* compact_system_prompt() {
    return "You write precise working summaries of software development conversations so that an AI coding agent "
           "can continue the work from the summary alone.";
}

u32 compact_budget(u32 context) {
    u64 b = context ? (u64)context * 2 : 400 * 1024;
    if (b < 32 * 1024) b = 32 * 1024;
    if (b > 3 * 1024 * 1024) b = 3 * 1024 * 1024;
    return (u32)b;
}

void compact_request_text(const Transcript* t, u32 count, const char* focus, u32 max_bytes, Vec<char>* out) {
    if (count > t->msgs.count) count = t->msgs.count;
    Vec<char> body = {};
    for (u32 m = 0; m < count; ++m) render_msg(t, m, &body);
    buf_append(out, INSTRUCTIONS, (u32)strlen(INSTRUCTIONS));
    if (focus && focus[0]) {
        const char* lead = "\n\nThe user asked the summary to focus on: ";
        buf_append(out, lead, (u32)strlen(lead));
        cut_append(out, focus, (u32)strlen(focus), 2000);
    }
    buf_append(out, "\n\n<conversation>\n", 17);
    if (body.count <= max_bytes) {
        buf_append(out, body.data ? body.data : "", body.count);
    } else {
        // Keep the start (the original requests) and the most recent part; cut at line starts.
        u32 head = max_bytes / 4, tail = body.count - (max_bytes - head);
        while (head > 0 && body.data[head - 1] != '\n') --head;
        while (tail < body.count && body.data[tail - 1] != '\n') ++tail;
        buf_append(out, body.data, head);
        buf_printf(out, "\n[... about %u KB of the conversation left out here ...]\n\n", (tail - head) / 1024);
        buf_append(out, body.data + tail, body.count - tail);
    }
    buf_append(out, "</conversation>", 15);
    vec_free(&body);
}

u32 compact_build(Transcript* out, const char* summary, u32 summary_len, u32 account, const CompactMarker* mk, bool mid_turn) {
    Vec<char> args = {}, notice = {}, text = {};
    JsonWriter w;
    jw_init(&w, &args);
    jw_obj_begin(&w);
    jw_key(&w, "users");
    jw_u64(&w, mk->users);
    jw_key(&w, "messages");
    jw_u64(&w, mk->messages);
    if (mk->archive && mk->archive[0]) {
        jw_key(&w, "archive");
        jw_str(&w, mk->archive);
    }
    if (mk->focus && mk->focus[0]) {
        jw_key(&w, "focus");
        jw_str(&w, mk->focus);
    }
    JsonDoc todos = {};
    if (mk->todos_json && json_parse(&todos, mk->todos_json, (u32)strlen(mk->todos_json)) && json_kind(&todos, 0) == JSON_ARRAY) {
        jw_key(&w, "todos");
        jw_raw(&w, mk->todos_json, (u32)strlen(mk->todos_json));
    }
    json_free(&todos);
    jw_obj_end(&w);
    buf_printf(&notice, "Conversation compacted: %u earlier message%s summarized", mk->messages, mk->messages == 1 ? "" : "s");
    if (mk->focus && mk->focus[0]) {
        buf_append(&notice, " (focus: ", 9);
        cut_append(&notice, mk->focus, (u32)strlen(mk->focus), 200);
        buf_append(&notice, ")", 1);
    }
    buf_append(&text, COMPACT_SUMMARY_HEAD, (u32)strlen(COMPACT_SUMMARY_HEAD));
    cut_append(&text, summary, summary_len, COMPACT_SUMMARY_MAX);
    if (mid_turn) {
        const char* more = "\n\n[The conversation was compacted in the middle of the task. Continue where it left off.]";
        buf_append(&text, more, (u32)strlen(more));
    }
    u32 m = ~0u;
    if (args.data && notice.data && text.data) {
        m = tr_add_msg(out, ROLE_USER, PROV_NONE, account);
        const u32 s_notice = m != ~0u ? tr_str(out, notice.data, notice.count) : 0;
        const u32 s_id = m != ~0u ? tr_str(out, COMPACT_MARKER_ID) : 0;
        const u32 s_args = m != ~0u ? tr_str(out, args.data, args.count) : 0;
        Part* p = m != ~0u ? tr_add_part(out, m, PART_NOTICE) : nullptr;
        if (p) {
            p->text = s_notice;
            p->id = s_id;
            p->args = s_args;
        }
        if (!p || !tr_add_text(out, m, text.data, text.count)) m = ~0u;
    }
    vec_free(&args);
    vec_free(&notice);
    vec_free(&text);
    return m;
}

bool compact_marker_parse(const Transcript* t, u32 msg, JsonDoc* doc) {
    if (msg >= t->msgs.count || t->msgs.data[msg].role != ROLE_USER) return false;
    for (u32 i = 0; i < t->msgs.data[msg].part_count; ++i) {
        const Part* p = tr_part(t, msg, i);
        if (!is_marker(t, p)) continue;
        const char* a = tr_s(t, p->args);
        return json_parse(doc, a, (u32)strlen(a)) && json_kind(doc, 0) == JSON_OBJECT;
    }
    return false;
}

u32 compact_user_count(const Transcript* t, u32 count) {
    if (count > t->msgs.count) count = t->msgs.count;
    u32 n = 0;
    JsonDoc d = {};
    for (u32 m = 0; m < count; ++m) {
        if (t->msgs.data[m].role != ROLE_USER) continue;
        ++n;
        const Msg* msg = &t->msgs.data[m];
        if (!msg->part_count || !is_marker(t, tr_part(t, m, 0))) continue;
        u64 users = 0;
        if (compact_marker_parse(t, m, &d) && json_u64(&d, json_get(&d, 0, "users"), &users) && users < 0x7FFFFFFFu) n += (u32)users;
    }
    json_free(&d);
    return n;
}
