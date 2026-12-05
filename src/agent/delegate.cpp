// Pure parts of agents managing agent sessions (see delegate.h).
#include "agent/delegate.h"
#include "agent/fsutil.h"
#include "agent/glob.h"
#include "agent/perm.h"
#include "browser/url_input.h"
#include "core/json.h"
#include "core/str.h"
#include <stdio.h>
#include <string.h>

// ---- authority --------------------------------------------------------------------------------------------

static bool covered(const DelegateScope* caller, const DelegateScope* target) {
    if (target->scratch) return true;
    if (!target->root_count) return false;
    for (u32 i = 0; i < target->root_count; ++i) {
        bool in = false;
        for (u32 k = 0; k < caller->root_count && !in; ++k) in = path_inside(target->roots[i], caller->roots[k]);
        if (!in) return false;
    }
    return true;
}

bool delegate_covers(const DelegateScope* caller, const DelegateScope* target) { return covered(caller, target); }

u8 delegate_max_mode(const DelegateScope* caller, const DelegateScope* target) {
    const u8 mode = caller->mode < PERM_MODE_COUNT ? caller->mode : (u8)PERM_PLAN;
    if (mode == PERM_FULL) return PERM_FULL;
    if (mode >= PERM_AUTO_EDIT && !covered(caller, target)) return PERM_ASK;
    return mode;
}

bool delegate_allowed(const DelegateScope* caller, const DelegateScope* target, char* why, u32 cap) {
    const u8 max = delegate_max_mode(caller, target);
    if (target->mode <= max) {
        if (cap) why[0] = 0;
        return true;
    }
    const u8 cm = caller->mode < PERM_MODE_COUNT ? caller->mode : (u8)PERM_PLAN;
    if (max < cm)
        snprintf(why, cap, "mode %s needs access to that folder, which your session (mode %s) doesn't have: at most %s there",
                 perm_mode_name(target->mode), perm_mode_name(cm), perm_mode_name(max));
    else
        snprintf(why, cap, "mode %s is above your session's own mode (%s)", perm_mode_name(target->mode), perm_mode_name(cm));
    return false;
}

// ---- browser URLs -----------------------------------------------------------------------------------------

static bool scheme_is(const char* url, u32 slen, const char* s) {
    if (slen != (u32)strlen(s)) return false;
    for (u32 i = 0; i < slen; ++i)
        if ((url[i] >= 'A' && url[i] <= 'Z' ? url[i] - 'A' + 'a' : url[i]) != s[i]) return false;
    return true;
}

bool delegate_url_allowed(const DelegateScope* caller, const char* url, char* why, u32 cap) {
    if (cap) why[0] = 0;
    if (caller->mode == PERM_FULL) return true;
    if (!url) url = "";
    u32 slen = 0;
    while (url[slen] && url[slen] != ':' && url[slen] != '/' && url[slen] != '?' && url[slen] != '#') ++slen;
    if (url[slen] != ':') {
        snprintf(why, cap, "\"%.200s\" is not an absolute URL", url);
        return false;
    }
    const char* rest = url + slen + 1;
    static const char* const WEB[] = { "http", "https", "ws", "wss", "data", "blob" };
    for (const char* w : WEB)
        if (scheme_is(url, slen, w)) return true;
    if (scheme_is(url, slen, "about")) {
        // about:blank / about:srcdoc only: other about: pages are browser-internal (rewritten to chrome:).
        u32 n = 0;
        while (rest[n] && rest[n] != '?' && rest[n] != '#') ++n;
        if ((n == 5 && !strncmp(rest, "blank", 5)) || (n == 6 && !strncmp(rest, "srcdoc", 6))) return true;
    } else if (scheme_is(url, slen, "view-source")) {
        return delegate_url_allowed(caller, rest, why, cap);
    } else if (scheme_is(url, slen, "file")) {
        char raw[1024], path[1024];
        if (!url_file_path(url, raw, sizeof(raw)) || !path_resolve("C:\\", raw, path, sizeof(path))) {
            snprintf(why, cap, "\"%.200s\" is not a local file path the browser may open", url);
            return false;
        }
        // Inside by name and still inside with links followed (a junction in the project may point anywhere).
        char real[1024];
        if (caller->mode < PERM_MODE_COUNT)
            for (u32 i = 0; i < caller->root_count; ++i)
                if (path_inside(path, caller->roots[i]) && fs_confine(caller->roots[i], path, real, sizeof(real))) return true;
        snprintf(why, cap, "%.300s is outside your session's folders (a local file is read like a file: only full mode opens "
                           "any)", path);
        return false;
    }
    snprintf(why, cap, "%.*s: pages are browser-internal; only full mode opens them", (int)(slen < 40 ? slen : 40), url);
    return false;
}

// ---- references -------------------------------------------------------------------------------------------

