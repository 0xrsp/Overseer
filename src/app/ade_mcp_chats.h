#pragma once
// ade chat tools (ade_mcp_chats*.cpp): tool functions and the pieces the two files share.
#include "agent/attach.h"
#include "app/ade_mcp_internal.h"
#include "project/session_store.h"

void ade_tool_chat_list(void*, const JsonDoc*, u32, McpToolResult*);
void ade_tool_chat_new(void*, const JsonDoc*, u32, McpToolResult*);
void ade_tool_chat_send(void*, const JsonDoc*, u32, McpToolResult*);
void ade_tool_chat_wait(void*, const JsonDoc*, u32, McpToolResult*);
void ade_tool_chat_read(void*, const JsonDoc*, u32, McpToolResult*);
void ade_tool_chat_stop(void*, const JsonDoc*, u32, McpToolResult*);
void ade_tool_chat_update(void*, const JsonDoc*, u32, McpToolResult*);

void ade_chat_ref(const char* project, const char* id, char* out, u32 cap);
// [UI] One chat_list line; s = the open session or null.
void ade_chat_line(AdeReq* r, const AdeCaller* c, const SessionHeader* h, AgentSession* s);
// [UI] Header of an open session with its current account / model / effort / mode.
void ade_open_header(AgentSession* s, SessionHeader* h);
bool ade_parse_effort(AdeReq* r, const char* s, u8* out);                  // error set when unknown
bool ade_check_model(AdeReq* r, u32 account, const char* model);           // [UI] error lists the account's models

// Files given to chat_new / chat_send (`attachments`), loaded on the worker like the composer loads them.
constexpr u32 ADE_ATT_MAX = 16;             // per message, as in the composer
struct AdeAtts {
    AttachFile files[ADE_ATT_MAX];
    char paths[ADE_ATT_MAX][1024];          // where each was read (checked, normalized)
    u32 count;
    AdeScope caller;                        // the caller's folders + mode when they were checked
};
// [worker] The `attachments` argument (absolute paths of local files / folders, at most ADE_ATT_MAX) loaded. Each
// must be inside the caller's folders (links followed) unless the caller is in full mode; UNC / device paths are
// refused without being touched (a \\host\share lookup sends NTLM credentials). *out = null when none are given.
// False (error set, *out null) when one is refused or can't be read; otherwise ade_atts_free(*out) after use.
bool ade_atts_load(AdeReq* r, AdeAtts** out);
void ade_atts_free(AdeAtts* a);             // null is fine
// [UI] Re-checks the loaded paths against the caller's folders now (its mode may have changed meanwhile; lexical,
// no file system access). False (error set) when one is outside them.
bool ade_atts_allowed(AdeReq* r, const AdeCaller* c, const AdeAtts* a);
// [UI] Sends `text` + attachments (may be null) as a user message (turn context from the app state). False (error
// set) when it can't.
bool ade_send_to(AdeReq* r, const char* project, const char* id, AgentSession* s, const char* text, const AdeAtts* atts);
// [worker] Waits for chats (refs) to finish / need the user, then appends their state + reply (≤ max_chars in
// total). False when interrupted (cancel / shutdown: the current state is still reported).
bool ade_wait_chats(AdeReq* r, const char (*refs)[ADE_REF_CAP], u32 n, bool any, u32 timeout_s, u32 max_chars);
