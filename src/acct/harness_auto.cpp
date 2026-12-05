// Default-login harness accounts and vendor login status (acct/harness_auto.h). Nothing here reads a vendor login:
// the status comes from the vendor's own command.
#include "acct/harness_auto.h"
#include "acct/harness_detect.h"
#include "zc/proc.h"
#include "zc/json.h"
#include "zc/str.h"
#include "llm/transcript.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 LOGIN_SLOTS = 64;
constexpr u32 LOGIN_TIMEOUT_MS = 20000;
constexpr u32 LOGIN_RUNNING_MAX = 4;

struct LoginSlot {
    u32 account;            // 0 = free
    bool running;
    bool have;              // st holds a finished check
    bool discard;           // forgotten while running: drop that result
    u64 used_ms;            // for eviction
    HarnessLogin st;
};

struct LoginCache {
    SRWLOCK lock;
    LoginSlot slots[LOGIN_SLOTS];
    u32 running;
};

LoginCache g_login = { SRWLOCK_INIT };

struct LoginJob {
    Account a;
    void (*wake)();
};

// First line of `text` (printable bytes only) into out.
void first_line(const char* text, u32 len, char* out, u32 cap) {
    u32 n = 0;
    const char* c = text;
    const char* end = text + len;
    while (c < end && (*c == '\r' || *c == '\n' || *c == ' ')) ++c;
    for (; c < end && *c && *c != '\n' && *c != '\r' && n + 1 < cap; ++c)
        if ((u8)*c >= 0x20) out[n++] = *c;
    out[n] = 0;
}

bool contains(const char* text, u32 len, const char* needle) {
    const u32 n = (u32)strlen(needle);
    for (u32 i = 0; i + n <= len; ++i)
        if (!_strnicmp(text + i, needle, n)) return true;
    return false;
}

// `claude auth status --json`: {"loggedIn": bool, "authMethod": "...", "email": "...", "subscriptionType": "..."}
// (extra text around the object is tolerated).
bool parse_claude_json(const char* text, u32 len, HarnessLogin* out) {
    u32 a = 0, b = len;
    while (a < len && text[a] != '{') ++a;
    while (b > a && text[b - 1] != '}') --b;
    if (b <= a) return false;
    JsonDoc d = {};
    bool ok = json_parse(&d, text + a, b - a) && json_kind(&d, 0) == JSON_OBJECT;
    bool in = false;
    ok = ok && json_bool(&d, json_get(&d, 0, "loggedIn"), &in);
    if (ok) {
        out->state = in ? HLOGIN_SIGNED_IN : HLOGIN_SIGNED_OUT;
        if (in) {
            str_copy(out->who, sizeof(out->who), json_str(&d, json_get(&d, 0, "email")));
            const char* m = json_str(&d, json_get(&d, 0, "authMethod"));
            const char* sub = json_str(&d, json_get(&d, 0, "subscriptionType"));
            if (m[0] && strcmp(m, "none")) str_copy(out->method, sizeof(out->method), m);
            if (sub[0]) {
                if (out->method[0]) str_append(out->method, sizeof(out->method), " · ");
                str_append(out->method, sizeof(out->method), sub);
            }
        }
    }
    json_free(&d);
    return ok;
}

u32 slot_find(u32 account) {
    for (u32 i = 0; i < LOGIN_SLOTS; ++i)
        if (g_login.slots[i].account == account) return i;
    return LOGIN_SLOTS;
}

// A free slot, else the least recently used one that isn't running.
u32 slot_take(u32 account) {
    u32 best = LOGIN_SLOTS;
    for (u32 i = 0; i < LOGIN_SLOTS; ++i) {
        LoginSlot* s = &g_login.slots[i];
        if (!s->account) {
            best = i;
            break;
        }
        if (!s->running && (best == LOGIN_SLOTS || s->used_ms < g_login.slots[best].used_ms)) best = i;
    }
    if (best < LOGIN_SLOTS) {
        g_login.slots[best] = {};
        g_login.slots[best].account = account;
    }
    return best;
}

DWORD WINAPI login_thread(void* p) {
    LoginJob* j = (LoginJob*)p;
    HarnessLogin* st = (HarnessLogin*)calloc(1, sizeof(HarnessLogin));
    if (st) harness_login_check(&j->a, st);
    AcquireSRWLockExclusive(&g_login.lock);
    const u32 i = slot_find(j->a.id);
    if (i < LOGIN_SLOTS) {
        LoginSlot* s = &g_login.slots[i];
        s->running = false;
        if (st && !s->discard) {
            s->st = *st;
            s->have = true;
        }
        s->discard = false;
    }
    --g_login.running;
    ReleaseSRWLockExclusive(&g_login.lock);
    free(st);
    if (j->wake) j->wake();
    free(j);
    return 0;
}

}  // namespace

