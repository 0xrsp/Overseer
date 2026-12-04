// Plan usage helpers (acct/plan_usage.h), pure: rate-limit events → windows, and the `/usage` text parser.
#include "acct/plan_usage.h"
#include "core/str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

namespace {

constexpr u32 LINE_MAX_BYTES = 512;

char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

bool has_word(const char* s, const char* w) {     // case-insensitive substring
    const size_t n = strlen(w);
    for (; *s; ++s) {
        size_t i = 0;
        while (i < n && s[i] && lower(s[i]) == lower(w[i])) ++i;
        if (i == n) return true;
    }
    return false;
}

const char* find_ci(const char* s, const char* w) {
    const size_t n = strlen(w);
    for (; *s; ++s) {
        size_t i = 0;
        while (i < n && s[i] && lower(s[i]) == lower(w[i])) ++i;
        if (i == n) return s;
    }
    return nullptr;
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }

// Copies `s[0..n)` without markdown emphasis / escapes / backticks, collapsing spaces, trimmed.
void clean(const char* s, u32 n, char* out, u32 cap) {
    u32 o = 0;
    bool space = false;
    for (u32 i = 0; i < n && o + 1 < cap; ++i) {
        char c = s[i];
        if (c == '\\' && i + 1 < n) c = s[++i];
        else if (c == '*' || c == '`' || c == '_') continue;
        if (c == ' ' || c == '\t') {
            space = o > 0;
            continue;
        }
        if (space && o + 2 < cap) out[o++] = ' ';
        space = false;
        out[o++] = c;
    }
    out[o] = 0;
}

// Drops trailing separators / bar glyphs / "used" from a label.
void trim_label(char* s) {
    u32 n = (u32)strlen(s);
    for (;;) {
        while (n && (s[n - 1] == ' ' || s[n - 1] == ':' || s[n - 1] == '-' || s[n - 1] == '|' || s[n - 1] == '(')) --n;
        // trailing UTF-8 punctuation / block glyphs (em dash, ·, █ ░ ▓ ...): any multi-byte char that isn't a letter
        if (n >= 3 && (u8)s[n - 3] == 0xE2) { n -= 3; continue; }
        if (n >= 2 && (u8)s[n - 2] == 0xC2) { n -= 2; continue; }
        break;
    }
    s[n] = 0;
}

const char* const MONTHS[] = { "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec" };

i32 month_of(const char* s) {
    if (!s[0] || !s[1] || !s[2]) return -1;
    for (i32 m = 0; m < 12; ++m)
        if (lower(s[0]) == MONTHS[m][0] && lower(s[1]) == MONTHS[m][1] && lower(s[2]) == MONTHS[m][2]) return m;
    return -1;
}

u32 read_num(const char** p, u32 max_digits) {
    u32 v = 0, d = 0;
    while (is_digit(**p) && d < max_digits) {
        v = v * 10 + (u32)(**p - '0');
        ++*p;
        ++d;
    }
    return d ? v : ~0u;
}

// "Dec 4, 2:30 PM PST", "2:30pm (Europe/Berlin)", "Dec 9", "Dec 9, 2026 9am", "14:30" → unix ms (local time).
bool parse_reset(const char* s, u64 now_ms, u64* out) {
    const char* p = s;
    while (*p == ' ' || *p == '\t') ++p;
    if (lower(p[0]) == 'i' && lower(p[1]) == 'n' && p[2] == ' ') return false;     // relative ("in 3h"): not attempted
    if (lower(p[0]) == 'a' && lower(p[1]) == 't' && p[2] == ' ') p += 3;
    i32 month = month_of(p), day = -1, year = -1;
    if (month >= 0) {
        while (*p && *p != ' ' && !is_digit(*p)) ++p;
        while (*p == ' ') ++p;
        const u32 d = read_num(&p, 2);
        if (d == ~0u || d < 1 || d > 31) return false;
        day = (i32)d;
        if (*p == ',') ++p;
        while (*p == ' ') ++p;
        const char* save = p;
        const u32 y = read_num(&p, 4);
        if (y != ~0u && y >= 2000 && y < 2200 && (*p == ',' || *p == ' ' || !*p)) {
            year = (i32)y;
            if (*p == ',') ++p;
            while (*p == ' ') ++p;
        } else {
            p = save;
        }
        if (lower(p[0]) == 'a' && lower(p[1]) == 't' && p[2] == ' ') p += 3;
    }
    i32 hour = -1, minute = 0;
    {
        const char* q = p;
        const u32 h = read_num(&q, 2);
        if (h != ~0u && h < 24) {
            u32 m = 0;
            if (*q == ':') {
                ++q;
                m = read_num(&q, 2);
                if (m == ~0u || m > 59) m = ~0u;
            }
            if (m != ~0u) {
                while (*q == ' ') ++q;
                const char a = lower(q[0]);
                i32 hh = (i32)h;
                if ((a == 'a' || a == 'p') && lower(q[1]) == 'm') {
                    if (h < 1 || h > 12) return false;
                    hh = (i32)(h % 12) + (a == 'p' ? 12 : 0);
                } else if (q == p + 1 || q == p + 2) {
                    hh = -1;        // a bare number without ":mm" / am / pm isn't a time
                }
                if (hh >= 0) {
                    hour = hh;
                    minute = (i32)m;
                }
            }
        }
    }
    if (month < 0 && hour < 0) return false;
    const time_t now = (time_t)(now_ms / 1000);
    struct tm lt;
    if (localtime_s(&lt, &now)) return false;
    struct tm t = lt;
    t.tm_sec = 0;
    t.tm_isdst = -1;
    t.tm_hour = hour >= 0 ? hour : 0;
    t.tm_min = hour >= 0 ? minute : 0;
    if (month >= 0) {
        t.tm_mon = month;
        t.tm_mday = day;
        if (year >= 0) t.tm_year = year - 1900;
    }
    time_t r = mktime(&t);
    if (r == (time_t)-1) return false;
    if (month < 0) {
        if (r + 60 < now) r += 24 * 3600;          // a time that passed today: tomorrow
    } else if (year < 0 && r + 2 * 24 * 3600 < now) {      // long past this year: next year
        t = lt;
        t.tm_sec = 0;
        t.tm_isdst = -1;
        t.tm_hour = hour >= 0 ? hour : 0;
        t.tm_min = hour >= 0 ? minute : 0;
        t.tm_mon = month;
        t.tm_mday = day;
        t.tm_year = lt.tm_year + 1;
        r = mktime(&t);
        if (r == (time_t)-1) return false;
    }
    *out = (u64)r * 1000;
    return true;
}

u8 classify(const char* label, char* norm, u32 cap) {
    if (has_word(label, "5-hour") || has_word(label, "5 hour") || has_word(label, "5h") || has_word(label, "session")) {
        str_copy(norm, cap, "5-hour");
        return PW_SESSION;
    }
    if (has_word(label, "extra") || has_word(label, "overage")) {
        str_copy(norm, cap, "Extra usage");
        return PW_OVERAGE;
    }
    if (has_word(label, "week") || has_word(label, "7-day") || has_word(label, "7 day")) {
        static const char* const MODELS[] = { "opus", "sonnet", "haiku", "fable", "mythos" };
        for (const char* m : MODELS)
            if (has_word(label, m)) {
                // "Weekly · <the model part as written>": after the last "·" / "(" when present, else the family.
                const char* part = nullptr;
                for (const char* q = label; *q; ++q)
                    if (((u8)q[0] == 0xC2 && (u8)q[1] == 0xB7) || *q == '(') part = q;
                char name[40];
                if (part) {
                    part += (*part == '(') ? 1 : 2;
                    while (*part == ' ') ++part;
                    str_copy(name, sizeof(name), part);
                    const u32 n = (u32)strlen(name);
                    if (n && name[n - 1] == ')') name[n - 1] = 0;
                } else {
                    snprintf(name, sizeof(name), "%c%s", m[0] - 32, m + 1);
                }
                snprintf(norm, cap, "Weekly \xC2\xB7 %s", name);
                return PW_WEEK_MODEL;
            }
        str_copy(norm, cap, "Weekly");
        return PW_WEEK;
    }
    str_copy(norm, cap, label);
    return PW_OTHER;
}

// The first "<number>%" in s: its start (pct set), or null.
const char* find_pct(const char* s, f32* pct) {
    for (const char* p = s; *p; ++p) {
        if (!is_digit(*p) || (p > s && (is_digit(p[-1]) || p[-1] == '.'))) continue;
        const char* q = p;
        f64 v = 0;
        while (is_digit(*q)) v = v * 10 + (*q++ - '0');
        if (*q == '.' && is_digit(q[1])) {
            f64 f = 0.1;
            for (++q; is_digit(*q); ++q, f *= 0.1) v += (*q - '0') * f;
        }
        if (*q == '%' && v <= 100.0) {
            *pct = (f32)v;
            return p;
        }
    }
    return nullptr;
}

void set_reset(PlanWindow* w, const char* text, u64 now_ms) {
    char t[96];
    clean(text, (u32)strlen(text), t, sizeof(t));
    trim_label(t);
    u64 ms = 0;
    if (parse_reset(t, now_ms, &ms)) w->resets_ms = ms;
    else str_copy(w->resets_text, sizeof(w->resets_text), t);
}

}  // namespace

