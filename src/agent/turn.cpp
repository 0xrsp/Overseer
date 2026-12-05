// Turn inputs: deep copies of the TurnContext and the user's message, and the user message parts.
#include "agent/loop_internal.h"
#include "zc/json.h"
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 ATT_MAX = 32;
constexpr u32 ATT_BYTES_MAX = 48u * 1024 * 1024;   // one attachment (base64 or text)

char* dup(const char* s) {
    if (!s) return nullptr;
    const size_t n = strnlen(s, ATT_BYTES_MAX);
    char* d = (char*)malloc(n + 1);
    if (!d) return nullptr;
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

bool starts_with(const char* s, const char* p) { return s && !strncmp(s, p, strlen(p)); }

}  // namespace

bool turn_copy(TurnCopy* o, const TurnContext* in) {
    *o = {};
    o->account = in->account;
    o->root = dup(in->root ? in->root : "");
    if (in->extra_root_count && in->extra_roots) {
        o->extra_roots = (char**)calloc(in->extra_root_count, sizeof(char*));
        if (o->extra_roots) {
            for (u32 i = 0; i < in->extra_root_count; ++i)
                if (in->extra_roots[i]) o->extra_roots[o->extra_root_count++] = dup(in->extra_roots[i]);
        }
    }
    if (in->rule_count && in->rules) {
        o->rules = (PermRule*)malloc(sizeof(PermRule) * in->rule_count);
        if (o->rules) {
            memcpy(o->rules, in->rules, sizeof(PermRule) * in->rule_count);
            o->rule_count = in->rule_count;
        }
    }
    o->global_instructions = dup(in->global_instructions ? in->global_instructions : "");
    o->project_instructions = dup(in->project_instructions ? in->project_instructions : "");
    o->read_agents_md = in->read_agents_md;
    o->read_claude_md = in->read_claude_md;
    o->read_gemini_md = in->read_gemini_md;
    o->bash_path = dup(in->bash_path);
    o->bin_dir = dup(in->bin_dir);
    o->preamble_override = dup(in->preamble_override);
    o->web_search = in->web_search;
    o->use_worktrees = in->use_worktrees;
    o->watch_ci = in->watch_ci;
    o->hide_browser = in->hide_browser;
    o->hide_peregrine = in->hide_peregrine;
    return o->root && o->global_instructions && o->project_instructions;
}

void turn_free(TurnCopy* t) {
    free(t->root);
    for (u32 i = 0; i < t->extra_root_count; ++i) free(t->extra_roots[i]);
    free(t->extra_roots);
    free(t->rules);
    free(t->global_instructions);
    free(t->project_instructions);
    free(t->bash_path);
    free(t->bin_dir);
    free(t->preamble_override);
    *t = {};
}

PendingMsg* pending_make(const char* text, const Attachment* att, u32 n, const TurnContext* ctx) {
    PendingMsg* p = (PendingMsg*)calloc(1, sizeof(PendingMsg));
    if (!p) return nullptr;
    bool ok = turn_copy(&p->ctx, ctx);
    p->text = dup(text ? text : "");
    ok = ok && p->text;
    if (n > ATT_MAX) n = ATT_MAX;
    if (n && att) {
        p->atts = (PendingAtt*)calloc(n, sizeof(PendingAtt));
        ok = ok && p->atts;
        for (u32 i = 0; ok && i < n; ++i) {
            PendingAtt* a = &p->atts[p->att_count++];
            a->mime = dup(att[i].mime ? att[i].mime : "application/octet-stream");
            a->data_b64 = dup(att[i].data_b64);
            a->text = dup(att[i].text);
            a->name = dup(att[i].name ? att[i].name : "attachment");
            ok = a->mime && a->name && (!att[i].data_b64 || a->data_b64) && (!att[i].text || a->text);
        }
    }
    if (!ok) {
        pending_free(p);
        return nullptr;
    }
    return p;
}

void pending_free(PendingMsg* p) {
    if (!p) return;
    turn_free(&p->ctx);
    free(p->text);
    for (u32 i = 0; i < p->att_count; ++i) {
        free(p->atts[i].mime);
        free(p->atts[i].data_b64);
        free(p->atts[i].text);
        free(p->atts[i].name);
    }
    free(p->atts);
    free(p);
}

static bool add_media(Transcript* t, u32 m, u8 kind, const PendingAtt* a) {
    const u32 mime = tr_str(t, a->mime), data = tr_str(t, a->data_b64), name = tr_str(t, a->name);
    Part* part = tr_add_part(t, m, kind);
    if (!part) return false;
    part->text = mime;
    part->data = data;
    part->name = name;
    return true;
}

u32 turn_add_user_msg(Transcript* t, const PendingMsg* p, const char* note, u32 note_len) {
    const u32 m = tr_add_msg(t, ROLE_USER, PROV_NONE, p->ctx.account.id);
    if (m == ~0u) return m;
    if (note && note_len && tr_add_text(t, m, note, note_len)) t->parts.data[t->parts.count - 1].flags |= PF_APP_NOTE;
    if (p->text[0]) tr_add_text(t, m, p->text);
    for (u32 i = 0; i < p->att_count; ++i) {
        const PendingAtt* a = &p->atts[i];
        if (a->data_b64 && a->data_b64[0] && starts_with(a->mime, "image/")) {
            add_media(t, m, PART_IMAGE, a);
        } else if (a->data_b64 && a->data_b64[0] && !strcmp(a->mime, "application/pdf")) {
            add_media(t, m, PART_DOCUMENT, a);
        } else if (a->text) {
            // A named text part: shown as an attachment chip, sent as text.
            Vec<char> s = {};
            buf_printf(&s, "Attached file: %s\n\n", a->name);
            buf_append(&s, a->text, (u32)strlen(a->text));
            const u32 text = tr_str(t, s.data, s.count), name = tr_str(t, a->name);
            if (Part* part = tr_add_part(t, m, PART_TEXT)) {
                part->text = text;
                part->name = name;
            }
            vec_free(&s);
        } else {
            Vec<char> s = {};
            buf_printf(&s, "Attachment %s skipped: %s isn't supported", a->name, a->mime);
            if (s.count) tr_add_notice(t, m, s.data);
            vec_free(&s);
        }
    }
    return m;
}

u32 turn_user_count(const Transcript* t, u32 count) {
    if (count > t->msgs.count) count = t->msgs.count;
    u32 n = 0;
    for (u32 i = 0; i < count; ++i) n += t->msgs.data[i].role == ROLE_USER;
    return n;
}