u32 harness_auto_color(u8 harness) {
    switch (harness) {
        case HARNESS_CLAUDE: return 0xFF5777D9u;    // terracotta
        case HARNESS_CODEX: return 0xFF7FA310u;     // green
        case HARNESS_AGY: return 0xFFF48542u;       // blue
        default: return 0xFF999999u;
    }
}

bool harness_auto_apply(AcctTable* t, u8 installed, bool scan, u8* out) {
    bool changed = false;
    if (out) memset(out, 0, HARNESS_COUNT);
    for (u8 h = HARNESS_NONE + 1; h < HARNESS_COUNT; ++h) {
        const u8 bit = (u8)(1u << h);
        if (!(installed & bit)) continue;
        u8 res;
        if (acct_vendor_login(t, h)) {
            res = HAUTO_HAVE;
        } else if (!scan && (t->auto_added & bit)) {
            res = HAUTO_SKIPPED;
        } else {
            Account* agy = nullptr;
            for (u32 i = 0; h == HARNESS_AGY && i < t->rows.count && !agy; ++i)
                if (t->rows.data[i].kind == ACCT_HARNESS && t->rows.data[i].harness == HARNESS_AGY) agy = &t->rows.data[i];
            if (agy) {                  // one Antigravity login per Windows user: that account is the default login
                agy->flags |= AF_VENDOR_LOGIN;
                agy->config_dir[0] = 0;
                res = HAUTO_ADOPTED;
            } else {
                Account a = {};
                a.kind = ACCT_HARNESS;
                a.harness = h;
                a.flags = AF_VENDOR_LOGIN;
                a.effort = EFF_DEFAULT;
                a.color = harness_auto_color(h);
                str_copy(a.label, sizeof(a.label), harness_name(h));
                res = acct_add(t, &a) ? HAUTO_ADDED : HAUTO_FAILED;
            }
            changed |= res != HAUTO_FAILED;
        }
        if (res != HAUTO_FAILED && res != HAUTO_SKIPPED && !(t->auto_added & bit)) {
            t->auto_added |= bit;
            changed = true;
        }
        if (out) out[h] = res;
    }
    return changed;
}

bool harness_auto_installed(u8* installed, void (*wake)()) {
    *installed = 0;
    HarnessLaunch* l = (HarnessLaunch*)calloc(1, sizeof(HarnessLaunch));
    if (!l) return false;
    bool done = true;
    for (u8 h = HARNESS_NONE + 1; h < HARNESS_COUNT; ++h) {
        if (!harness_detect_cached(h, l, wake)) done = false;
        else if (l->vendor_exe[0]) *installed |= (u8)(1u << h);
    }
    free(l);
    return done;
}

void harness_login_parse(u8 harness, const char* text, u32 len, i32 exit_code, HarnessLogin* out) {
    *out = {};
    if (!text) len = 0;
    if (harness == HARNESS_CLAUDE) {
        if (parse_claude_json(text, len, out)) return;
        if (contains(text, len, "Not logged in")) {
            out->state = HLOGIN_SIGNED_OUT;
            return;
        }
    } else if (harness == HARNESS_CODEX) {
        // "Logged in using ChatGPT" / "Logged in using an API key - sk-…***" (exit 0), "Not logged in" (exit 1).
        if (contains(text, len, "Not logged in")) {
            out->state = HLOGIN_SIGNED_OUT;
            return;
        }
        if (exit_code == 0 && contains(text, len, "Logged in")) {
            out->state = HLOGIN_SIGNED_IN;
            if (contains(text, len, "using ChatGPT")) str_copy(out->method, sizeof(out->method), "ChatGPT");
            else if (contains(text, len, "API key")) str_copy(out->method, sizeof(out->method), "API key");
            return;
        }
    } else {
        str_copy(out->detail, sizeof(out->detail), "Antigravity has no documented command to show its login.");
        return;
    }
    out->state = HLOGIN_UNKNOWN;
    first_line(text, len, out->detail, sizeof(out->detail));
    if (!out->detail[0]) snprintf(out->detail, sizeof(out->detail), "The status command printed nothing (exit code %d).", exit_code);
}

