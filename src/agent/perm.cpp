// Permission engine (see perm.h). Pure: no Win32.
#include "agent/perm.h"
#include "agent/glob.h"
#include "agent/tool.h"
#include "core/str.h"
#include <stdio.h>
#include <string.h>

namespace {
constexpr u32 MAX_PARTS = 32;
constexpr u32 CMD_CAP = 8192;

struct CmdParts {
    char buf[CMD_CAP];
    const char* part[MAX_PARTS];
    u32 count;
    bool subst;             // $( ), backticks, <( ), >( ): parts can't be checked statically
    bool overflow;          // too long / too many parts
};

struct Subject {
    bool has_path, valid, inside_root, inside_any;
    char abs[PATH_CAP];
    char text[PATH_CAP];    // root-relative ('/') when inside the root, else absolute with '/'
};
}  // namespace

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static void end_part(CmdParts* cp, char* start, char* end) {
    while (start < end && (is_space(*start) || *start == '(' || *start == '{' || *start == '!')) ++start;
    while (end > start && (is_space(end[-1]) || end[-1] == ')' || end[-1] == '}')) --end;
    *end = 0;
    if (start == end) return;
    if (cp->count == MAX_PARTS) { cp->overflow = true; return; }
    cp->part[cp->count++] = start;
}

// Splits a shell command at unquoted ; & | && || |& and newlines.
static void split_command(const char* cmd, CmdParts* cp) {
    cp->count = 0;
    cp->subst = cp->overflow = false;
    const size_t n = strlen(cmd);
    if (n >= CMD_CAP) { cp->overflow = true; return; }
    memcpy(cp->buf, cmd, n + 1);
    char* start = cp->buf;
    char quote = 0;
    for (char* s = cp->buf; *s; ++s) {
        const char c = *s;
        if (quote == '\'') {
            if (c == '\'') quote = 0;
            continue;
        }
        if (c == '\\' && s[1]) { ++s; continue; }
        if (c == '`' || (c == '$' && s[1] == '(') || ((c == '<' || c == '>') && s[1] == '(')) cp->subst = true;
        if (quote == '"') {
            if (c == '"') quote = 0;
            continue;
        }
        if (c == '\'' || c == '"') { quote = c; continue; }
        if (c == ';' || c == '&' || c == '|' || c == '\n') {
            if (c == '&' && s > cp->buf && (s[-1] == '>' || s[-1] == '<')) continue;      // 2>&1, >&2
            if (c == '&' && s[1] == '>') continue;                                          // &> file
            char* e = s;
            if ((c == '&' || c == '|') && (s[1] == c || (c == '|' && s[1] == '&'))) ++s;
            end_part(cp, start, e);
            start = s + 1;
        }
    }
    end_part(cp, start, start + strlen(start));
}

static bool pattern_is_abs(const char* p) {
    return (((p[0] | 0x20) >= 'a' && (p[0] | 0x20) <= 'z') && p[1] == ':') || ((p[0] == '/' || p[0] == '\\') && (p[1] == '/' || p[1] == '\\'));
}

static bool is_readonly(u32 flags) { return !(flags & (TOOL_WRITES | TOOL_EXEC | TOOL_NETWORK)); }

static void make_subject(const PermPolicy* p, const PermRequest* r, Subject* s) {
    *s = {};
    if (!r->path || !*r->path) return;
    s->has_path = true;
    s->valid = path_resolve(p->root, r->path, s->abs, PATH_CAP);
    if (!s->valid) {
        str_copy(s->text, PATH_CAP, r->path);
        return;
    }
    s->inside_root = p->root && *p->root && path_inside(s->abs, p->root);
    s->inside_any = s->inside_root;
    for (u32 i = 0; i < p->extra_root_count && !s->inside_any; ++i)
        if (p->extra_roots[i] && path_inside(s->abs, p->extra_roots[i])) s->inside_any = true;
    if (s->inside_root) {
        path_relative(p->root, s->abs, s->text, PATH_CAP);
    } else {
        const u32 n = str_copy(s->text, PATH_CAP, s->abs);
        for (u32 i = 0; i < n; ++i)
            if (s->text[i] == '\\') s->text[i] = '/';
    }
}

