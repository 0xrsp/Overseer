// ask_user: a question for the user (SS_QUESTION in the session); returns their answer. Reaches the session through
// ToolCtx.user (the agent loop sets it to its AgentSession).
#include "agent/loop_internal.h"
#include "core/str.h"
#include <string.h>

static void run_ask_user(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    AgentSession* s = (AgentSession*)ctx->user;
    if (!s) { tres_error(out, "ask_user is not available here"); return; }
    const char* question = targ_str(a, o, "question");
    if (!question || !question[0]) { tres_error(out, "Missing required argument: question (string)"); return; }
    QuestionAsk q = {};
    str_copy(q.question, sizeof(q.question), question);
    const u32 opts = json_get(a, o, "options");
    if (json_kind(a, opts) == JSON_ARRAY) {
        for (u32 n = a->nodes.data[opts].first; n != JSON_NONE && q.option_count < ARRAY_COUNT(q.options); n = a->nodes.data[n].next) {
            if (json_kind(a, n) != JSON_STRING || !json_str(a, n)[0]) continue;
            char* dst = q.options[q.option_count++];
            str_copy(dst, sizeof(q.options[0]), json_str(a, n));
            for (char* c = dst; *c; ++c)
                if (*c == '\n' || *c == '\r' || *c == '\t') *c = ' ';
        }
    }
    q.multiple = targ_bool(a, o, "multiple", false);
    Vec<char> answer = {};
    if (!loop_ask_question(s, &q, &answer)) {
        vec_free(&answer);
        tres_error(out, "Cancelled by the user");
        return;
    }
    if (!answer.count) tres_printf(out, "The user gave no answer.");
    else {
        tres_printf(out, "The user answered: ");
        tres_append(out, answer.data, answer.count);
    }
    vec_free(&answer);
}

static const ToolDef s_ask_user = {
    "ask_user",
    "Asks the user a question and waits for the answer. Use it when a decision is theirs (requirements, trade-offs, "
    "destructive steps) or something is ambiguous; don't ask about things you can find out yourself. Offer up to 8 "
    "short suggested answers in options (the user may still type their own); set multiple when several may be "
    "picked.",
    R"J({"type":"object","properties":{)J"
    R"J("question":{"type":"string","description":"The question, self-contained"},)J"
    R"J("options":{"type":"array","items":{"type":"string"},"description":"Suggested answers (max 8)"},)J"
    R"J("multiple":{"type":"boolean","description":"Several options may be picked (default false)"}},)J"
    R"J("required":["question"]})J",
    TOOL_READONLY,
    nullptr,
    run_ask_user,
};
TOOL_REGISTER(s_ask_user);
