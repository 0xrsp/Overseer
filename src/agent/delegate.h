#pragma once
// Agents managing other agent sessions (the ade MCP chat / project / settings tools, DESIGN.md §9), pure parts.
//
// Rule: an agent never makes work run with more authority than its own. A chat it starts, sends to or reconfigures
// gets at most the caller's permission mode, and modes that change files without asking (auto-edit, full) only
// where the caller's own folders reach, unless the caller itself is in full mode. A chat's private scratch folder
// counts as reachable (it is new and nobody else's). Callers the app can't identify count as ask mode, no folders.
#include "core/vec.h"
#include "llm/transcript.h"

struct DelegateScope {
    u8 mode;                        // PermMode
    const char* const* roots;       // normalized absolute folders (may be null when root_count is 0)
    u32 root_count;
    bool scratch;                   // a chat's own scratch folder (target only)
};

// The highest PermMode `caller` may give work in `target`'s folders (target->mode is ignored).
u8 delegate_max_mode(const DelegateScope* caller, const DelegateScope* target);
// True when target->mode ≤ delegate_max_mode; otherwise `why` says what the caller lacks.
bool delegate_allowed(const DelegateScope* caller, const DelegateScope* target, char* why, u32 cap);
// True when every folder of `target` is inside one of the caller's (a scratch target always; no folders: never),
// whatever the modes: the caller may read what works there.
bool delegate_covers(const DelegateScope* caller, const DelegateScope* target);

// Whether `caller` may open `url` in the embedded browser (browser MCP, agent tabs). Web pages (http(s), ws(s),
// data:, blob:, about:blank) always; file: URLs only inside the caller's folders (links followed: fsutil.h
// fs_confine touches the file system), since the page is the file's
// content (a read the file tools would ask about); browser-internal pages (chrome:, devtools:, other schemes) and
// view-source: of anything else not. Full mode: anything. False with `why` otherwise.
bool delegate_url_allowed(const DelegateScope* caller, const char* url, char* why, u32 cap);

// Chat references the tools print and take: "<project id>/<session id>" ("chats/<id>" for chats). A bare session id
// is accepted too (project ""). False when malformed (empty parts, unsafe characters, too long).
bool delegate_parse_ref(const char* ref, char* project, u32 project_cap, char* id, u32 id_cap);

// Text of the assistant's reply after the last user message: its text parts in order (no thinking / tool calls),
// cut to max_chars with a note. "" when there is none.
void delegate_last_reply(const Transcript* t, u32 max_chars, Vec<char>* out);
// The last `messages` messages as a readable excerpt for another agent: "[user]" / "[assistant]" headers, text,
// one line per tool call (name + cut arguments) and per tool result (size or error line); thinking, images and
// opaque data left out. At most max_chars (older content dropped first, noted at the top).
void delegate_excerpt(const Transcript* t, u32 messages, u32 max_chars, Vec<char>* out);
