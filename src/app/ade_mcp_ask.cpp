// ade ask_user: a harness agent's (Claude Code / Codex / Antigravity) question for the user, shown in its chat like
// the native ask_user's and answered there or through chat_send. The pipe thread waits in short UI calls; the
// question stays pending across calls so an MCP client's tool timeout (Codex ~60 s) loses nothing: the agent asks
// again and resumes it (agent/session.h sess_ask_*). Native-loop chats are refused: they have their own ask_user.
#include "app/ade_mcp_internal.h"
#include "zc/str.h"
#include "zc/timer.h"
#include <string.h>

namespace {
constexpr u32 ASK_POLL_MS = 250;
constexpr i64 ASK_TIMEOUT_DEF = 50, ASK_TIMEOUT_MAX = 600;

struct AskState {
    QuestionAsk q;
    u32 id;
    u8 result;                  // SessAskResult
    bool resumed;
    bool closed;                // the caller's chat is gone
    Vec<char> answer;
};
}  // namespace

static void begin_ui(AdeReq* r) {
    AskState* k = (AskState*)r->data;
    AdeCaller c;
    ade_caller(r, &c);
    if (!c.s) {
        ade_errorf(r, "ask_user works only for an agent running in one of Overseer's open chats.");
        return;
    }
    k->result = sess_ask_begin(c.s, &k->q, &k->id, &k->resumed);
    if (k->result == SASK_NATIVE) ade_errorf(r, "Use your own ask_user tool: this one is for Claude Code / Codex / Antigravity chats.");
    else if (k->result == SASK_NO_TURN) ade_errorf(r, "Your chat has no turn running: there is nobody to show the question to.");
}

static void poll_ui(AdeReq* r) {
    AskState* k = (AskState*)r->data;
    AdeCaller c;
    ade_caller(r, &c);
    if (!c.s) {
        k->closed = true;
        return;
    }
    k->answer.count = 0;
    k->result = sess_ask_poll(c.s, k->id, &k->answer);
}

static bool parse_question(AdeReq* r, QuestionAsk* q) {
    const char* question = ade_str(r, "question");
    if (!question[0]) return ade_errorf(r, "Missing required argument: question (string)");
    str_copy(q->question, sizeof(q->question), question);
    const JsonDoc* a = r->a;
    const u32 opts = json_get(a, r->o, "options");
    if (json_kind(a, opts) == JSON_ARRAY) {
        for (u32 n = json_node(a, opts)->first; n != JSON_NONE && q->option_count < ARRAY_COUNT(q->options); n = json_node(a, n)->next) {
            if (json_kind(a, n) != JSON_STRING || !json_str(a, n)[0]) continue;
            char* dst = q->options[q->option_count++];
            str_copy(dst, sizeof(q->options[0]), json_str(a, n));
            for (char* c = dst; *c; ++c)
                if (*c == '\n' || *c == '\r' || *c == '\t') *c = ' ';
        }
    }
    q->multiple = ade_bool(r, "multiple", false);
    return true;
}

static void report(AdeReq* r, const AskState* k, u32 timeout_s, bool interrupted) {
    if (k->closed) {
        ade_errorf(r, "Your chat was closed.");
        return;
    }
    switch (k->result) {
        case SASK_ANSWERED:
            if (!k->answer.count) {
                ade_printf(r, "The user gave no answer.");
            } else {
                ade_printf(r, "The user answered: ");
                ade_append(r, k->answer.data, k->answer.count);
            }
            break;
        case SASK_STOPPED: ade_errorf(r, "The user stopped the turn: the question was withdrawn."); break;
        case SASK_REPLACED: ade_errorf(r, "Another ask_user question replaced this one."); break;
        default:
            if (ade_mcp_stopping()) ade_errorf(r, "The app is shutting down.");
            else if (interrupted) ade_errorf(r, "The call was cancelled. The question stays open: call ask_user again with the same question to resume waiting.");
            else ade_printf(r, "No answer yet after %u s. The question stays on the user's screen: call ask_user again with exactly the "
                               "same question to keep waiting (it is withdrawn when your turn ends).", timeout_s);
            break;
    }
}

static void ade_tool_ask_user(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    AskState k = {};
    r.data = &k;
    i64 t = ade_int(&r, "timeout_s", ASK_TIMEOUT_DEF);
    const u32 timeout_s = (u32)(t < 1 ? 1 : t > ASK_TIMEOUT_MAX ? ASK_TIMEOUT_MAX : t);
    if (parse_question(&r, &k.q) && ade_run(&r, begin_ui)) {
        const f64 t0 = timer_now();
        bool interrupted = false;
        for (;;) {
            if (!ade_run(&r, poll_ui)) break;       // the app didn't answer: the error says to try again
            if (k.closed || k.result != SASK_PENDING || timer_now() - t0 >= timeout_s) break;
            if (!ade_sleep(&r, ASK_POLL_MS)) {
                interrupted = true;
                break;
            }
        }
        if (!r.error) report(&r, &k, timeout_s, interrupted);
    }
    vec_free(&k.answer);
    ade_finish(&r, out);
}

static const McpToolDef TOOLS[] = {
    { "ask_user",
      "Asks the user a question in Overseer (it shows in your chat) and returns their answer. Use it when a decision "
      "is theirs (requirements, trade-offs, destructive steps) or something is ambiguous; don't ask about things you "
      "can find out yourself. Offer up to 8 short suggested answers in options (the user may still type their own); "
      "set multiple when several may be picked. Waits up to timeout_s; with no answer by then the question stays "
      "open: call ask_user again with the same question to keep waiting.",
      "{\"type\":\"object\",\"properties\":{"
      "\"question\":{\"type\":\"string\",\"minLength\":1,\"description\":\"The question, self-contained\"},"
      "\"options\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"maxItems\":8,\"description\":\"Suggested answers (max 8)\"},"
      "\"multiple\":{\"type\":\"boolean\",\"description\":\"Several options may be picked (default false)\"},"
      "\"timeout_s\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":600,\"description\":\"Seconds to wait for the answer (default 50)\"}},"
      "\"required\":[\"question\"],\"additionalProperties\":false}",
      ade_tool_ask_user, MCP_TOOL_READONLY },
};
ADE_MCP_TOOLS(ask, TOOLS, ADE_TOOLS_HARNESS_ONLY, nullptr)
