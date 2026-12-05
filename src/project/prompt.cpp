// System prompt assembly (prompt.h, DESIGN.md §7): preamble + environment + skills index, then the user's and the
// project's instructions. Output depends only on the inputs and the files read (deterministic for prompt caching).
#include "project/prompt.h"
#include "zc/fileio.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/env_info.h"
#include "project/skills.h"
#include "project/worktrees.h"
#include "text/suggest.h"
#include <string.h>

// prompt_files.cpp
bool prompt_read_instruction_file(const char* root, const char* path, Vec<char>* out, bool* cut, u64* size);

namespace {
constexpr u32 INSTR_FILES = 3;

const char PREAMBLE[] =
    "You are a coding agent running inside Overseer, a native Windows desktop app for software development. The "
    "user sees your messages, tool calls and file diffs in a GUI transcript, not a terminal: keep messages short, use "
    "markdown, and don't repeat file contents the user can already see in a diff.\n"
    "- OS: Windows 11. The shell tool runs Git Bash (see Environment): use POSIX syntax and forward-slash paths "
    "(C:/x or /c/x). Windows programs run from it too (cmd //c ..., powershell -NoProfile -Command ...).\n"
    "- For files prefer the dedicated tools (read, edit, write, glob, grep, list) over shell commands. In the shell, "
    "rg, fd, jq and python are available when listed under Programs.\n"
    "- Throwaway scripts: one-liners in bash / sed / awk; anything longer in python with its standard library only. "
    "Don't create package.json files, virtual environments or installs for scratch work, and don't leave scratch "
    "files in the project.\n"
    "- Long-running processes (dev servers, watchers, long builds or test runs) belong in background shells (shell "
    "with run_in_background). The app sends you a [Background task update] message when one exits, even after your "
    "turn has ended, so never poll or sleep to wait for it: do other work meanwhile, or end your turn.\n"
    "- If the browser tools (mcp__ade__browser_*) are available, the browser panel is shared with the user: use it to "
    "open and check pages and the web UIs you build (local dev servers included). Read pages with "
    "mcp__ade__browser_snapshot and act on its element refs, check mcp__ade__browser_console for errors, take a "
    "mcp__ade__browser_screenshot for visual checks.\n"
    "- Parallel work: when a task splits into pieces that don't depend on each other (a feature spanning separate "
    "files or modules, several independent fixes, tests for separate units, a broad investigation), hand the pieces "
    "to subagents with the task tool, several task calls in one message so they run at the same time, instead of "
    "doing them one after another. Plan the split first: each subagent gets its own files (they work in the same "
    "folder at once, so two must never edit the same file), the interfaces they share (names, signatures, formats: "
    "written out in every prompt, or created by you before you start them) and whether it may build or run tests "
    "(parallel builds in one build folder collide; by default you build). When they report back, review the diff, "
    "fix the seams, then build and test yourself. Do small or tightly coupled changes yourself: a subagent starts "
    "from nothing and knows only its prompt.\n"
    "- The app's chat tools (mcp__ade__chat_*) start other agents in their own chat tabs, on any of the user's "
    "accounts and models (Claude Code and Codex too), and collect their replies (chat_new + chat_wait): use them when "
    "a piece needs another model or account, for a second opinion, or for work the user should be able to follow "
    "and continue in its own tab.\n"
    "- Reverse engineering (what a binary, DLL, driver, firmware, bytecode or installer does; patching, unpacking, "
    "diffing builds): use the Peregrine tools (mcp__peregrine__*) when they are available, after loading the peregrine "
    "skill, rather than hex dumps, strings or ad-hoc scripts.\n"
    "- Skills (listed below when there are any) hold instructions for specific kinds of tasks: load one with the "
    "skill tool when a task matches its description.\n"
    "- Use ask_user when a decision belongs to the user (scope, trade-offs, anything destructive or irreversible); "
    "otherwise keep going until the task is done and verified.\n"
    "- File changes made with the tools are checkpointed and the user can rewind them. Shell side effects (deleted or "
    "generated files, installs, git operations, network calls) cannot be undone: be careful with them.\n"
    "- Never add attribution to commits or pull requests: no Co-Authored-By trailer, no \"Generated with ...\" line, "
    "no other mention of yourself, the model or the app.\n"
    "- The user's and the project's instructions follow; they take precedence over this preamble.";

const char* const INSTR_NAMES[INSTR_FILES] = { "AGENTS.md", "CLAUDE.md", "GEMINI.md" };

struct InstrFile {
    Vec<char> text;
    char path[1024];
    bool present, cut;
    u64 size;
    i32 same_as;        // index of an earlier identical (or "@NAME.md"-only) file, -1 = none
};

void slashes(const char* in, char* out, u32 cap) {
    str_copy(out, cap, in);
    for (char* p = out; *p; ++p)
        if (*p == '\\') *p = '/';
}

void trimmed_append(Vec<char>* out, const char* s) {
    u32 n = (u32)strlen(s), i = 0;
    while (i < n && (s[i] == '\n' || s[i] == '\r' || s[i] == ' ' || s[i] == '\t')) ++i;
    while (n > i && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) --n;
    buf_append(out, s + i, n - i);
}

bool has_text(const char* s) {
    for (; s && *s; ++s)
        if (*s != ' ' && *s != '\n' && *s != '\r' && *s != '\t') return true;
    return false;
}

void section_break(Vec<char>* out) {
    if (out->count) buf_append(out, "\n\n", 2);
}

// "@AGENTS.md" / "@./AGENTS.md" as the whole file: Claude Code's import of another instruction file.
bool is_import_of(const Vec<char>* text, const char* name) {
    const char* s = text->data;
    u32 n = text->count;
    if (!n || s[0] != '@') return false;
    ++s;
    --n;
    if (n >= 2 && s[0] == '.' && (s[1] == '/' || s[1] == '\\')) { s += 2; n -= 2; }
    return n == strlen(name) && !_strnicmp(s, name, n);
}

void finish(Vec<char>* v) {
    vec_push(v, '\0');
    --v->count;
}
}  // namespace

