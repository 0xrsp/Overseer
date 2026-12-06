// Harness prompts: the instructions appended to the agent's own system prompt, the ACP content blocks of a user
// message, and the recap a fresh ACP session gets when the conversation already has history.
#include "agent/fsutil.h"
#include "agent/harness_internal.h"
#include "mcp/peregrine.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/skills.h"
#include "project/worktrees.h"
#include "text/suggest.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 FILE_MAX = 64 * 1024;            // one instruction file
constexpr u32 RECAP_MAX = 12 * 1024;
constexpr u32 RECAP_MSG_MAX = 1500;            // per message
constexpr u32 RECAP_MSGS = 16;
constexpr u32 HARNESS_SKILLS_MAX = 4 * 1024;

const char PARALLEL_RULE[] =
    "Split independent work across parallel subagents (or `mcp__ade__*` chats if none): give disjoint files and "
    "shared interfaces, keep builds/tests to yourself, then review, fix seams, and verify. Do small/coupled edits "
    "directly.";

const char COMMIT_RULE[] =
    "Never add attribution to commits or pull requests: no Co-Authored-By, \"Generated with ...\", or tool mentions "
    "(overrides default rules).";

const char PEREGRINE_ACTIVE[] =
    "Use the `peregrine` MCP server (`help`, `query`, `edit`, `export`) for binaries, firmware, and bytecode rather "
    "than hex dumps or ad-hoc scripts; read the `peregrine` skill first.";

const char PEREGRINE_OPT_IN[] =
    "Overseer bundles Peregrine for binaries, firmware, and bytecode: enable its opt-in MCP server via `ade` `act` "
    "`{\"tool\": \"settings_set\", \"args\": {\"peregrine\": true}}` (applies to new chats and the next turn) or run "
    "`peregrine-cli` in the shell; read the `peregrine` skill first.";

struct InstrFile {
    const char* name;
    u8 native_mask;             // harnesses that read it themselves (bit per Harness)
};
constexpr u8 hbit(u8 h) { return (u8)(1u << h); }
const InstrFile FILES[] = {
    { "AGENTS.md", hbit(HARNESS_CODEX) | hbit(HARNESS_AGY) },
    { "CLAUDE.md", hbit(HARNESS_CLAUDE) },
    { "GEMINI.md", hbit(HARNESS_AGY) },
};

bool trim_empty(const char* s) {
    for (; s && *s; ++s)
        if (*s != ' ' && *s != '\n' && *s != '\r' && *s != '\t') return false;
    return true;
}

// "@AGENTS.md" / "@./AGENTS.md" as the whole file: import shim pointing to another instruction file.
bool is_import_of(const Vec<char>* text, const char* name) {
    const char* s = text->data;
    u32 n = text->count;
    if (n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) { s += 3; n -= 3; }
    while (n && (s[0] == ' ' || s[0] == '\t' || s[0] == '\r' || s[0] == '\n')) { ++s; --n; }
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) --n;
    if (!n || s[0] != '@') return false;
    ++s;
    --n;
    if (n >= 2 && s[0] == '.' && (s[1] == '/' || s[1] == '\\')) { s += 2; n -= 2; }
    return n == strlen(name) && !_strnicmp(s, name, n);
}

void section(Vec<char>* out, const char* title, const char* text, u32 len) {
    buf_printf(out, "\n## %s\n\n", title);
    buf_append(out, text, len);
    if (len && text[len - 1] != '\n') buf_append(out, "\n", 1);
}

bool has_native_skill(const char* root, u8 harness, const char* name) {
    if (!root || !root[0]) return false;
    static const struct { const char* sub; u8 mask; } DIRS[] = {
        { ".claude\\skills", hbit(HARNESS_CLAUDE) },
        { ".agents\\skills", hbit(HARNESS_CODEX) | hbit(HARNESS_AGY) },
        { ".gemini\\skills", hbit(HARNESS_AGY) },
    };
    for (const auto& d : DIRS) {
        if (!(d.mask & hbit(harness))) continue;
        char path[1200];
        snprintf(path, sizeof(path), "%s\\%s\\%s\\SKILL.md", root, d.sub, name);
        FsStat st;
        if (fs_stat(path, &st) && st.exists && !st.is_dir) return true;
    }
    return false;
}

bool native_project_skill(const TurnCopy* t, u8 harness, const char* name) {
    if (has_native_skill(t->root, harness, name)) return true;
    for (u32 i = 0; i < t->extra_root_count; ++i)
        if (has_native_skill(t->extra_roots[i], harness, name)) return true;
    return false;
}

}  // namespace