static bool id_ok(const char* s, u32 n) {
    if (!n || n > 64 || s[0] == '.') return false;
    for (u32 i = 0; i < n; ++i) {
        const char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}

bool delegate_parse_ref(const char* ref, char* project, u32 project_cap, char* id, u32 id_cap) {
    if (project_cap) project[0] = 0;
    if (id_cap) id[0] = 0;
    if (!ref) return false;
    while (*ref == ' ') ++ref;
    u32 len = (u32)strlen(ref);
    while (len && ref[len - 1] == ' ') --len;
    const char* slash = (const char*)memchr(ref, '/', len);
    const char* sid = slash ? slash + 1 : ref;
    const u32 plen = slash ? (u32)(slash - ref) : 0, ilen = len - (u32)(sid - ref);
    if ((slash && !id_ok(ref, plen)) || !id_ok(sid, ilen) || plen >= project_cap || ilen >= id_cap) return false;
    memcpy(project, ref, plen);
    project[plen] = 0;
    memcpy(id, sid, ilen);
    id[ilen] = 0;
    return true;
}

// ---- transcript text --------------------------------------------------------------------------------------

static u32 utf8_floor(const char* s, u32 n) {      // n moved back to a character boundary
    while (n && ((u8)s[n] & 0xC0) == 0x80) --n;
    return n;
}

static void put_cut(Vec<char>* out, const char* s, u32 len, u32 max) {
    if (len <= max) {
        buf_append(out, s, len);
        return;
    }
    buf_append(out, s, utf8_floor(s, max));
    buf_append(out, "...", 3);
}

static void one_line(Vec<char>* out, const char* s, u32 max) {     // newlines → spaces, cut
    const u32 len = (u32)strlen(s);
    const u32 n = len > max ? utf8_floor(s, max) : len;
    for (u32 i = 0; i < n; ++i) {
        const char c = s[i] == '\n' || s[i] == '\r' || s[i] == '\t' ? ' ' : s[i];
        buf_append(out, &c, 1);
    }
    if (n < len) buf_append(out, "...", 3);
}

static u32 last_user(const Transcript* t) {      // index of the last user message with text; msgs.count when none
    for (u32 m = t->msgs.count; m-- > 0;) {
        if (t->msgs.data[m].role != ROLE_USER) continue;
        for (u32 i = 0; i < t->msgs.data[m].part_count; ++i)
            if (tr_part(t, m, i)->kind == PART_TEXT) return m;
    }
    return t->msgs.count;
}

void delegate_last_reply(const Transcript* t, u32 max_chars, Vec<char>* out) {
    const u32 from = last_user(t);
    Vec<char> all = {};
    for (u32 m = from == t->msgs.count ? 0 : from + 1; m < t->msgs.count; ++m) {
        if (t->msgs.data[m].role != ROLE_ASSISTANT) continue;
        for (u32 i = 0; i < t->msgs.data[m].part_count; ++i) {
            const Part* p = tr_part(t, m, i);
            if (p->kind != PART_TEXT || !p->text) continue;
            const char* s = tr_s(t, p->text);
            if (!*s) continue;
            if (all.count) buf_append(&all, "\n\n", 2);
            buf_append(&all, s, (u32)strlen(s));
        }
    }
    if (all.count > max_chars) {
        put_cut(out, all.data, all.count, max_chars);
        char note[96];
        snprintf(note, sizeof(note), "\n[reply cut at %u of %u characters: chat_read shows more]", max_chars, all.count);
        buf_append(out, note, (u32)strlen(note));
    } else {
        buf_append(out, all.data, all.count);
    }
    vec_free(&all);
}

static void message_text(const Transcript* t, u32 m, Vec<char>* out) {
    const Msg* g = &t->msgs.data[m];
    char head[64];
    snprintf(head, sizeof(head), "[%s]\n", g->role == ROLE_USER ? "user" : "assistant");
    buf_append(out, head, (u32)strlen(head));
    for (u32 i = 0; i < g->part_count; ++i) {
        const Part* p = tr_part(t, m, i);
        switch (p->kind) {
            case PART_TEXT: {
                const char* s = tr_s(t, p->text);
                if (!*s) break;
                buf_append(out, s, (u32)strlen(s));
                buf_append(out, "\n", 1);
                break;
            }
            case PART_TOOL_CALL:
                buf_append(out, "> tool ", 7);
                one_line(out, tr_s(t, p->name), 64);
                buf_append(out, " ", 1);
                one_line(out, tr_s(t, p->args), 200);
                buf_append(out, "\n", 1);
                break;
            case PART_TOOL_RESULT: {
                const char* s = tr_s(t, p->text);
                if (p->flags & PF_ERROR) {
                    buf_append(out, "< error: ", 9);
                    one_line(out, s, 200);
                } else {
                    char n[64];
                    snprintf(n, sizeof(n), "< result (%u chars): ", (u32)strlen(s));
                    buf_append(out, n, (u32)strlen(n));
                    one_line(out, s, 120);
                }
                buf_append(out, "\n", 1);
                break;
            }
            case PART_IMAGE: buf_append(out, "[image]\n", 8); break;
            case PART_DOCUMENT: buf_append(out, "[document]\n", 11); break;
            case PART_NOTICE: {
                const char* s = tr_s(t, p->text);
                if (!*s) break;
                buf_append(out, "(", 1);
                one_line(out, s, 200);
                buf_append(out, ")\n", 2);
                break;
            }
            default: break;     // thinking: left out
        }
    }
}

void delegate_excerpt(const Transcript* t, u32 messages, u32 max_chars, Vec<char>* out) {
    const u32 count = t->msgs.count;
    const u32 from = messages < count ? count - messages : 0;
    Vec<char> all = {};
    for (u32 m = from; m < count; ++m) {
        if (all.count) buf_append(&all, "\n", 1);
        message_text(t, m, &all);
    }
    if (from) {
        char note[96];
        snprintf(note, sizeof(note), "[%u earlier message%s not shown]\n\n", from, from == 1 ? "" : "s");
        buf_append(out, note, (u32)strlen(note));
    }
    if (all.count > max_chars) {        // keep the newest part, starting at a line
        u32 start = all.count - max_chars;
        while (start < all.count && all.data[start - 1] != '\n') ++start;
        if (start == all.count) start = utf8_floor(all.data, all.count - max_chars);
        char note[96];
        snprintf(note, sizeof(note), "[... %u earlier characters cut]\n", start);
        buf_append(out, note, (u32)strlen(note));
        buf_append(out, all.data + start, all.count - start);
    } else {
        buf_append(out, all.data, all.count);
    }
    vec_free(&all);
}