const char* prompt_default_preamble() { return PREAMBLE; }

static void build_rest(const PromptInputs* in, Vec<char>* rest) {
    if (has_text(in->global_instructions)) {
        buf_printf(rest, "# User instructions\n\n");
        trimmed_append(rest, in->global_instructions);
    }
    if (has_text(in->project_instructions)) {
        section_break(rest);
        buf_printf(rest, "# Project instructions\n\n");
        trimmed_append(rest, in->project_instructions);
    }
    const bool want[INSTR_FILES] = { in->read_agents_md, in->read_claude_md, in->read_gemini_md };
    const char* root = in->root_count ? in->roots[0] : nullptr;
    if (!root || !root[0] || !(want[0] || want[1] || want[2])) return;
    InstrFile* f = (InstrFile*)calloc(INSTR_FILES, sizeof(InstrFile));
    if (!f) return;
    for (u32 i = 0; i < INSTR_FILES; ++i) {
        f[i].same_as = -1;
        if (!want[i] || !path_join(f[i].path, sizeof(f[i].path), root, INSTR_NAMES[i])) continue;
        f[i].present = prompt_read_instruction_file(root, f[i].path, &f[i].text, &f[i].cut, &f[i].size);
        for (u32 j = 0; f[i].present && j < i; ++j) {
            if (!f[j].present || f[j].same_as >= 0) continue;
            const bool same = f[i].text.count == f[j].text.count && !memcmp(f[i].text.data, f[j].text.data, f[i].text.count);
            if (same || is_import_of(&f[i].text, INSTR_NAMES[j])) {
                f[i].same_as = (i32)j;
                break;
            }
        }
    }
    for (u32 i = 0; i < INSTR_FILES; ++i) {
        if (!f[i].present || f[i].same_as >= 0) continue;
        char shown[1024];
        slashes(f[i].path, shown, sizeof(shown));
        section_break(rest);
        buf_printf(rest, "# %s (%s", INSTR_NAMES[i], shown);
        for (u32 k = i + 1; k < INSTR_FILES; ++k)
            if (f[k].present && f[k].same_as == (i32)i) buf_printf(rest, "; %s has the same content", INSTR_NAMES[k]);
        buf_printf(rest, ")\n\n");
        buf_append(rest, f[i].text.data, f[i].text.count);
        if (f[i].cut)
            buf_printf(rest, "\n\n[%s is cut here: it has %llu KB, only the first 256 KB are included. Read the rest with "
                             "the read tool when it matters.]",
                       INSTR_NAMES[i], (unsigned long long)((f[i].size + 1023) / 1024));
    }
    section_break(rest);
    buf_printf(rest, "Instruction files (AGENTS.md, CLAUDE.md, GEMINI.md) in subfolders of the project apply to work "
                     "inside those folders: read them before changing files there.");
    for (u32 i = 0; i < INSTR_FILES; ++i) vec_free(&f[i].text);
    free(f);
}

bool prompt_build(const PromptInputs* in, Vec<char>* cached, Vec<char>* rest) {
    cached->count = 0;
    rest->count = 0;
    trimmed_append(cached, has_text(in->preamble_override) ? in->preamble_override : PREAMBLE);
    section_break(cached);
    env_info_text(in, cached);
    char base[WORKTREE_BRANCH_CAP];
    if (in->use_worktrees && in->root_count && in->roots[0] &&
        worktree_base_branch(in->roots[0], in->bin_dir, WORKTREE_GIT_TIMEOUT_MS, base, sizeof(base))) {
        buf_append(cached, "\n", 1);
        worktree_rule_text(in->roots[0], base, "#", cached);
    }
    buf_append(cached, "\n", 1);
    suggest_rule_text("#", cached);
    SkillList skills = {};
    skills_scan(in->roots, in->root_count, &skills);
    if (skills.items.count) {
        buf_printf(cached, "\n# Skills\n\n"
                           "Each skill is a folder of instructions for one kind of task. When a task matches a "
                           "description, call the skill tool with the skill's name before starting, then follow it.\n\n");
        skills_index_text(&skills, cached);
    }
    skills_free(&skills);
    while (cached->count && cached->data[cached->count - 1] == '\n') --cached->count;
    build_rest(in, rest);
    finish(cached);
    finish(rest);
    return cached->data && rest->data;
}

namespace {
const char NOTE_HEADER[] = "[Note from the app: the user's or the project's instructions changed during this session. They "
                           "replace the instructions from the start of the session and now read:]\n\n";
const char NOTE_EMPTY[] = "(no instructions)";
}  // namespace

void prompt_instructions_changed_note(const PromptInputs* in, Vec<char>* out) {
    Vec<char> rest = {};
    build_rest(in, &rest);
    buf_append(out, NOTE_HEADER, sizeof(NOTE_HEADER) - 1);
    if (rest.count) buf_append(out, rest.data, rest.count);
    else buf_append(out, NOTE_EMPTY, sizeof(NOTE_EMPTY) - 1);
    vec_free(&rest);
    finish(out);
}

const char* prompt_note_rest(const char* text) {
    if (!text || strncmp(text, NOTE_HEADER, sizeof(NOTE_HEADER) - 1)) return nullptr;
    const char* rest = text + sizeof(NOTE_HEADER) - 1;
    return strcmp(rest, NOTE_EMPTY) ? rest : "";
}
