// Compaction, loop part (agent/compact.h for the format): the summary request with the session's account and
// model, the archive of the full history, and the transcript swap.
//
// Persistence: the session file keeps working as an append-only JSONL whose first message is the summary message.
// Before the rewrite the whole file (header + every message so far) is copied to
// checkpoints\<session>\pre-compact-<n>.jsonl, named in the summary's marker ("archive"), so the full history stays
// on disk. A crash between the copy and the rewrite leaves the old file in place (the rewrite is atomic).
#include "acct/usage.h"
#include "agent/compact.h"
#include "agent/cost.h"
#include "agent/loop_files.h"
#include "agent/loop_internal.h"
#include "core/str.h"
#include "llm/models.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_compacting(AgentSession* s, bool on) {
    AcquireSRWLockExclusive(&s->lock);
    s->status.compacting = on;
    if (on) s->status.state = SS_STREAMING;
    ReleaseSRWLockExclusive(&s->lock);
    loop_wake(s, true);
}

static void todos_json(AgentSession* s, Vec<char>* out) {
    static const char* const STATUS[] = { "pending", "in_progress", "completed" };
    AcquireSRWLockShared(&s->lock);
    const u32 n = s->todos.count < TODO_MAX ? s->todos.count : TODO_MAX;
    if (n) {
        JsonWriter w;
        jw_init(&w, out);
        jw_arr_begin(&w);
        for (u32 i = 0; i < n; ++i) {
            jw_obj_begin(&w);
            jw_key(&w, "content");
            jw_str(&w, s->todos.items[i].content);
            jw_key(&w, "status");
            jw_str(&w, STATUS[s->todos.items[i].status < 3 ? s->todos.items[i].status : 0]);
            jw_obj_end(&w);
        }
        jw_arr_end(&w);
    }
    ReleaseSRWLockShared(&s->lock);
}

bool loop_over_threshold(const AgentSession* s, u32 m) {
    if (m >= s->tr.msgs.count) return false;
    const Msg* msg = &s->tr.msgs.data[m];
    ModelCaps scratch;
    const ModelCaps* caps = model_caps(msg->provider, tr_s(&s->tr, msg->model), &scratch);
    return caps && compact_over(&msg->usage, caps->context);
}

bool loop_compact(AgentSession* s, const char* focus, bool mid_turn, char* err, u32 cap) {
    if (cap) err[0] = 0;
    const u32 count = s->tr.msgs.count;
    if (!count) {
        str_copy(err, cap, "nothing to compact");
        return false;
    }
    set_compacting(s, true);
    char model[96];
    u8 effort;
    loop_pick_model(s, model, sizeof(model), &effort);
    const Account* acc = &s->cur.account;
    ModelCaps scratch;
    const ModelCaps* caps = model_caps(acc->provider, model, &scratch);

    Vec<char> text = {};
    compact_request_text(&s->tr, count, focus, compact_budget(caps ? caps->context : 0), &text);
    Transcript req = {};
    const u32 rm = tr_add_msg(&req, ROLE_USER, PROV_NONE, acc->id);
    const bool built = rm != ~0u && text.data && tr_add_text(&req, rm, text.data, text.count);
    vec_free(&text);
    StreamAccum* a = (StreamAccum*)calloc(1, sizeof(StreamAccum));
    ReqResult rr = {};
    if (!built || !a) {
        rr.outcome = RO_ERROR;
        str_copy(rr.error, sizeof(rr.error), "out of memory");
    } else {
        RequestOpts o = {};
        o.model = model;
        o.effort = EFF_DEFAULT;
        o.system_cached = compact_system_prompt();
        o.system_rest = "";
        o.flags = REQ_NO_CACHE;
        loop_exchange(s, &req, &o, a, "compact", 1, &rr);
    }
    tr_free(&req);

    // The summary: the response's text blocks.
    Vec<char> summary = {};
    if (a) {
        for (u32 i = 0; i < a->count; ++i)
            if (a->blocks[i].kind == PART_TEXT && a->blocks[i].text.count) {
                if (summary.count) buf_append(&summary, "\n\n", 2);
                buf_append(&summary, a->blocks[i].text.data, a->blocks[i].text.count);
            }
        const Usage u = a->usage;
        const u64 cost = cost_micro_usd(acc->provider, a->model[0] ? a->model : model, &u);
        AcquireSRWLockExclusive(&s->lock);
        usage_accumulate(&s->status.usage_total, &u);
        s->status.cost_micro_usd += cost;
        ReleaseSRWLockExclusive(&s->lock);
        if (u.input || u.output || u.cache_read || u.cache_write) usage_add(acc->id, &u, cost);
        accum_free(a);
        free(a);
    }
    bool ok = rr.outcome == RO_OK;
    if (!ok) str_copy(err, cap, rr.outcome == RO_CANCELLED ? "stopped" : rr.error[0] ? rr.error : "the request failed");
    while (ok && summary.count && (summary.data[summary.count - 1] == '\n' || summary.data[summary.count - 1] == ' ')) --summary.count;
    if (ok && !summary.count) {
        ok = false;
        str_copy(err, cap, "the model returned no summary");
    }

    char archive[64] = "";
    if (ok && !s->ephemeral) {
        EnterCriticalSection(&s->io_cs);
        ok = loop_archive_session(s->header.project, s->header.id, archive, sizeof(archive));
        LeaveCriticalSection(&s->io_cs);
        if (!ok) str_copy(err, cap, "couldn't keep a copy of the session file");
    }
    Transcript nt = {};
    if (ok) {
        Vec<char> todos = {};
        todos_json(s, &todos);
        CompactMarker mk = {};
        mk.users = loop_turn_of(&s->tr, count);
        mk.messages = count;
        mk.archive = archive;
        mk.focus = focus ? focus : "";
        mk.todos_json = todos.count ? todos.data : nullptr;
        ok = compact_build(&nt, summary.data, summary.count, acc->id, &mk, mid_turn) != ~0u;
        vec_free(&todos);
        if (!ok) str_copy(err, cap, "out of memory");
    }
    vec_free(&summary);
    if (!ok) {
        tr_free(&nt);
        set_compacting(s, false);
        return false;
    }
    AcquireSRWLockExclusive(&s->lock);
    Transcript old = s->tr;
    s->tr = nt;
    ++s->status.tr_gen;
    s->status.compacting = false;
    ReleaseSRWLockExclusive(&s->lock);
    tr_free(&old);
    loop_persist_all(s);
    loop_wake(s, true);
    return true;
}
