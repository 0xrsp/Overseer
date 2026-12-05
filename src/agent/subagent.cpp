// Subagents (the `task` tool, agent/tools_task.cpp): an inner agent loop with its own transcript on the parent's
// account (or the given model), the same tools (for prompt caching; recursive `task` is refused at runtime), the same
// permission policy. Runs on the thread that
// runs the tool call (up to TASK_PAR_MAX at once, loop_tools.cpp). The final assistant text is the tool result;
// tokens are booked on the parent as they are used; the transcript is kept on the parent (sess_subagent). The UI
// lists running and finished ones (sess_subagents) and reads a running one's transcript live (sess_subagent_lock).
#include "agent/loop_internal.h"
#include "zc/json.h"
#include "zc/str.h"
#include "text/suggest.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 PROMPT_MAX = 256 * 1024;
constexpr u32 ACTIVITY_TOOLS = 16;

const char* const PREAMBLE =
    "You are a subagent: another AI agent delegated the task below to you. Work on it autonomously with your tools "
    "(the user doesn't watch this conversation; use ask_user only when a decision really needs them). You can't "
    "start subagents. When you are done, reply with one final message that holds everything the delegating agent "
    "needs (findings, file paths with line numbers, what you changed, problems left open): it sees only that "
    "message, not your tool calls or their output. If the task names a git worktree folder, make every change there; "
    "never create a worktree yourself. Other subagents may be working in the same folder at the same time: if the "
    "task assigns you files, change only those (list changes needed elsewhere in your final message instead), never "
    "revert or reformat changes you didn't make, and unless the task says otherwise don't build, run tests or run git "
    "commands that change the checkout or the index (commit, stash, checkout, reset). Don't add suggested replies: "
    "they are for the user.";

bool copy_turn(TurnCopy* out, const TurnCopy* in) {
    TurnContext c = {};
    c.account = in->account;
    c.root = in->root;
    c.extra_roots = in->extra_roots;
    c.extra_root_count = in->extra_root_count;
    c.rules = in->rules;
    c.rule_count = in->rule_count;
    c.global_instructions = in->global_instructions;
    c.project_instructions = in->project_instructions;
    c.read_agents_md = in->read_agents_md;
    c.read_claude_md = in->read_claude_md;
    c.read_gemini_md = in->read_gemini_md;
    c.bash_path = in->bash_path;
    c.bin_dir = in->bin_dir;
    c.preamble_override = in->preamble_override;
    c.web_search = in->web_search;
    c.use_worktrees = in->use_worktrees;
    c.hide_browser = in->hide_browser;
    c.hide_peregrine = in->hide_peregrine;
    return turn_copy(out, &c);
}

void copy_text(Vec<char>* dst, const Vec<char>* src) {
    dst->count = 0;
    buf_append(dst, src->data ? src->data : "", src->count);
}

// Text parts of the last assistant message.
void final_text(const Transcript* t, Vec<char>* out) {
    for (u32 m = t->msgs.count; m-- > 0;) {
        if (t->msgs.data[m].role != ROLE_ASSISTANT) continue;
        for (u32 i = 0; i < t->msgs.data[m].part_count; ++i) {
            const Part* p = tr_part(t, m, i);
            if (p->kind != PART_TEXT || !p->text) continue;
            const char* s = tr_s(t, p->text);
            const u32 n = suggest_visible_len(s, (u32)strlen(s), false);    // reply buttons are for the user
            if (!n) continue;
            if (out->count) buf_append(out, "\n\n", 2);
            buf_append(out, s, n);
        }
        return;
    }
}

struct ToolCount {
    const char* name;
    u32 n;
};

// "3 requests, 5 tool calls (read 3, grep 2)".
void activity(const Transcript* t, Vec<char>* out) {
    ToolCount tools[ACTIVITY_TOOLS];
    u32 kinds = 0, calls = 0, requests = 0;
    for (u32 m = 0; m < t->msgs.count; ++m) {
        if (t->msgs.data[m].role != ROLE_ASSISTANT) continue;
        ++requests;
        for (u32 i = 0; i < t->msgs.data[m].part_count; ++i) {
            const Part* p = tr_part(t, m, i);
            if (p->kind != PART_TOOL_CALL || (p->flags & PF_SERVER_TOOL)) continue;
            ++calls;
            const char* name = tr_s(t, p->name);
            u32 k = 0;
            while (k < kinds && strcmp(tools[k].name, name)) ++k;
            if (k == kinds && kinds < ACTIVITY_TOOLS) tools[kinds++] = { name, 0 };
            if (k < kinds) ++tools[k].n;
        }
    }
    buf_printf(out, "%u request%s, %u tool call%s", requests, requests == 1 ? "" : "s", calls, calls == 1 ? "" : "s");
    for (u32 k = 0; k < kinds; ++k) buf_printf(out, "%s%s %u", k ? ", " : " (", tools[k].name, tools[k].n);
    if (kinds) buf_append(out, ")", 1);
}

void fmt_tokens(char* out, u32 cap, u64 n) {
    if (n >= 1000000) snprintf(out, cap, "%.1fM", (f64)n / 1e6);
    else if (n >= 1000) snprintf(out, cap, "%.1fk", (f64)n / 1e3);
    else snprintf(out, cap, "%llu", (unsigned long long)n);
}

bool register_child(AgentSession* s, AgentSession* c) {
    AcquireSRWLockExclusive(&s->lock);
    const bool ok = s->child_count < TASK_PAR_MAX;
    if (ok) {
        s->children[s->child_count++] = c;
        c->cancel = s->cancel;      // a stop that came before registration still counts
    }
    ReleaseSRWLockExclusive(&s->lock);
    return ok;
}