f32 plan_pct(f64 u) {
    if (!(u >= 0.0)) return -1.0f;
    const f64 p = u <= 1.0 ? u * 100.0 : u;
    return p > 100.0 ? 100.0f : (f32)p;
}

u8 plan_kind_of_type(const char* type, char* label, u32 cap) {
    struct Row { const char* type; u8 kind; const char* label; };
    static const Row ROWS[] = {
        { "five_hour", PW_SESSION, "5-hour" },
        { "seven_day", PW_WEEK, "Weekly" },
        { "seven_day_opus", PW_WEEK_MODEL, "Weekly \xC2\xB7 Opus" },
        { "seven_day_sonnet", PW_WEEK_MODEL, "Weekly \xC2\xB7 Sonnet" },
        { "seven_day_overage_included", PW_WEEK, "Weekly" },
        { "overage", PW_OVERAGE, "Extra usage" },
    };
    for (const Row& r : ROWS)
        if (type && !strcmp(type, r.type)) {
            str_copy(label, cap, r.label);
            return r.kind;
        }
    str_copy(label, cap, type && *type ? type : "Limit");
    return PW_OTHER;
}

const PlanWindow* plan_window(const PlanUsage* p, u8 kind) {
    for (u32 i = 0; i < p->win_count && i < PLAN_WIN_MAX; ++i)
        if (p->win[i].kind == kind) return &p->win[i];
    return nullptr;
}

