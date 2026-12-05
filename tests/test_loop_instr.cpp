// Instructions changed mid-session (agent/loop_prompt.cpp): the next user message carries one note (a PF_APP_NOTE
// part), told once per change, not again after the session is reopened, again when they change back.
#include "test_loop.h"
#include "test.h"
#include <string.h>

namespace {
constexpr const char* NOTE = "instructions changed during this session";

u32 count_of(const Vec<char>* v, const char* needle) {
    u32 n = 0;
    for (const char* p = v->data; p && (p = strstr(p, needle)); p += strlen(needle)) ++n;
    return n;
}

// Request i's body: how many notes it carries, and whether it has `text`.
u32 notes_in(LoopEnv* e, u32 i, const char* text, bool* has) {
    Vec<char> body = {};
    const bool ok = lsrv_request(e->srv, i, nullptr, &body);
    const u32 n = ok ? count_of(&body, NOTE) : ~0u;
    *has = ok && lcontains(&body, text);
    vec_free(&body);
    return n;
}

// Flags of user message m's parts: bit k = part k is a PF_APP_NOTE.
u32 note_parts(AgentSession* s, u32 m) {
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    u32 bits = 0;
    for (u32 k = 0; m < t->msgs.count && k < t->msgs.data[m].part_count && k < 32; ++k)
        if (tr_part(t, m, k)->flags & PF_APP_NOTE) bits |= 1u << k;
    sess_unlock_read(s);
    return bits;
}
}  // namespace

TEST(test_loop_instr_note, "loop: changed instructions → one flagged note, not repeated after reopen") {
    LoopEnv e;
    CHECK(lenv_init(&e, "instr"));
    Vec<char> sse = {};
    for (u32 i = 0; i < 5; ++i) {
        sse_answer(&sse, "ok");
        lsrv_push(e.srv, 200, nullptr, sse.data);
    }
    e.ctx.global_instructions = "Rule A.";
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    bool has = false;
    CHECK(sess_send(s, "one", nullptr, 0, &e.ctx) && lwait_done(s));
    CHECK(notes_in(&e, 0, "Rule A.", &has) == 0 && has);

    e.ctx.global_instructions = "Rule B.";
    CHECK(sess_send(s, "two", nullptr, 0, &e.ctx) && lwait_done(s));
    CHECK(notes_in(&e, 1, "Rule B.", &has) == 1 && has);
    CHECKF(note_parts(s, 2) == 1, "flags %x", note_parts(s, 2));        // the note, then the user's text

    CHECK(sess_send(s, "three", nullptr, 0, &e.ctx) && lwait_done(s));
    CHECK(notes_in(&e, 2, "Rule B.", &has) == 1);                       // the earlier one only
    CHECK(note_parts(s, 4) == 0);

    char id[SESSION_ID_CAP];
    strcpy_s(id, sizeof(id), sess_header(s)->id);
    sess_close(s);
    s = sess_open(LOOP_PROJECT, id);
    CHECK(s);
    if (!s) return;
    CHECK(sess_send(s, "four", nullptr, 0, &e.ctx) && lwait_done(s));
    CHECKF(notes_in(&e, 3, "Rule B.", &has) == 1, "reopened: told again");
    CHECK(note_parts(s, 6) == 0);

    // Back to what the system prompt says: still a change for the model (its last note said B).
    e.ctx.global_instructions = "Rule A.";
    CHECK(sess_send(s, "five", nullptr, 0, &e.ctx) && lwait_done(s));
    CHECK(notes_in(&e, 4, "Rule A.", &has) == 2);
    CHECK(note_parts(s, 8) == 1);
    sess_close(s);
    vec_free(&sse);
    lenv_free(&e);
}
