// Background model-list request (app/model_catalog_fetch.h). Sign in with ChatGPT accounts get their access token
// (refreshed when needed) on the worker thread and use the plan's model list (llm/openai_chatgpt.h).
#include "app/model_catalog_fetch.h"
#include "acct/chatgpt.h"
#include "app/app.h"
#include "core/str.h"
#include "llm/openai_chatgpt.h"
#include "net/http.h"
#include <windows.h>
#include <atomic>
#include <stdio.h>
#include <string.h>

namespace {
constexpr u32 FETCH_PAGES_MAX = 32;
constexpr u32 FETCH_MODELS_MAX = 4096;
constexpr u32 FETCH_BODY_MAX = 16u * 1024 * 1024;
}  // namespace

struct ModelFetch {
    std::atomic<u8> state;
    std::atomic<i32> refs;          // caller + worker
    volatile bool cancel;
    const ProviderAdapter* adapter;
    u32 chatgpt_account;            // != 0: Sign in with ChatGPT; the token is fetched on the worker
    char base[512];
    char key[sizeof(ChatGptCreds::access_token)];
    Vec<ModelInfo> models;
    char error[512];
};

static void fetch_free(ModelFetch* f) {
    SecureZeroMemory(f->key, sizeof(f->key));
    vec_free(&f->models);
    free(f);
}

static void fetch_unref(ModelFetch* f) {
    if (f->refs.fetch_sub(1) == 1) fetch_free(f);
}

// One page: GET base + path. False with f->error set on failure; `next` = the next page's path ("" = done).
static bool fetch_page(ModelFetch* f, const char* path, char* next, u32 next_cap) {
    char url[2048];
    if ((u32)snprintf(url, sizeof(url), "%s%s", f->base, path) >= sizeof(url)) {
        str_copy(f->error, sizeof(f->error), "The URL is too long.");
        return false;
    }
    Vec<char> headers = {}, body = {};
    f->adapter->auth_headers(f->key, &headers);
    vec_push(&headers, '\0');
    HttpRequest req = {};
    req.method = "GET";
    req.url = url;
    req.headers = headers.data;
    req.connect_timeout_ms = 15000;
    req.idle_timeout_ms = 30000;
    req.max_response_bytes = FETCH_BODY_MAX;
    HttpResult r = {};
    const bool done = http_request_sync(&req, &body, &r, &f->cancel);
    if (headers.data) SecureZeroMemory(headers.data, headers.cap);
    vec_free(&headers);
    bool ok = false;
    if (r.cancelled) {
        str_copy(f->error, sizeof(f->error), "Cancelled.");
    } else if (!done || r.status == 0) {
        if (r.timed_out) str_copy(f->error, sizeof(f->error), "The server didn't answer in time.");
        else if (r.error[0]) str_copy(f->error, sizeof(f->error), r.error);
        else str_copy(f->error, sizeof(f->error), "The request failed.");
    } else if (r.status < 200 || r.status >= 300) {
        char msg[400];
        bool retry = false;
        f->adapter->parse_error(r.status, body.data, body.count, msg, sizeof(msg), &retry);
        if (strstr(msg, "HTTP ") == msg) str_copy(f->error, sizeof(f->error), msg);
        else snprintf(f->error, sizeof(f->error), "HTTP %u: %s", r.status, msg);
    } else if (!f->adapter->parse_models(body.data, body.count, &f->models, next, next_cap)) {
        str_copy(f->error, sizeof(f->error), "Unexpected response from the model list endpoint (is the base URL right?).");
    } else {
        ok = true;
    }
    vec_free(&body);
    return ok;
}