static bool tool_matches(const PermRule* rule, const PermRequest* r) {
    if (glob_match(rule->tool, r->tool)) return true;
    const bool has_path = r->path != nullptr;
    if (str_ieq(rule->tool, "edit")) return has_path && (r->flags & TOOL_WRITES);
    if (str_ieq(rule->tool, "read")) return has_path && is_readonly(r->flags);
    return false;
}

static bool path_rule_matches(const PermRule* rule, const Subject* s) {
    if (!s->valid) return false;
    if (pattern_is_abs(rule->pattern)) return glob_match(rule->pattern, s->text);
    return s->inside_root && glob_match(rule->pattern, s->text);
}

// deny / ask: any part (or the whole command) matching is enough.
static bool any_matches(const PermRule* rule, const PermRequest* r, const Subject* s, const CmdParts* cp) {
    if (!rule->pattern[0]) return true;
    if (r->command) {
        if (wild_match(rule->pattern, r->command)) return true;
        for (u32 i = 0; i < cp->count; ++i)
            if (wild_match(rule->pattern, cp->part[i])) return true;
        return false;
    }
    return s->has_path && path_rule_matches(rule, s);
}

static void rule_why(char* why, u32 cap, const char* lead, const PermRule* rule) {
    char text[400];
    perm_rule_print(rule, text, sizeof(text));
    snprintf(why, cap, "%s: %s", lead, text);
}

u8 perm_check(const PermPolicy* p, const PermRequest* r, char* why, u32 cap) {
    Subject s;
    make_subject(p, r, &s);
    static thread_local CmdParts cp;
    cp.count = 0;
    cp.subst = cp.overflow = false;
    if (r->command) split_command(r->command, &cp);

    const PermRule* deny = nullptr;
    const PermRule* ask = nullptr;
    const PermRule* allow = nullptr;
    u32 covered = 0;
    for (u32 i = 0; i < p->rule_count; ++i) {
        const PermRule* rule = &p->rules[i];
        if (!tool_matches(rule, r)) continue;
        if (rule->action == PA_DENY) {
            if (!deny && any_matches(rule, r, &s, &cp)) deny = rule;
        } else if (rule->action == PA_ASK) {
            if (!ask && any_matches(rule, r, &s, &cp)) ask = rule;
        } else if (!allow) {
            if (!rule->pattern[0]) allow = rule;
            else if (r->command) {
                for (u32 k = 0; k < cp.count; ++k)
                    if (wild_match(rule->pattern, cp.part[k])) covered |= 1u << k;
                if (!cp.subst && !cp.overflow && cp.count && covered == (cp.count == 32 ? 0xFFFFFFFFu : (1u << cp.count) - 1))
                    allow = rule;
            } else if (s.has_path && path_rule_matches(rule, &s)) {
                allow = rule;
            }
        }
    }
    const bool readonly = is_readonly(r->flags);
    if (deny) { rule_why(why, cap, "denied by rule", deny); return PA_DENY; }
    if (p->mode == PERM_PLAN && !readonly) {
        snprintf(why, cap, "plan mode: only read-only tools may run");
        return PA_DENY;
    }
    if (ask) { rule_why(why, cap, "rule asks", ask); return PA_ASK; }
    if (allow) { rule_why(why, cap, "allowed by rule", allow); return PA_ALLOW; }
    if (p->mode == PERM_FULL) { snprintf(why, cap, "full access mode"); return PA_ALLOW; }
    if (s.has_path && !s.inside_any) {
        snprintf(why, cap, s.valid ? "path outside the project folders: %s" : "unrecognized path: %s", s.text);
        return PA_ASK;
    }
    if (readonly) { snprintf(why, cap, "read-only tool"); return PA_ALLOW; }
    if ((r->flags & TOOL_EXEC)) { snprintf(why, cap, "running commands needs approval"); return PA_ASK; }
    if ((r->flags & TOOL_NETWORK)) { snprintf(why, cap, "network access needs approval"); return PA_ASK; }
    if (p->mode == PERM_AUTO_EDIT) { snprintf(why, cap, "auto-edit mode: file changes inside the project are allowed"); return PA_ALLOW; }
    snprintf(why, cap, "file changes need approval");
    return PA_ASK;
}

static bool plain_word(const char* s, u32 len) {
    if (!len || s[0] == '-') return false;
    for (u32 i = 0; i < len; ++i) {
        const char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == ':'))
            return false;
    }
    return true;
}