void harness_login_check(const Account* a, HarnessLogin* out) {
    *out = {};
    out->checked_ms = tr_now_ms();
    if (!a || a->kind != ACCT_HARNESS) return;
    if (a->harness == HARNESS_AGY) {
        harness_login_parse(HARNESS_AGY, "", 0, 0, out);
        out->checked_ms = tr_now_ms();
        return;
    }
    HarnessLaunch* l = (HarnessLaunch*)calloc(1, sizeof(HarnessLaunch));
    if (!l) return;
    harness_detect(a->harness, l);
    char exe[512];
    str_copy(exe, sizeof(exe), l->vendor_exe);
    free(l);
    if (!exe[0]) {
        snprintf(out->detail, sizeof(out->detail), "%s isn't installed (not found on PATH).", harness_name(a->harness));
        return;
    }
    static const char* const CLAUDE_ARGS[] = { "auth", "status", "--json" };
    static const char* const CODEX_ARGS[] = { "login", "status" };
    Vec<char> cmd = {};
    if (a->harness == HARNESS_CLAUDE) harness_build_cmdline(&cmd, exe, CLAUDE_ARGS, 3);
    else harness_build_cmdline(&cmd, exe, CODEX_ARGS, 2);
    char var[64], dir[512], entry[600];
    const char* env[1] = { entry };
    const bool own = acct_harness_env(a, var, sizeof(var), dir, sizeof(dir));
    if (own) snprintf(entry, sizeof(entry), "%s=%s", var, dir);
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    o.env = env;
    o.env_count = own ? 1 : 0;
    o.head_cap = 16 * 1024;
    o.tail_cap = 1024;
    Proc p = {};
    char err[256];
    if (!cmd.data || !proc_spawn(&p, &o, err, sizeof(err))) {
        snprintf(out->detail, sizeof(out->detail), "Couldn't run %s: %s", exe, cmd.data ? err : "out of memory");
        vec_free(&cmd);
        out->checked_ms = tr_now_ms();
        return;
    }
    vec_free(&cmd);
    i32 code = -1;
    if (proc_wait(&p, LOGIN_TIMEOUT_MS, &code)) {
        proc_wait_output(&p, 2000);
        Vec<char> text = {};
        proc_take(&p, &text);
        harness_login_parse(a->harness, text.data, text.count, code, out);
        vec_free(&text);
    } else {
        proc_kill(&p);
        str_copy(out->detail, sizeof(out->detail), "The status command didn't answer within 20 s.");
    }
    proc_close(&p);
    out->checked_ms = tr_now_ms();
}

void harness_login_get(const Account* a, u32 max_age_ms, HarnessLogin* out, void (*wake)()) {
    *out = {};
    if (!a || a->kind != ACCT_HARNESS || !a->id) return;
    const u64 now = tr_now_ms();
    bool start = false;
    AcquireSRWLockExclusive(&g_login.lock);
    u32 i = slot_find(a->id);
    if (i == LOGIN_SLOTS) i = slot_take(a->id);
    if (i < LOGIN_SLOTS) {
        LoginSlot* s = &g_login.slots[i];
        s->used_ms = now;
        if (s->have) *out = s->st;
        const bool stale = !s->have || (max_age_ms && now - s->st.checked_ms > max_age_ms);
        if (!s->running && stale && g_login.running < LOGIN_RUNNING_MAX) {
            s->running = true;
            ++g_login.running;
            start = true;
        }
        if (s->running && !s->have) out->state = HLOGIN_CHECKING;
    }
    ReleaseSRWLockExclusive(&g_login.lock);
    if (!start) return;
    LoginJob* j = (LoginJob*)calloc(1, sizeof(LoginJob));
    HANDLE t = nullptr;
    if (j) {
        j->a = *a;
        j->wake = wake;
        t = CreateThread(nullptr, 0, login_thread, j, 0, nullptr);
    }
    if (t) {
        CloseHandle(t);
        return;
    }
    free(j);
    AcquireSRWLockExclusive(&g_login.lock);
    i = slot_find(a->id);
    if (i < LOGIN_SLOTS) g_login.slots[i].running = false;
    --g_login.running;
    ReleaseSRWLockExclusive(&g_login.lock);
}

void harness_login_forget(u32 account_id) {
    AcquireSRWLockExclusive(&g_login.lock);
    const u32 i = slot_find(account_id);
    if (i < LOGIN_SLOTS && !g_login.slots[i].running) {
        g_login.slots[i] = {};
    } else if (i < LOGIN_SLOTS) {               // a check is running: its result may predate the change
        g_login.slots[i].have = false;
        g_login.slots[i].discard = true;
    }
    ReleaseSRWLockExclusive(&g_login.lock);
}