const PlanWindow* plan_window_max(const PlanUsage* p) {
    const PlanWindow* best = nullptr;
    for (u32 i = 0; i < p->win_count && i < PLAN_WIN_MAX; ++i)
        if (p->win[i].pct >= 0 && (!best || p->win[i].pct > best->pct)) best = &p->win[i];
    return best;
}

void plan_apply_rate(PlanUsage* p, const PlanRateEvent* e, u64 now_ms) {
    p->status = e->status;
    str_copy(p->status_type, sizeof(p->status_type), e->type);
    p->time_ms = now_ms;
    const f32 pct = plan_pct(e->utilization);
    if (!e->type[0] || (pct < 0 && !e->resets_ms)) return;
    char label[48];
    const u8 kind = plan_kind_of_type(e->type, label, sizeof(label));
    PlanWindow* w = nullptr;
    for (u32 i = 0; i < p->win_count && !w; ++i)
        if (p->win[i].kind == kind && (kind != PW_WEEK_MODEL || !strcmp(p->win[i].label, label))) w = &p->win[i];
    if (!w) {
        if (p->win_count >= PLAN_WIN_MAX) return;
        w = &p->win[p->win_count++];
        memset(w, 0, sizeof(*w));
        w->kind = kind;
        w->pct = -1.0f;
        str_copy(w->label, sizeof(w->label), label);
    }
    if (pct >= 0) w->pct = pct;
    if (e->resets_ms) {
        w->resets_ms = e->resets_ms;
        w->resets_text[0] = 0;
    }
    p->windows_ms = now_ms;
}

