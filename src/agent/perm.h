#pragma once
// Permission engine (DESIGN.md 6), pure: mode + rules -> allow / ask / deny for one tool call, with a reason.
//
// Rule text (one rule per line, e.g. in the ini):   <allow|ask|deny> <tool> [pattern]
//     allow shell git status*      shell: wildcard ('*' any run, '?' one char) over the command string. A compound
//                                  command (&& || ; | & newline) is allowed only when every part matches an allow
//                                  rule and it has no $( ) / backtick substitution; deny / ask match any part.
//     allow edit src/**            file tools: glob (glob.h) over the root-relative path with '/'. Paths outside the
//                                  project root match only absolute patterns ("C:/notes/**").
//     deny write *.env
//     allow web_fetch              no pattern: every call of the tool
// <tool> is a glob over tool names ("mcp__github__*", "{write,edit}"). "edit" also covers every file-writing tool
// (write, multi_edit, ...) and "read" every read-only tool that takes a path (read, glob, grep, list).
//
// Decision order: deny rule > plan mode (non-read-only tools denied) > ask rule > allow rule > full mode (allow) >
// path outside the roots (ask) > mode default (read-only: allow; writes: allow in auto-edit, else ask; exec /
// network: ask).
#include "core/types.h"

enum PermMode : u8 { PERM_PLAN, PERM_ASK, PERM_AUTO_EDIT, PERM_FULL, PERM_MODE_COUNT };
enum PermAction : u8 { PA_ALLOW, PA_ASK, PA_DENY };

struct PermRule {
    u8 action;              // PermAction
    char tool[64];
    char pattern[256];      // empty = any call
};

struct PermPolicy {
    u8 mode;                // PermMode
    const PermRule* rules;
    u32 rule_count;
    const char* root;       // normalized absolute project folder
    const char* const* extra_roots;
    u32 extra_root_count;
};

// One call, as the engine sees it (tool_perm_request fills it from the arguments).
struct PermRequest {
    const char* tool;
    u32 flags;              // ToolFlags
    const char* path;       // model-supplied path argument (absolute or root-relative); null when none
    const char* command;    // exec tools: the command string; null otherwise
};

// Returns a PermAction; `why` gets a short human-readable reason.
u8 perm_check(const PermPolicy* p, const PermRequest* r, char* why, u32 cap);
// Rule suggested for an "always allow" click: "shell git status*", "edit src/**", "read C:/x/**", "web_fetch".
bool perm_rule_for_always(const PermPolicy* p, const PermRequest* r, PermRule* out);

bool perm_rule_parse(const char* line, PermRule* out, char* err, u32 cap);
u32 perm_rule_print(const PermRule* r, char* out, u32 cap);
const char* perm_mode_name(u8 mode);        // "plan", "ask", "auto-edit", "full"
bool perm_mode_parse(const char* s, u8* mode);
