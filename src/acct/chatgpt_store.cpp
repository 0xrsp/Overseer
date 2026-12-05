// Sign in with ChatGPT: credential blob per account (Credential Manager), chatgpt.ini (host id), endpoints, the
// refresh decision.
#include "acct/accounts.h"
#include "acct/chatgpt_internal.h"
#include "config/file_io.h"
#include "config/ini.h"
#include "core/json.h"
#include "zc/str.h"
#include "project/paths.h"
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
char s_issuer[256];
char s_api_base[256];
i32 s_port = -1;
char s_host_file[520];
SRWLOCK s_host_lock = SRWLOCK_INIT;
char s_mem_host_id[64];             // --ini none: this run's id
bool s_mem_welcome;
void (*s_browser)(const char*, void*);
void* s_browser_user;
}  // namespace

void chatgpt_set_endpoints(const char* issuer, const char* api_base, i32 callback_port) {
    str_copy(s_issuer, sizeof(s_issuer), issuer ? issuer : "");
    str_copy(s_api_base, sizeof(s_api_base), api_base ? api_base : "");
    s_port = callback_port;
}
void chatgpt_set_host_file(const char* path8) { str_copy(s_host_file, sizeof(s_host_file), path8 ? path8 : ""); }
const char* chatgpt_issuer() { return s_issuer[0] ? s_issuer : CHATGPT_ISSUER; }
const char* chatgpt_api_base() { return s_api_base[0] ? s_api_base : CHATGPT_API_BASE; }
i32 chatgpt_callback_port() { return s_port; }

void chatgpt_set_browser(void (*open)(const char* url, void* user), void* user) {
    s_browser = open;
    s_browser_user = user;
}

bool chatgpt_open_browser(const char* url) {
    if (s_browser) {
        s_browser(url, s_browser_user);
        return true;
    }
    wchar_t* w = (wchar_t*)calloc(16384, sizeof(wchar_t));
    if (!w) return false;
    bool ok = wide_from_utf8_trunc(w, 16384, url) > 0;
    if (ok) ok = (INT_PTR)ShellExecuteW(nullptr, L"open", w, nullptr, nullptr, SW_SHOWNORMAL) > 32;
    SecureZeroMemory(w, 16384 * sizeof(wchar_t));
    free(w);
    return ok;
}

