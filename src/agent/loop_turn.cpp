// Transcript repair: every tool call must get a result before the next request (else providers reject it); what
// a retry keeps; checkpoint turn numbers.
#include "agent/compact.h"
#include "agent/loop_internal.h"
#include <string.h>

namespace {

bool has_result(const Transcript* t, u32 msg, const char* id) {
    for (u32 i = 0; i < t->msgs.data[msg].part_count; ++i) {
        const Part* p = tr_part(t, msg, i);
        if (p->kind == PART_TOOL_RESULT && !strcmp(tr_s(t, p->id), id)) return true;
    }
    return false;
}

}  // namespace

void loop_close_calls(AgentSession* s, const char* text) {
    Transcript* t = &s->tr;
    if (!t->msgs.count) return;
    const u32 last = t->msgs.count - 1;
    const bool results_msg = t->msgs.data[last].role == ROLE_USER;
    if (results_msg && last == 0) return;
    const u32 a = results_msg ? last - 1 : last;
    if (t->msgs.data[a].role != ROLE_ASSISTANT) return;

    u32 missing = 0;
    for (u32 i = 0; i < t->msgs.data[a].part_count; ++i) {
        const Part* p = tr_part(t, a, i);
        if (p->kind == PART_TOOL_CALL && !(p->flags & PF_SERVER_TOOL) && !(results_msg && has_result(t, last, tr_s(t, p->id))))
            ++missing;
    }
    if (!missing) return;

    AcquireSRWLockExclusive(&s->lock);
    const u32 m = results_msg ? last : tr_add_msg(t, ROLE_USER, PROV_NONE, t->msgs.data[a].account);
    for (u32 i = 0; m != ~0u && i < t->msgs.data[a].part_count; ++i) {
        const Part* p = tr_part(t, a, i);
        if (p->kind != PART_TOOL_CALL || (p->flags & PF_SERVER_TOOL)) continue;
        const u32 id = p->id;
        if (results_msg && has_result(t, last, tr_s(t, id))) continue;
        Part* r = tr_add_part(t, m, PART_TOOL_RESULT);
        if (!r) break;
        r->id = id;
        r->text = tr_str(t, text);
        r->flags = PF_ERROR;
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (m == ~0u) return;
    if (results_msg) loop_persist_all(s);   // parts were added to a message already on disk
    else loop_persist(s, m);
}

void loop_repair(AgentSession* s) { loop_close_calls(s, "Interrupted: the turn ended before this call returned a result."); }

static bool only_results(const Transcript* t, u32 m) {
    if (t->msgs.data[m].role != ROLE_USER || !t->msgs.data[m].part_count) return false;
    for (u32 i = 0; i < t->msgs.data[m].part_count; ++i)
        if (tr_part(t, m, i)->kind != PART_TOOL_RESULT) return false;
    return true;
}

u32 loop_retry_keep(const Transcript* t, bool* ok) {
    u32 keep = t->msgs.count;
    // [assistant (failed)] [synthetic results]? at the end → drop them.
    if (keep >= 2 && only_results(t, keep - 1)) {
        const u8 stop = t->msgs.data[keep - 2].stop;
        if (t->msgs.data[keep - 2].role == ROLE_ASSISTANT && (stop == STOP_ERROR || stop == STOP_CANCELLED)) keep -= 2;
    } else if (keep >= 1 && t->msgs.data[keep - 1].role == ROLE_ASSISTANT) {
        const u8 stop = t->msgs.data[keep - 1].stop;
        if (stop == STOP_ERROR || stop == STOP_CANCELLED) keep -= 1;
    }
    *ok = keep > 0 && t->msgs.data[keep - 1].role == ROLE_USER;
    return keep;
}

u32 loop_turn_of(const Transcript* t, u32 count) { return compact_user_count(t, count); }
