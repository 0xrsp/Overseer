#pragma once
// Shared setup for the agent loop tests (test_loop*.cpp): a scripted provider (test_loop_server.cpp), a temp data
// dir + project folder, and an Anthropic API-key account whose secret lives under the test credential prefix.
#include "agent/session.h"
#include "core/vec.h"

struct LoopSrv;
LoopSrv* lsrv_start();
u16 lsrv_port(const LoopSrv* srv);
void lsrv_push(LoopSrv* srv, u32 status, const char* headers, const char* body, u32 hold_at = ~0u);
u32 lsrv_requests(LoopSrv* srv);
bool lsrv_request(LoopSrv* srv, u32 i, Vec<char>* head, Vec<char>* body);
void lsrv_release(LoopSrv* srv);
void lsrv_stop(LoopSrv* srv);

struct LoopEnv {
    LoopSrv* srv;
    char dir[1024];             // temp folder of this test
    char root[1024];            // project folder
    Account acct;
    TurnContext ctx;
    SessionSettings st;
};

constexpr const char* LOOP_PROJECT = "looptest";
constexpr const char* LOOP_MODEL = "claude-opus-5-5";

// Starts the server (unless `server` is false), creates the folders, the account and its test secret. Skill
// discovery is limited to the project folder (no bundled / user / home skills).
bool lenv_init(LoopEnv* e, const char* name, bool server = true);
void lenv_free(LoopEnv* e);
// File helpers relative to the project folder.
bool lenv_write(const LoopEnv* e, const char* rel, const char* text);
bool lenv_read(const LoopEnv* e, const char* rel, char* out, u32 cap);   // false when missing

// Anthropic SSE builders. Responses report 100 input / 20 output tokens unless built with *_usage.
void sse_begin(Vec<char>* o);
void sse_begin_usage(Vec<char>* o, u64 input_tokens);
void sse_answer_usage(Vec<char>* o, const char* text, u64 input_tokens);
void sse_call_usage(Vec<char>* o, const char* id, const char* name, const char* args_json, u64 input_tokens);
void sse_text(Vec<char>* o, u32 index, const char* text);
void sse_tool(Vec<char>* o, u32 index, const char* id, const char* name, const char* args_json);
void sse_end(Vec<char>* o, const char* stop_reason);
// A whole text answer / a single tool call response.
void sse_answer(Vec<char>* o, const char* text);
void sse_call(Vec<char>* o, const char* id, const char* name, const char* args_json);

// Polls until the session's state is `state`.
bool lwait_state(AgentSession* s, u8 state, u32 ms = 5000);
bool lwait_done(AgentSession* s, u32 ms = 5000);       // idle or error, nothing streaming
u8 lstate(AgentSession* s);
u32 lmsg_count(AgentSession* s);
// Text of every part of message `m` joined (tool results / calls included), for checks.
void lmsg_text(AgentSession* s, u32 m, Vec<char>* out);
bool lcontains(const Vec<char>* v, const char* needle);
