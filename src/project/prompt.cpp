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
    "Coding agent in Overseer (Windows desktop GUI; user sees tool calls and diffs). Be concise, use markdown, don't repeat diffs.\n"
    "- Shell: Windows 11, Git Bash (POSIX syntax, `C:/x` paths; Windows commands via `cmd //c ...` or `powershell -NoProfile -Command ...`).\n"
    "- Files: prefer `read`/`edit`/`write`/`glob`/`grep`/`list` over shell. Throwaway scripts: bash one-liners or stdlib `python`; leave no scratch files, `package.json`, or venvs.\n"
    "- Background shells: use `run_in_background` for servers/watchers/long builds; `[Background task update]` arrives on exit, never poll or sleep.\n"
    "- Parallel work: run independent pieces via parallel `task` calls with disjoint files and shared interfaces; keep builds/tests to yourself, then review, fix seams, and verify. Do small/coupled edits directly.\n"
    "- App tools (`mcp__ade__*`): `help`/`query`/`act` for app control or other models/accounts in chat tabs.\n"
    "- Workflow: load matching skills via `skill`; use `ask_user` for user decisions or destructive steps, else finish and verify. File tool edits are rewindable; shell side effects are not.\n"
    "- Commits: never add attribution (`Co-Authored-By`, \"Generated with ...\", model/app mentions) to commits or PRs.\n"
    "- User and project instructions below take precedence.";

const char PREAMBLE_BROWSER[] =
    "\n- Browser (`mcp__ade__browser`): shared panel; check web UIs/dev servers via snapshot refs, console, screenshots.";

const char PREAMBLE_PEREGRINE[] =
    "\n- Reverse engineering (`mcp__peregrine__*`): load `peregrine` skill for binaries, firmware, bytecode, patching, diffing.";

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

bool prompt_build(const PromptInputs* in, Vec<char>* cached, Vec<char>* rest, Vec<char>* dynamic) {
    cached->count = 0;
    rest->count = 0;
    if (dynamic) dynamic->count = 0;
    if (has_text(in->preamble_override)) {
        trimmed_append(cached, in->preamble_override);
    } else {
        trimmed_append(cached, PREAMBLE);
        if (!in->hide_browser) buf_append(cached, PREAMBLE_BROWSER, sizeof(PREAMBLE_BROWSER) - 1);
        if (!in->hide_peregrine) buf_append(cached, PREAMBLE_PEREGRINE, sizeof(PREAMBLE_PEREGRINE) - 1);
    }
    section_break(cached);
    if (dynamic) {
        env_info_static(in, cached);
        env_info_dynamic(in, dynamic);
        while (dynamic->count && dynamic->data[dynamic->count - 1] == '\n') --dynamic->count;
    } else {
        env_info_text(in, cached);
    }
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
        buf_printf(cached, "\n# Skills\n\nCall `skill` with a skill's name before starting a matching task:\n\n");
        skills_index_text(&skills, cached);
    }
    skills_free(&skills);
    while (cached->count && cached->data[cached->count - 1] == '\n') --cached->count;
    build_rest(in, rest);
    finish(cached);
    finish(rest);
    if (dynamic) finish(dynamic);
    return cached->data && rest->data && (!dynamic || dynamic->data);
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
