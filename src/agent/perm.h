#pragma once
// Permission engine (DESIGN.md 6), pure: mode + rules -> allow / ask / deny for one tool call, with a reason.
//
// Rule text (one rule per line, e.g. in the ini):   <allow|ask|deny> <tool> [pattern]
//     allow shell git status*      shell: wildcard ('*' any run, '?' one char) over the command string. A compound
//                                  command (&& || ; | & newline) is allowed only when every part matches an allow
//                                  rule, no part redirects output to a file (2>&1 and >/dev/null are fine) and it
//                                  has no $( ) / backtick substitution (cmd.exe: no %VAR% / !VAR!); deny / ask
//                                  match any part.
//     allow edit src/**            file tools: glob (glob.h) over the root-relative path with '/'. Paths outside the
//                                  project root match only absolute patterns ("C:/notes/**").
//     deny write *.env
//     allow web_fetch              no pattern: every call of the tool
// <tool> is a glob over tool names ("mcp__github__*", "{write,edit}"). "edit" also covers every file-writing tool
// (write, multi_edit, ...) and "read" every read-only tool that takes a path (read, glob, grep, list).
//
// Decision order: deny rule > plan mode (non-read-only tools denied) > ask rule > allow rule > full mode (allow) >
// path outside the roots (ask) > writes to protected names (ask: .git, .ade, .claude, .codex, .gemini, .vscode
// folders and .mcp.json, at any depth below a root; changing them runs code later without a prompt) > mode default
// (read-only: allow; writes: allow in auto-edit, else ask; exec / network: ask).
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
    bool cmd_shell;         // commands run under cmd.exe (no Git Bash): split them by cmd's rules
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

// Read-only walks (grep / glob / list of a folder): true when a deny or ask rule for `tool` (or "read") matches the
// entry at `abs_path`, so the walk leaves it out (a rule on secrets/** must also hold for a grep of ".").
bool perm_walk_hides(const PermPolicy* p, const char* tool, const char* abs_path);
// True when some deny / ask rule with a pattern applies to `tool`, so its walks have entries to check.
bool perm_walk_filters(const PermPolicy* p, const char* tool);

bool perm_rule_parse(const char* line, PermRule* out, char* err, u32 cap);
u32 perm_rule_print(const PermRule* r, char* out, u32 cap);
const char* perm_mode_name(u8 mode);        // "plan", "ask", "auto-edit", "full"
bool perm_mode_parse(const char* s, u8* mode);
