// Usage counters (usage.h).
#include "acct/usage.h"
#include "config/file_io.h"
#include "config/ini.h"
#include "core/json.h"
#include "core/str.h"
#include "project/paths.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 USAGE_ROWS_MAX = 200000;
constexpr u64 USAGE_FILE_MAX = 64 * MiB;
SRWLOCK s_lock = SRWLOCK_INIT;
Vec<UsageRow> s_rows;
u64 s_gen, s_saved_gen;     // bumped by every change; saved_gen = the generation on disk
}  // namespace

u32 usage_today() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    return (u32)st.wYear * 10000 + (u32)st.wMonth * 100 + st.wDay;
}

static UsageRow* find_row(u32 account, u32 day) {
    for (u32 i = s_rows.count; i-- > 0;)
        if (s_rows.data[i].account == account && s_rows.data[i].day == day) return &s_rows.data[i];
    return nullptr;
}

static UsageRow* get_row(u32 account, u32 day) {
    UsageRow* r = find_row(account, day);
    if (r || s_rows.count >= USAGE_ROWS_MAX) return r;
    r = vec_push(&s_rows);
    if (r) {
        r->account = account;
        r->day = day;
    }
    return r;
}

static u64 sat_add(u64 a, u64 b) { return a > UINT64_MAX - b ? UINT64_MAX : a + b; }

static void add_into(UsageRow* r, const UsageRow* x) {
    r->requests = r->requests > 0xFFFFFFFFu - x->requests ? 0xFFFFFFFFu : r->requests + x->requests;
    r->input = sat_add(r->input, x->input);
    r->output = sat_add(r->output, x->output);
    r->cache_read = sat_add(r->cache_read, x->cache_read);
    r->cache_write = sat_add(r->cache_write, x->cache_write);
    r->reasoning = sat_add(r->reasoning, x->reasoning);
    r->cost_micro_usd = sat_add(r->cost_micro_usd, x->cost_micro_usd);
}

void usage_add(u32 account, const Usage* u, u64 cost_micro_usd, u32 day) {
    if (!day) day = usage_today();
    UsageRow x = {};
    x.requests = 1;
    if (u) {
        x.input = u->input;
        x.output = u->output;
        x.cache_read = u->cache_read;
        x.cache_write = u->cache_write;
        x.reasoning = u->reasoning;
    }
    x.cost_micro_usd = cost_micro_usd;
    AcquireSRWLockExclusive(&s_lock);
    UsageRow* r = get_row(account, day);
    if (r) {
        add_into(r, &x);
        ++s_gen;
    }
    ReleaseSRWLockExclusive(&s_lock);
}

UsageRow usage_sum(u32 account, u32 day_from, u32 day_to) {
    UsageRow sum = {};
    sum.account = account;
    AcquireSRWLockShared(&s_lock);
    for (u32 i = 0; i < s_rows.count; ++i) {
        const UsageRow* r = &s_rows.data[i];
        if (account && r->account != account) continue;
        if ((day_from || day_to) && (r->day < day_from || r->day > day_to)) continue;
        add_into(&sum, r);
    }
    ReleaseSRWLockShared(&s_lock);
    return sum;
}

static int cmp_rows(const void* a, const void* b) {
    const UsageRow* x = (const UsageRow*)a;
    const UsageRow* y = (const UsageRow*)b;
    if (x->day != y->day) return x->day < y->day ? -1 : 1;
    return x->account < y->account ? -1 : x->account > y->account ? 1 : 0;
}

void usage_rows(Vec<UsageRow>* out) {
    out->count = 0;
    AcquireSRWLockShared(&s_lock);
    vec_append(out, s_rows.data, s_rows.count);
    ReleaseSRWLockShared(&s_lock);
    if (out->count) qsort(out->data, out->count, sizeof(UsageRow), cmp_rows);
}

void usage_clear() {
    AcquireSRWLockExclusive(&s_lock);
    vec_free(&s_rows);
    ++s_gen;
    ReleaseSRWLockExclusive(&s_lock);
}