// Moves the subagent from the running list to the finished runs in one step, so the UI (which holds the parent's
// read lock while it shows a subagent) always finds it in one of them. The transcript is moved, not copied.
void finish_child(AgentSession* s, AgentSession* c, bool registered, u8 state) {
    SubRun* run = (SubRun*)calloc(1, sizeof(SubRun));
    if (run) {
        str_copy(run->call_id, sizeof(run->call_id), c->task_call);
        str_copy(run->desc, sizeof(run->desc), c->task_desc);
        run->state = state;
        run->start_ms = c->task_start_ms;
        run->end_ms = tr_now_ms();
    }
    AcquireSRWLockExclusive(&s->lock);
    if (registered)
        for (u32 i = 0; i < s->child_count; ++i)
            if (s->children[i] == c) {
                s->children[i] = s->children[--s->child_count];
                break;
            }
    if (run && vec_push(&s->subruns, run)) {
        AcquireSRWLockExclusive(&c->lock);      // parent -> child, the order the UI reads in
        run->tr = c->tr;
        c->tr = {};
        ReleaseSRWLockExclusive(&c->lock);
        run = nullptr;
    }
    ReleaseSRWLockExclusive(&s->lock);
    free(run);
    loop_wake(s, true);
}

}  // namespace

void subagent_run(AgentSession* s, const char* call_id, const char* args, u32 args_len, ToolResult* out) {
    if (s->parent) { tres_error(out, "Subagents can't start subagents: do the work yourself."); return; }
    JsonDoc doc = {};
    if (!args_len || !json_parse(&doc, args, args_len) || json_kind(&doc, 0) != JSON_OBJECT) {
        json_free(&doc);
        tres_error(out, "Invalid arguments for task: expected a JSON object with description and prompt");
        return;
    }
    u32 prompt_len = 0;
    const char* prompt = targ_str(&doc, 0, "prompt", &prompt_len);
    const char* desc = targ_str(&doc, 0, "description");
    const char* model = targ_str(&doc, 0, "model");
    if (!prompt || !prompt[0]) {
        json_free(&doc);
        tres_error(out, "Missing required argument: prompt (the complete task for the subagent)");
        return;
    }
    AgentSession* c = loop_session_alloc();
    if (!c) {
        json_free(&doc);
        tres_error(out, "Out of memory");
        return;
    }
    c->parent = s;
    c->ephemeral = true;
    c->replay_sub = "task";
    str_copy(c->task_call, sizeof(c->task_call), call_id ? call_id : "");
    c->task_start_ms = tr_now_ms();
    str_copy(c->task_desc, sizeof(c->task_desc), desc && desc[0] ? desc : "subagent");
    for (char* p = c->task_desc; *p; ++p)
        if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
    c->header = s->header;
    AcquireSRWLockShared(&s->lock);
    c->settings = s->settings;
    ReleaseSRWLockShared(&s->lock);
    if (model && model[0]) str_copy(c->settings.model, sizeof(c->settings.model), model);
    bool ok = copy_turn(&c->cur, &s->cur);
    c->have_cur = true;
    copy_text(&c->sys_cached, &s->sys_cached);      // same system prompt as the parent (prompt caching)
    copy_text(&c->sys_rest, &s->sys_rest);
    copy_text(&c->sys_dynamic, &s->sys_dynamic);
    c->prompt_ready = true;
    c->mcp = s->mcp;        // borrowed: the parent's MCP tool snapshot
    loop_scan_ro_roots(c);
    Vec<char> text = {};
    buf_printf(&text, "%s\n\nTask: %s\n\n", PREAMBLE, c->task_desc);
    buf_append(&text, prompt, prompt_len < PROMPT_MAX ? prompt_len : PROMPT_MAX);
    json_free(&doc);
    const u32 m = ok && text.data ? tr_add_msg(&c->tr, ROLE_USER, PROV_NONE, c->cur.account.id) : ~0u;
    ok = m != ~0u && tr_add_text(&c->tr, m, text.data, text.count);
    vec_free(&text);
    if (!ok) {
        loop_session_free(c);
        tres_error(out, "Out of memory");
        return;
    }

    const bool registered = register_child(s, c);
    loop_wake(s, true);
    if (!c->cancel) loop_run_requests(c);

    Vec<char> final = {};
    final_text(&c->tr, &final);
    if (c->cancel || s->cancel) {
        tres_error(out, "Cancelled by the user");
    } else if (c->status.state == SS_ERROR) {
        tres_error(out, "The subagent failed: %s", c->status.error);
        if (final.count) {
            tres_printf(out, "\n\nIts last message:\n");
            tres_append(out, final.data, final.count);
        }
    } else if (final.count) {
        tres_append(out, final.data, final.count);
    } else {
        tres_printf(out, "(The subagent finished without a final message.)");
    }
    Vec<char> act = {};
    activity(&c->tr, &act);
    char in[16], outk[16];
    const Usage* u = &c->status.usage_total;
    fmt_tokens(in, sizeof(in), u->input + u->cache_read + u->cache_write);
    fmt_tokens(outk, sizeof(outk), u->output);
    tres_printf(out, "\n\n[subagent \"%s\": %s; %s input / %s output tokens]", c->task_desc, act.data ? act.data : "", in, outk);
    vec_free(&act);
    vec_free(&final);
    const u8 end = c->cancel || s->cancel ? (u8)SUB_STOPPED : c->status.state == SS_ERROR ? (u8)SUB_FAILED : (u8)SUB_DONE;
    finish_child(s, c, registered, end);
    loop_session_free(c);
}