u64 chatgpt_unix_now() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const u64 t = ((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return t / 10000000ull - 11644473600ull;
}

bool chatgpt_needs_refresh(u64 now, u64 expires_at, u64 earliest_refresh_at, bool force) {
    if (force) return true;
    if (now + CHATGPT_REFRESH_MARGIN_S < expires_at) return false;
    if (earliest_refresh_at && now < earliest_refresh_at && now + 60 < expires_at) return false;
    return true;
}

bool chatgpt_plan_granted(const char* scope) {
    const u32 n = (u32)strlen(CHATGPT_PLAN_SCOPE);
    for (const char* p = scope ? scope : ""; *p;) {
        while (*p == ' ') ++p;
        const char* e = p;
        while (*e && *e != ' ') ++e;
        if ((u32)(e - p) == n && !memcmp(p, CHATGPT_PLAN_SCOPE, n)) return true;
        p = e;
    }
    return false;
}

// ---- credential blob ----

void chatgpt_creds_wipe(ChatGptCreds* c) { SecureZeroMemory(c, sizeof(*c)); }

bool chatgpt_has_tokens(const ChatGptCreds* c) { return c->refresh_token[0] || c->access_token[0]; }

bool chatgpt_creds_save(u32 account_id, const ChatGptCreds* c) {
    Vec<char> buf = {};
    if (!vec_reserve(&buf, ACCT_SECRET_MAX + 4096)) return false;      // no regrowth: no stray copies
    JsonWriter w;
    jw_init(&w, &buf);
    jw_obj_begin(&w);
    auto s = [&](const char* k, const char* v) {
        jw_key(&w, k);
        jw_str(&w, v);
    };
    s("client_id", c->client_id);
    s("subject", c->subject);
    s("account_id", c->subject);        // the key acct_chatgpt_get reads
    s("email", c->email);
    s("name", c->name);
    s("id_token", c->id_token);
    s("access_token", c->access_token);
    s("refresh_token", c->refresh_token);
    s("scope", c->scope);
    jw_key(&w, "expires_at");
    jw_u64(&w, c->expires_at);
    jw_key(&w, "earliest_refresh_at");
    jw_u64(&w, c->earliest_refresh_at);
    jw_key(&w, "saved_at");
    jw_u64(&w, c->saved_at);
    jw_obj_end(&w);
    const bool ok = buf.count <= ACCT_SECRET_MAX && buf.cap >= ACCT_SECRET_MAX + 4096 &&
                    acct_secret_set(account_id, buf.data, buf.count);
    SecureZeroMemory(buf.data, buf.cap);
    vec_free(&buf);
    return ok;
}

bool chatgpt_creds_load(u32 account_id, ChatGptCreds* out) {
    chatgpt_creds_wipe(out);
    char* raw = (char*)malloc(ACCT_SECRET_MAX + 1);
    if (!raw) return false;
    u32 len = 0;
    bool ok = acct_secret_get(account_id, raw, ACCT_SECRET_MAX + 1, &len) && len;
    JsonDoc d = {};
    if (ok)
        ok = vec_reserve(&d.nodes, 64) && vec_reserve(&d.strs, len + 64) && json_parse(&d, raw, len) &&
             json_kind(&d, 0) == JSON_OBJECT;
    if (ok) {
        auto s = [&](const char* k, char* dst, u32 cap) { str_copy(dst, cap, json_str(&d, json_get(&d, 0, k))); };
        s("client_id", out->client_id, sizeof(out->client_id));
        s("subject", out->subject, sizeof(out->subject));
        if (!out->subject[0]) s("account_id", out->subject, sizeof(out->subject));
        s("email", out->email, sizeof(out->email));
        s("name", out->name, sizeof(out->name));
        s("id_token", out->id_token, sizeof(out->id_token));
        s("access_token", out->access_token, sizeof(out->access_token));
        s("refresh_token", out->refresh_token, sizeof(out->refresh_token));
        s("scope", out->scope, sizeof(out->scope));
        json_u64(&d, json_get(&d, 0, "expires_at"), &out->expires_at);
        json_u64(&d, json_get(&d, 0, "earliest_refresh_at"), &out->earliest_refresh_at);
        json_u64(&d, json_get(&d, 0, "saved_at"), &out->saved_at);
    }
    if (d.strs.data) SecureZeroMemory(d.strs.data, d.strs.cap);
    json_free(&d);
    SecureZeroMemory(raw, ACCT_SECRET_MAX + 1);
    free(raw);
    return ok;
}

bool chatgpt_status(u32 account_id, ChatGptStatus* out) {
    *out = {};
    ChatGptCreds* c = (ChatGptCreds*)malloc(sizeof(ChatGptCreds));
    if (!c) return false;
    const bool ok = chatgpt_creds_load(account_id, c);
    if (ok) {
        out->registered = c->client_id[0] != 0;
        out->signed_in = chatgpt_has_tokens(c);
        out->plan = out->signed_in && chatgpt_plan_granted(c->scope);
        out->expires_at = c->expires_at;
        str_copy(out->email, sizeof(out->email), c->email);
        str_copy(out->name, sizeof(out->name), c->name);
    }
    chatgpt_creds_wipe(c);
    free(c);
    return ok;
}

// ---- chatgpt.ini ----

static bool host_path(char* out, u32 cap) {
    if (s_host_file[0]) return str_copy(out, cap, s_host_file) < cap;
    if (paths_ini_none()) return false;
    return paths_config_file("chatgpt.ini", out, cap);
}

namespace {
struct HostFile {
    char id[64];
    bool welcome;
};
}  // namespace

static void host_read(HostFile* h) {
    *h = {};
    char path[PATH_CAP];
    if (!host_path(path, sizeof(path))) {
        str_copy(h->id, sizeof(h->id), s_mem_host_id);
        h->welcome = s_mem_welcome;
        return;
    }
    u32 len = 0;
    char* text = file_read_all(path, 64 * 1024, &len);
    if (!text) return;
    IniDoc d = {};
    if (ini_parse(&d, text, len)) {
        const u32 sec = ini_section(&d, "Host");
        ini_get_str(&d, sec, "Id", h->id, sizeof(h->id));
        h->welcome = ini_get_bool(&d, sec, "WelcomeShown", false);
    }
    ini_free(&d);
    free(text);
}

static bool host_write(const HostFile* h) {
    char path[PATH_CAP];
    if (!host_path(path, sizeof(path))) {
        str_copy(s_mem_host_id, sizeof(s_mem_host_id), h->id);
        s_mem_welcome = h->welcome;
        return true;
    }
    Vec<char> out = {};
    ini_put_comment(&out, "Sign in with ChatGPT: this installation's host id (not a secret) and UI state.");
    ini_put_section(&out, "Host");
    ini_put(&out, "Id", h->id);
    ini_put_bool(&out, "WelcomeShown", h->welcome);
    const bool ok = out.data && file_write_atomic(path, out.data, (u32)strlen(out.data));
    vec_free(&out);
    return ok;
}

static bool id_ok(const char* id) { return str_starts_with(id, "urn:uuid:") && strlen(id) == 45; }

bool chatgpt_host_id(char* out, u32 cap) {
    AcquireSRWLockExclusive(&s_host_lock);
    HostFile h;
    host_read(&h);
    bool ok = id_ok(h.id);
    if (!ok) {
        u8 b[16];
        if (oauth_random(b, sizeof(b))) {
            b[6] = (u8)((b[6] & 0x0F) | 0x40);      // version 4
            b[8] = (u8)((b[8] & 0x3F) | 0x80);      // RFC 9562 variant
            snprintf(h.id, sizeof(h.id), "urn:uuid:%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0],
                     b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
            ok = host_write(&h);
        }
    }
    if (ok) str_copy(out, cap, h.id);
    ReleaseSRWLockExclusive(&s_host_lock);
    return ok;
}

bool chatgpt_welcome_shown() {
    AcquireSRWLockShared(&s_host_lock);
    HostFile h;
    host_read(&h);
    ReleaseSRWLockShared(&s_host_lock);
    return h.welcome;
}

void chatgpt_set_welcome_shown() {
    AcquireSRWLockExclusive(&s_host_lock);
    HostFile h;
    host_read(&h);
    if (!h.welcome) {
        h.welcome = true;
        host_write(&h);
    }
    ReleaseSRWLockExclusive(&s_host_lock);
}