bool plan_parse_usage_text(const char* text, u32 len, u64 now_ms, PlanUsage* out) {
    out->win_count = 0;
    out->plan[0] = out->extra[0] = 0;
    if (!text) return false;
    bool stop_windows = false;
    PlanWindow* pending_reset = nullptr;        // a window whose reset may be on the next line
    char prev_label[96] = "";                   // a line without a number: the label of a bar on the next line
    for (u32 start = 0; start < len;) {
        u32 end = start;
        while (end < len && text[end] != '\n') ++end;
        char line[LINE_MAX_BYTES];
        u32 n = end - start < sizeof(line) - 1 ? end - start : (u32)sizeof(line) - 1;
        memcpy(line, text + start, n);
        if (n && line[n - 1] == '\r') --n;
        line[n] = 0;
        for (u32 i = 0; i < n; ++i)
            if (!line[i]) line[i] = ' ';
        start = end + 1;
        const char* s = line;
        while (*s == ' ' || *s == '\t') ++s;
        if (!*s) continue;
        if (s[0] == '#') {
            if (has_word(s, "this session") || has_word(s, "what")) stop_windows = true;
            else if (has_word(s, "limits")) stop_windows = false;
            pending_reset = nullptr;
            continue;
        }
        if (!out->plan[0] && has_word(s, "subscription")) {
            const char* c = find_ci(s, "claude ");
            const char* e = find_ci(s, " subscription");
            if (c && e && e > c + 7) {
                c += 7;
                clean(c, (u32)(e - c), out->plan, sizeof(out->plan));
            }
            continue;
        }
        if (s[0] == '|' || s[0] == '`' || (s[0] == '-' && s[1] == ' ') || (s[0] == '>' && !has_word(s, "%"))) continue;
        const char* resets = find_ci(s, "resets");
        if (pending_reset && resets == s) {        // "Resets 2:30pm" on its own line under the window
            set_reset(pending_reset, s + 6, now_ms);
            pending_reset = nullptr;
            continue;
        }
        pending_reset = nullptr;
        if (has_word(s, "xtra usage") && !out->extra[0]) clean(s, (u32)strlen(s), out->extra, sizeof(out->extra));
        if (stop_windows) continue;
        f32 pct = -1.0f;
        const char* at = find_pct(s, &pct);
        if (!at) {
            clean(s, (u32)strlen(s), prev_label, sizeof(prev_label));
            trim_label(prev_label);
            continue;
        }
        if (out->win_count >= PLAN_WIN_MAX) continue;
        // Label: the first **bold** run when the line starts with one, else the text before the number, else the
        // line before (a bar line under its title).
        char raw[96];
        const char* b0 = s[0] == '*' && s[1] == '*' ? s + 2 : nullptr;
        const char* b1 = b0 ? strstr(b0, "**") : nullptr;
        if (b1 && b1 < at) clean(b0, (u32)(b1 - b0), raw, sizeof(raw));
        else clean(s, (u32)(at - s), raw, sizeof(raw));
        trim_label(raw);
        if (!raw[0]) str_copy(raw, sizeof(raw), prev_label);
        prev_label[0] = 0;
        if (!raw[0]) continue;
        PlanWindow* w = &out->win[out->win_count++];
        memset(w, 0, sizeof(*w));
        w->kind = classify(raw, w->label, sizeof(w->label));
        w->pct = pct;
        if (resets && resets > at) set_reset(w, resets + 6, now_ms);
        else pending_reset = w;
    }
    if (out->win_count) out->windows_ms = now_ms;
    return out->win_count > 0;
}