bool perm_rule_for_always(const PermPolicy* p, const PermRequest* r, PermRule* out) {
    *out = {};
    out->action = PA_ALLOW;
    if (r->command) {
        str_copy(out->tool, sizeof(out->tool), r->tool);
        static thread_local CmdParts cp;
        split_command(r->command, &cp);
        if (!cp.count) return false;
        const char* c = cp.part[0];
        const char* e1 = c;
        while (*e1 && !is_space(*e1)) ++e1;
        const char* w2 = e1;
        while (is_space(*w2)) ++w2;
        const char* e2 = w2;
        while (*e2 && !is_space(*e2)) ++e2;
        const u32 len = plain_word(w2, (u32)(e2 - w2)) ? (u32)(e2 - c) : (u32)(e1 - c);
        if (len + 2 > sizeof(out->pattern)) return false;
        memcpy(out->pattern, c, len);
        out->pattern[len] = '*';
        out->pattern[len + 1] = 0;
        return true;
    }
    if (r->path && *r->path) {
        str_copy(out->tool, sizeof(out->tool), (r->flags & TOOL_WRITES) ? "edit" : is_readonly(r->flags) ? "read" : r->tool);
        Subject s;
        make_subject(p, r, &s);
        if (!s.valid) return false;
        char* slash = strchr(s.text, '/');
        if (s.inside_root) {
            if (!strcmp(s.text, ".")) str_copy(out->pattern, sizeof(out->pattern), "**");
            else if (slash) { *slash = 0; snprintf(out->pattern, sizeof(out->pattern), "%s/**", s.text); }
            else str_copy(out->pattern, sizeof(out->pattern), s.text);
        } else {
            char* last = strrchr(s.text, '/');
            if (last && last > s.text && last[-1] != ':') *last = 0;
            else if (last) last[1] = 0;
            const u32 n = (u32)strlen(s.text);
            snprintf(out->pattern, sizeof(out->pattern), n && s.text[n - 1] == '/' ? "%s**" : "%s/**", s.text);
        }
        return true;
    }
    str_copy(out->tool, sizeof(out->tool), r->tool);
    return true;
}

static const char* const s_actions[] = { "allow", "ask", "deny" };
static const char* const s_modes[] = { "plan", "ask", "auto-edit", "full" };

bool perm_rule_parse(const char* line, PermRule* out, char* err, u32 cap) {
    *out = {};
    const char* s = line;
    while (is_space(*s)) ++s;
    const char* e = s;
    while (*e && !is_space(*e)) ++e;
    bool found = false;
    for (u32 i = 0; i < ARRAY_COUNT(s_actions); ++i)
        if ((size_t)(e - s) == strlen(s_actions[i]) && !strncmp(s, s_actions[i], e - s)) { out->action = (u8)i; found = true; }
    if (!found) { snprintf(err, cap, "expected allow / ask / deny"); return false; }
    s = e;
    while (is_space(*s)) ++s;
    e = s;
    while (*e && !is_space(*e)) ++e;
    if (e == s) { snprintf(err, cap, "missing tool name"); return false; }
    if ((size_t)(e - s) >= sizeof(out->tool)) { snprintf(err, cap, "tool name too long"); return false; }
    memcpy(out->tool, s, e - s);
    out->tool[e - s] = 0;
    s = e;
    while (is_space(*s)) ++s;
    e = s + strlen(s);
    while (e > s && is_space(e[-1])) --e;
    if ((size_t)(e - s) >= sizeof(out->pattern)) { snprintf(err, cap, "pattern too long"); return false; }
    memcpy(out->pattern, s, e - s);
    out->pattern[e - s] = 0;
    return true;
}

u32 perm_rule_print(const PermRule* r, char* out, u32 cap) {
    const char* a = r->action < ARRAY_COUNT(s_actions) ? s_actions[r->action] : "ask";
    const int n = snprintf(out, cap, r->pattern[0] ? "%s %s %s" : "%s %s", a, r->tool, r->pattern);
    return n < 0 ? 0 : (u32)n >= cap ? cap - 1 : (u32)n;
}

const char* perm_mode_name(u8 mode) { return mode < PERM_MODE_COUNT ? s_modes[mode] : "ask"; }

bool perm_mode_parse(const char* s, u8* mode) {
    for (u32 i = 0; i < PERM_MODE_COUNT; ++i)
        if (str_ieq(s, s_modes[i])) { *mode = (u8)i; return true; }
    return false;
}