void hprompt_instructions(const TurnCopy* t, u8 harness, Vec<char>* out) {
    out->count = 0;
    Vec<char> body = {};
    if (!trim_empty(t->global_instructions)) section(&body, "The user's global instructions", t->global_instructions, (u32)strlen(t->global_instructions));
    if (!trim_empty(t->project_instructions)) section(&body, "The user's project instructions", t->project_instructions, (u32)strlen(t->project_instructions));
    const bool enabled[] = { t->read_agents_md, t->read_claude_md, t->read_gemini_md };
    Vec<char> seen[ARRAY_COUNT(FILES)] = {};
    for (u32 i = 0; i < ARRAY_COUNT(FILES); ++i) {
        if (!enabled[i] || !t->root || !t->root[0]) continue;
        char path[1200], err[128];
        snprintf(path, sizeof(path), "%s\\%s", t->root, FILES[i].name);
        Vec<char> raw = {};
        if (!fs_read(path, &raw, FILE_MAX * 4, err, sizeof(err)) || text_is_binary(raw.data, raw.count)) {
            vec_free(&raw);
            continue;
        }
        Vec<char> text = {};
        TextFormat fmt;
        if (text_decode(raw.data, raw.count, &text, &fmt)) text_to_lf(&text);
        vec_free(&raw);
        seen[i] = text;
    }
    for (u32 i = 0; i < ARRAY_COUNT(FILES); ++i) {
        const Vec<char>* f = &seen[i];
        if (!f->count || (FILES[i].native_mask & hbit(harness))) continue;
        // Same content as a file the harness reads itself (or one included already), or an @import shim: once is enough.
        bool dup = false;
        for (u32 j = 0; j < ARRAY_COUNT(FILES) && !dup; ++j) {
            if (j == i || !seen[j].count) continue;
            const bool same = seen[j].count == f->count && !memcmp(seen[j].data, f->data, f->count);
            if (same) dup = (FILES[j].native_mask & hbit(harness)) || j < i;
            else if (is_import_of(f, FILES[j].name) && !is_import_of(&seen[j], FILES[i].name)) dup = true;
            else if ((FILES[j].native_mask & hbit(harness)) && harness == HARNESS_CLAUDE && is_import_of(&seen[j], FILES[i].name)) dup = true;
        }
        if (dup) continue;
        char title[96];
        snprintf(title, sizeof(title), "%s (project root)", FILES[i].name);
        u32 n = f->count;
        if (n > FILE_MAX) n = FILE_MAX;
        section(&body, title, f->data, n);
        if (n < f->count) buf_append(&body, "[... cut]\n", 10);
    }
    for (Vec<char>& v : seen) vec_free(&v);
    char base[WORKTREE_BRANCH_CAP];
    if (t->use_worktrees && t->root && t->root[0] &&
        worktree_base_branch(t->root, t->bin_dir, WORKTREE_GIT_TIMEOUT_MS, base, sizeof(base))) {
        buf_append(&body, "\n", 1);
        worktree_rule_text(t->root, base, "##", &body);
    }
    section(&body, "Parallel work", PARALLEL_RULE, (u32)strlen(PARALLEL_RULE));
    section(&body, "Commits", COMMIT_RULE, (u32)strlen(COMMIT_RULE));

    char cli[1024];
    const bool has_peregrine = !t->hide_peregrine || peregrine_find_cli(t->bin_dir, cli, sizeof(cli));
    if (has_peregrine) {
        const char* pg = t->hide_peregrine ? PEREGRINE_OPT_IN : PEREGRINE_ACTIVE;
        section(&body, "Reverse engineering", pg, (u32)strlen(pg));
    }

    const char* roots[17];
    u32 nroots = 0;
    if (t->root && t->root[0]) roots[nroots++] = t->root;
    for (u32 i = 0; i < t->extra_root_count && nroots < ARRAY_COUNT(roots); ++i)
        if (t->extra_roots[i] && t->extra_roots[i][0]) roots[nroots++] = t->extra_roots[i];
    SkillList skills = {};
    skills_scan_ade(roots, nroots, &skills);
    u32 keep = 0;
    for (u32 i = 0; i < skills.items.count; ++i) {
        const Skill* s = &skills.items.data[i];
        if (s->scope == SKILL_BUNDLED) {
            if (harness != HARNESS_CLAUDE && !strcmp(s->name, "windows-from-bash")) continue;
            if (t->hide_browser && !strcmp(s->name, "ade-browser-testing")) continue;
            if (!has_peregrine && !strcmp(s->name, "peregrine")) continue;
        }
        if (s->scope != SKILL_PROJECT && native_project_skill(t, harness, s->name)) continue;
        if (keep != i) skills.items.data[keep] = *s;
        ++keep;
    }
    skills.items.count = keep;
    if (skills.items.count) {
        Vec<char> idx = {};
        buf_printf(&idx, "Read a matching skill's `SKILL.md` before starting the task:\n\n");
        skills_index_text(&skills, &idx, HARNESS_SKILLS_MAX, true);
        section(&body, "Skills", idx.data, idx.count);
        vec_free(&idx);
    }
    skills_free(&skills);

    buf_append(&body, "\n", 1);
    suggest_rule_text("##", &body);
    if (body.count) {
        buf_printf(out, "# Instructions from Overseer\n\nThe user runs you inside Overseer, a desktop app that shows your "
                        "messages, tool calls and diffs in a GUI. They saved these instructions there; follow them.\n");
        buf_append(out, body.data, body.count);
    }
    vec_free(&body);
}