static DWORD WINAPI fetch_thread(void* arg) {
    ModelFetch* f = (ModelFetch*)arg;
    char path[1024], next[1024];
    str_copy(path, sizeof(path), f->adapter->models_path);
    bool ok = true;
    if (f->chatgpt_account) {
        ChatGptCreds* c = (ChatGptCreds*)malloc(sizeof(ChatGptCreds));
        ok = c && chatgpt_tokens_fresh(f->chatgpt_account, c, false, nullptr, f->error, sizeof(f->error)) == CGT_OK;
        if (ok) str_copy(f->key, sizeof(f->key), c->access_token);
        if (c) {
            chatgpt_creds_wipe(c);
            free(c);
        }
    }
    for (u32 page = 0; ok && page < FETCH_PAGES_MAX && !f->cancel; ++page) {
        next[0] = 0;
        ok = fetch_page(f, path, next, sizeof(next));
        if (!ok || !next[0] || f->models.count >= FETCH_MODELS_MAX || !strcmp(next, path)) break;
        str_copy(path, sizeof(path), next);
    }
    if (f->models.count > FETCH_MODELS_MAX) f->models.count = FETCH_MODELS_MAX;
    SecureZeroMemory(f->key, sizeof(f->key));
    f->state.store(ok ? FETCH_OK : FETCH_FAILED);
    app_wake();
    fetch_unref(f);
    return 0;
}

ModelFetch* model_fetch_start(u8 provider, const char* base_url, const char* key, char* err, u32 cap) {
    if (cap) err[0] = 0;
    const ProviderAdapter* a = provider_adapter(provider);
    if (!a || !a->models_path || !a->parse_models) {
        str_copy(err, cap, "This provider has no model list endpoint.");
        return nullptr;
    }
    const char* base = base_url && base_url[0] ? base_url : a->default_base_url;
    if (!str_starts_with(base, "https://") && !str_starts_with(base, "http://")) {
        str_copy(err, cap, "The base URL must start with https:// or http://.");
        return nullptr;
    }
    const u32 key_len = key ? (u32)strlen(key) : 0;
    ModelFetch* f = (ModelFetch*)calloc(1, sizeof(ModelFetch));
    if (!f || key_len >= sizeof(f->key) || strlen(base) >= sizeof(f->base)) {
        str_copy(err, cap, f ? "The key or base URL is too long." : "Out of memory.");
        free(f);
        return nullptr;
    }
    f->adapter = a;
    str_copy(f->base, sizeof(f->base), base);
    for (u32 n = (u32)strlen(f->base); n && f->base[n - 1] == '/'; --n) f->base[n - 1] = 0;
    if (key_len) memcpy(f->key, key, key_len);
    f->state.store(FETCH_RUNNING);
    f->refs.store(2);
    HANDLE t = CreateThread(nullptr, 0, fetch_thread, f, 0, nullptr);
    if (!t) {
        fetch_free(f);
        str_copy(err, cap, "Couldn't start a thread.");
        return nullptr;
    }
    CloseHandle(t);
    return f;
}

// Sign in with ChatGPT account: the plan's model list (declared in model_catalog.cpp, its only user).
ModelFetch* model_fetch_start_chatgpt(u32 account_id, char* err, u32 cap) {
    if (cap) err[0] = 0;
    ModelFetch* f = (ModelFetch*)calloc(1, sizeof(ModelFetch));
    if (!f) {
        str_copy(err, cap, "Out of memory.");
        return nullptr;
    }
    f->adapter = openai_chatgpt_adapter();
    f->chatgpt_account = account_id;
    str_copy(f->base, sizeof(f->base), chatgpt_api_base());
    for (u32 n = (u32)strlen(f->base); n && f->base[n - 1] == '/'; --n) f->base[n - 1] = 0;
    f->state.store(FETCH_RUNNING);
    f->refs.store(2);
    HANDLE t = CreateThread(nullptr, 0, fetch_thread, f, 0, nullptr);
    if (!t) {
        fetch_free(f);
        str_copy(err, cap, "Couldn't start a thread.");
        return nullptr;
    }
    CloseHandle(t);
    return f;
}

u8 model_fetch_state(const ModelFetch* f) { return f ? f->state.load() : (u8)FETCH_FAILED; }
const Vec<ModelInfo>* model_fetch_models(const ModelFetch* f) { return &f->models; }
const char* model_fetch_error(const ModelFetch* f) { return f->error; }

void model_fetch_release(ModelFetch* f) {
    if (!f) return;
    f->cancel = true;
    fetch_unref(f);
}