// "<account>/<yyyymmdd>" + "n n n n n n n" → row. False when malformed.
static bool parse_row(const char* key, const char* value, UsageRow* r) {
    *r = {};
    char buf[32];
    str_copy(buf, sizeof(buf), key);
    char* slash = strchr(buf, '/');
    if (!slash) return false;
    *slash = 0;
    u64 account, day;
    if (!ini_parse_u64(buf, &account) || !ini_parse_u64(slash + 1, &day) || !account || account > 0xFFFFFFFFu ||
        day < 19700101 || day > 99991231)
        return false;
    r->account = (u32)account;
    r->day = (u32)day;
    u64 n[7];
    u32 count = 0;
    const char* p = value;
    while (*p && count < 7) {
        while (*p == ' ') ++p;
        char num[24];
        u32 len = 0;
        while (p[len] && p[len] != ' ') ++len;
        if (!len || len >= sizeof(num)) return false;
        memcpy(num, p, len);
        num[len] = 0;
        if (!ini_parse_u64(num, &n[count++])) return false;
        p += len;
        while (*p == ' ') ++p;
    }
    if (count != 7 || *p) return false;
    r->requests = n[0] > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)n[0];
    r->input = n[1];
    r->output = n[2];
    r->cache_read = n[3];
    r->cache_write = n[4];
    r->reasoning = n[5];
    r->cost_micro_usd = n[6];
    return true;
}

static bool usage_path(const char* path8, char* out, u32 cap) {
    if (path8 && path8[0]) return str_copy(out, cap, path8) > 0;
    return paths_data_file("usage.ini", out, cap);
}

bool usage_load(const char* path8) {
    char path[PATH_CAP];
    u32 len = 0;
    char* text = usage_path(path8, path, sizeof(path)) ? file_read_all(path, USAGE_FILE_MAX, &len) : nullptr;
    IniDoc d = {};
    const bool parsed = text && ini_parse(&d, text, len);
    free(text);
    AcquireSRWLockExclusive(&s_lock);
    s_rows.count = 0;
    for (u32 s = parsed ? ini_section(&d, "Usage") : INI_NONE; s != INI_NONE; s = ini_section(&d, "Usage", s)) {
        const IniSection* sec = &d.sections.data[s];
        for (u32 e = sec->first; e < sec->first + sec->count; ++e) {
            UsageRow x;
            if (!parse_row(ini_key(&d, e), ini_value(&d, e), &x)) continue;
            UsageRow* r = get_row(x.account, x.day);     // duplicate lines add up
            if (r) add_into(r, &x);
        }
    }
    s_saved_gen = ++s_gen;
    ReleaseSRWLockExclusive(&s_lock);
    ini_free(&d);
    return parsed;
}

bool usage_save(const char* path8) {
    char path[PATH_CAP];
    if (!usage_path(path8, path, sizeof(path))) return false;
    Vec<char> text = {};
    AcquireSRWLockShared(&s_lock);
    const u64 gen = s_gen;
    const bool dirty = gen != s_saved_gen;
    if (dirty) {
        ini_put_section(&text, "Usage");
        ini_put_comment(&text, "account/day=requests input output cache_read cache_write reasoning cost_micro_usd");
        for (u32 i = 0; i < s_rows.count; ++i) {
            const UsageRow* r = &s_rows.data[i];
            buf_printf(&text, "%u/%u=%u %llu %llu %llu %llu %llu %llu\r\n", r->account, r->day, r->requests,
                       (unsigned long long)r->input, (unsigned long long)r->output, (unsigned long long)r->cache_read,
                       (unsigned long long)r->cache_write, (unsigned long long)r->reasoning,
                       (unsigned long long)r->cost_micro_usd);
        }
    }
    ReleaseSRWLockShared(&s_lock);
    if (!dirty) return true;
    const bool ok = text.count && file_write_atomic(path, text.data, text.count);
    vec_free(&text);
    if (ok) {
        AcquireSRWLockExclusive(&s_lock);
        s_saved_gen = gen;          // adds that raced with the write keep the table dirty
        ReleaseSRWLockExclusive(&s_lock);
    }
    return ok;
}