static char* keep_str(Vec<char*>* keep, const char* s, u32 len) {
    char* d = (char*)malloc(len + 1);
    if (!d) return nullptr;
    memcpy(d, s, len);
    d[len] = 0;
    vec_push(keep, d);
    return d;
}

static void push_text(Vec<AcpBlock>* out, const char* text) {
    AcpBlock b = {};
    b.type = ACP_TEXT;
    b.text = text;
    vec_push(out, b);
}

u32 hprompt_blocks(HarnessConn* c, const Transcript* t, const char* context, Vec<AcpBlock>* out, Vec<char*>* keep) {
    out->count = 0;
    if (context && *context) push_text(out, context);
    if (!t->msgs.count) return out->count;
    const u32 m = t->msgs.count - 1;
    const AcpAgentInfo* info = acp_agent_info(c->client);
    for (u32 i = 0; i < t->msgs.data[m].part_count; ++i) {
        const Part* p = tr_part(t, m, i);
        AcpBlock b = {};
        if (p->kind == PART_TEXT) {
            if (!p->text) continue;
            push_text(out, tr_s(t, p->text));
        } else if (p->kind == PART_IMAGE && info->prompt_image && p->data) {
            b.type = ACP_IMAGE;
            b.mime = tr_s(t, p->text);
            b.data_b64 = tr_s(t, p->data);
            vec_push(out, b);
        } else if (p->kind == PART_DOCUMENT && info->prompt_embedded && p->data) {
            const char* name = p->name ? tr_s(t, p->name) : "document.pdf";
            Vec<char> uri = {};
            buf_printf(&uri, "attachment:///%s", name);
            b.type = ACP_RESOURCE;
            b.mime = tr_s(t, p->text);
            b.data_b64 = tr_s(t, p->data);
            b.uri = uri.data ? keep_str(keep, uri.data, uri.count) : "attachment:///document";
            vec_free(&uri);
            vec_push(out, b);
        } else if (p->kind == PART_IMAGE || p->kind == PART_DOCUMENT) {
            Vec<char> note = {};
            buf_printf(&note, "[Attachment %s left out: this agent doesn't accept %s input]", p->name ? tr_s(t, p->name) : "",
                       p->kind == PART_IMAGE ? "image" : "document");
            if (note.data) push_text(out, keep_str(keep, note.data, note.count));
            vec_free(&note);
        }
    }
    return out->count;
}

void hprompt_recap(const Transcript* t, Vec<char>* out) {
    out->count = 0;
    if (t->msgs.count < 2) return;
    const u32 last = t->msgs.count - 1;     // the new user message
    u32 first = last > RECAP_MSGS ? last - RECAP_MSGS : 0;
    Vec<char> body = {};
    for (u32 m = first; m < last; ++m) {
        const Msg* msg = &t->msgs.data[m];
        Vec<char> text = {};
        for (u32 i = 0; i < msg->part_count; ++i) {
            const Part* p = tr_part(t, m, i);
            if (p->kind != PART_TEXT || !p->text || (p->flags & PF_APP_NOTE)) continue;     // the agent starts with current instructions
            const char* s = tr_s(t, p->text);
            buf_append(&text, s, (u32)strlen(s));
            buf_append(&text, "\n", 1);
        }
        if (text.count) {
            u32 n = text.count;
            while (n && (text.data[n - 1] == '\n' || text.data[n - 1] == ' ')) --n;
            const bool cut = n > RECAP_MSG_MAX;
            if (cut) {
                n = RECAP_MSG_MAX;
                while (n && ((u8)text.data[n] & 0xC0) == 0x80) --n;     // UTF-8 boundary
            }
            buf_printf(&body, "%s: ", msg->role == ROLE_USER ? "User" : "Assistant");
            buf_append(&body, text.data, n);
            buf_append(&body, cut ? " [...]\n\n" : "\n\n", cut ? 8 : 2);
        }
        vec_free(&text);
    }
    if (body.count) {
        u32 start = 0;
        if (body.count > RECAP_MAX) {           // keep the most recent part
            start = body.count - RECAP_MAX;
            while (start < body.count && ((u8)body.data[start] & 0xC0) == 0x80) ++start;
        }
        buf_printf(out, "<conversation-so-far>\nThis conversation started earlier (in Overseer, possibly with another model). "
                        "Recap of the recent messages:\n\n");
        buf_append(out, body.data + start, body.count - start);
        buf_printf(out, "</conversation-so-far>\n");
    }
    vec_free(&body);
}
