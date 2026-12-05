// Background shell table (agent/bgjobs.h): slots, exit waits on the thread pool, the UI's view and the reports
// that tell the agent a job ended.
#include "agent/bgjobs.h"
#include "zc/json.h"
#include "zc/str.h"
#include "llm/transcript.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

namespace {
constexpr u32 REPORT_RAW = 8 * 1024;        // raw output looked at for a report's excerpt
constexpr u32 REPORT_LINES = 20;
constexpr u32 REPORT_BYTES = 2000;

SRWLOCK* lock_of(BgJobs* o) { return (SRWLOCK*)&o->lock; }

void lock(BgJobs* o) { AcquireSRWLockExclusive(lock_of(o)); }
void unlock(BgJobs* o) { ReleaseSRWLockExclusive(lock_of(o)); }

bool ended(const BgJob* j) { return j->id && j->state != BGJ_RUNNING; }

// Thread pool: the job's main process exited (or was killed). Its leftovers are ended too, like a foreground shell.
void CALLBACK on_exit(void* p, BOOLEAN) {
    BgJob* j = (BgJob*)p;
    i32 code = 0;
    proc_wait(&j->proc, 0, &code);
    proc_wait_output(&j->proc, 500);
    proc_kill(&j->proc);
    proc_wait_output(&j->proc, 2000);
    BgJobs* o = j->owner;
    lock(o);
    const bool user = j->by_user;
    const bool was = j->state == BGJ_RUNNING;
    if (was) {
        j->state = user ? BGJ_KILLED : BGJ_EXITED;
        j->exit_code = user ? -1 : code;
        j->end_ms = tr_now_ms();
        ++o->gen;
    }
    void (*fn)(void*, u8) = o->on_event;
    void* u = o->user;
    unlock(o);
    if (was && fn) fn(u, user ? BGE_STOPPED : BGE_EXIT);
}

// Closes what a slot holds (wait, process, readers, strings). The slot must be ended or never started.
void release(BgJobs* o, BgJob* j) {
    if (j->wait) UnregisterWaitEx((HANDLE)j->wait, INVALID_HANDLE_VALUE);      // waits for a running callback
    j->wait = nullptr;
    proc_close(&j->proc);       // joins the readers (they may still append to the log until then)
    lock(o);
    free(j->command);
    vec_free(&j->log);
    *j = {};
    j->owner = o;
    ++o->gen;
    unlock(o);
}

void first_line(const char* s, char* out, u32 cap) {
    while (*s == ' ' || *s == '\n' || *s == '\r' || *s == '\t') ++s;
    u32 n = 0;
    for (; s[n] && s[n] != '\n' && s[n] != '\r' && n + 5 < cap; ++n) out[n] = s[n] == '\t' ? ' ' : s[n];
    const bool more = s[n] != 0;
    while (n > 0 && ((u8)s[n] & 0xC0) == 0x80) --n;      // don't cut inside a UTF-8 sequence
    out[n] = 0;
    if (more) str_append(out, cap, " \xE2\x80\xA6");
}

void fill_info(const BgJob* j, BgJobInfo* f) {
    *f = {};
    f->id = j->id;
    f->state = j->state;
    f->by_user = j->by_user;
    f->exit_code = j->exit_code;
    f->start_ms = j->start_ms;
    f->end_ms = j->end_ms;
    f->out_bytes = j->log_total;
    str_copy(f->description, sizeof(f->description), j->description);
    first_line(j->command ? j->command : "", f->command, sizeof(f->command));
}

// The last REPORT_LINES lines (at most REPORT_BYTES) of a job's cleaned output.
void excerpt(const BgJob* j, Vec<char>* out) {
    out->count = 0;
    const u32 n = j->log.count < REPORT_RAW ? j->log.count : REPORT_RAW;
    if (!n) return;
    shell_clean_output(j->log.data + j->log.count - n, n, out);
    if (!out->count) return;
    u32 start = out->count, lines = 0;
    while (start > 0 && out->count - start < REPORT_BYTES) {
        if (out->data[start - 1] == '\n' && ++lines >= REPORT_LINES) break;
        --start;
    }
    while (start < out->count && ((u8)out->data[start] & 0xC0) == 0x80) ++start;
    if (start) {
        memmove(out->data, out->data + start, out->count - start);
        out->count -= start;
        out->data[out->count] = 0;
    }
}

}  // namespace

void bg_fmt_duration(u64 ms, char* out, u32 cap) {
    const u64 s = ms / 1000;
    if (s < 60) snprintf(out, cap, "%llu s", (unsigned long long)s);
    else if (s < 3600) snprintf(out, cap, "%llu min %llu s", (unsigned long long)(s / 60), (unsigned long long)(s % 60));
    else snprintf(out, cap, "%llu h %llu min", (unsigned long long)(s / 3600), (unsigned long long)(s % 3600 / 60));
}

void shell_clean_output(const char* s, u32 n, Vec<char>* out) {
    const u32 base = out->count;
    for (u32 i = 0; i < n; ++i) {
        const char c = s[i];
        if (c == 0x1B && i + 1 < n) {
            const char k = s[i + 1];
            if (k == '[') {             // CSI: parameters, then a final byte 0x40..0x7E
                i += 2;
                while (i < n && !((u8)s[i] >= 0x40 && (u8)s[i] <= 0x7E)) ++i;
            } else if (k == ']') {      // OSC: until BEL or ESC backslash
                i += 2;
                while (i < n && s[i] != 0x07 && !(s[i] == 0x1B && i + 1 < n && s[i + 1] == '\\')) ++i;
                if (i < n && s[i] == 0x1B) ++i;
            } else {
                ++i;
            }
            continue;
        }
        if (c == '\r') {
            if (i + 1 < n && s[i + 1] == '\n') continue;
            if (i + 1 == n) continue;
            u32 k = out->count;     // carriage return: the rest of the line overwrites it
            while (k > base && out->data[k - 1] != '\n') --k;
            out->count = k;
            continue;
        }
        if (c == 0x07 || c == 0x08) continue;
        buf_append(out, &c, 1);
    }
    while (out->count > base && (out->data[out->count - 1] == '\n' || out->data[out->count - 1] == ' ' || out->data[out->count - 1] == '\t'))
        --out->count;
    if (out->data) out->data[out->count] = 0;
}

// ---- worker ----

BgJob* bgjob_slot(BgJobs* o) {
    lock(o);
    BgJob* pick = nullptr;
    for (u32 i = 0; i < BGJOB_MAX && !pick; ++i)
        if (!o->jobs[i].id) pick = &o->jobs[i];
    for (int pass = 0; pass < 2 && !pick; ++pass)      // the oldest ended job the agent knows about, else any
        for (u32 i = 0; i < BGJOB_MAX; ++i) {
            BgJob* j = &o->jobs[i];
            if (ended(j) && (pass || j->reported) && (!pick || j->end_ms < pick->end_ms)) pick = j;
        }
    unlock(o);
    if (!pick) return nullptr;
    release(o, pick);
    return pick;
}

u32 bgjob_started(BgJob* j, const char* command, const char* description, const char* cwd) {
    BgJobs* o = j->owner;
    const size_t n = strlen(command);
    char* cmd = (char*)malloc(n + 1);
    if (cmd) memcpy(cmd, command, n + 1);
    lock(o);
    j->id = ++o->next_id;
    j->state = BGJ_RUNNING;
    j->start_ms = tr_now_ms();
    j->command = cmd;
    str_copy(j->description, sizeof(j->description), description ? description : "");
    str_copy(j->cwd, sizeof(j->cwd), cwd ? cwd : "");
    ++o->gen;
    const u32 id = j->id;
    void (*fn)(void*, u8) = o->on_event;
    void* u = o->user;
    unlock(o);
    HANDLE w = nullptr;
    if (RegisterWaitForSingleObject(&w, (HANDLE)j->proc.process, on_exit, j, INFINITE, WT_EXECUTEONLYONCE | WT_EXECUTELONGFUNCTION))
        j->wait = w;
    else
        on_exit(j, FALSE);
    if (fn) fn(u, BGE_STARTED);
    return id;
}

void bgjob_on_output(void* p, const char* bytes, u32 len) {
    BgJob* j = (BgJob*)p;
    BgJobs* o = j->owner;
    lock(o);
    Vec<char>* log = &j->log;
    j->log_total += len;
    if (len >= BGJOB_LOG_CAP / 2) {
        bytes += len - BGJOB_LOG_CAP / 2;
        len = BGJOB_LOG_CAP / 2;
        log->count = 0;
    } else if (log->count + len > BGJOB_LOG_CAP) {      // drop the oldest part (in big steps: amortized)
        u32 drop = log->count + len - BGJOB_LOG_CAP / 2;
        if (drop > log->count) drop = log->count;
        memmove(log->data, log->data + drop, log->count - drop);
        log->count -= drop;
    }
    vec_append(log, bytes, len);
    ++o->gen;
    void (*fn)(void*, u8) = o->on_event;
    void* u = o->user;
    unlock(o);
    if (fn) fn(u, BGE_OUTPUT);
}

BgJob* bgjobs_lock_find(BgJobs* o, u32 id) {
    lock(o);
    for (u32 i = 0; i < BGJOB_MAX && id; ++i)
        if (o->jobs[i].id == id) return &o->jobs[i];
    return nullptr;
}

void bgjobs_unlock(BgJobs* o) { unlock(o); }

bool bgjob_mark_ended(BgJob* j, i32 code, bool killed, bool reported) {
    BgJobs* o = j->owner;
    lock(o);
    const bool was = j->state == BGJ_RUNNING;
    if (was) {
        j->state = killed ? BGJ_KILLED : BGJ_EXITED;
        j->exit_code = killed ? -1 : code;
        j->end_ms = tr_now_ms();
    }
    if (reported && j->state != BGJ_RUNNING) j->reported = true;
    ++o->gen;
    unlock(o);
    return was;
}

void bgjobs_free(BgJobs* o) {
    for (u32 i = 0; i < BGJOB_MAX; ++i) {
        BgJob* j = &o->jobs[i];
        j->owner = o;
        if (j->id || j->proc.process || j->wait) release(o, j);
    }
    *o = {};
}

// ---- reports ----

u32 bgjobs_take_report(BgJobs* o, Vec<char>* out) {
    Vec<char> ex = {};
    u32 n = 0;
    const u64 now = tr_now_ms();
    lock(o);
    for (u32 i = 0; i < BGJOB_MAX; ++i) {
        BgJob* j = &o->jobs[i];
        if (!ended(j) || j->reported) continue;
        j->reported = true;
        if (!n++) buf_printf(out, "[Background task update from the app, not written by the user]\n");
        else buf_printf(out, "\n");
        char dur[48], cmd[240];
        const u64 end = j->end_ms ? j->end_ms : now;
        bg_fmt_duration(end > j->start_ms && j->start_ms ? end - j->start_ms : 0, dur, sizeof(dur));
        first_line(j->command ? j->command : "", cmd, sizeof(cmd));
        if (j->state == BGJ_KILLED) buf_printf(out, "Background shell %u was stopped by the user after %s: %s\n", j->id, dur, cmd);
        else buf_printf(out, "Background shell %u exited with code %d after %s: %s\n", j->id, j->exit_code, dur, cmd);
        excerpt(j, &ex);
        if (ex.count) {
            buf_printf(out, "Last output:\n```\n");
            buf_append(out, ex.data, ex.count);
            buf_printf(out, "\n```\n");
        } else {
            buf_printf(out, "It printed nothing.\n");
        }
        buf_printf(out, "(shell_output id %u returns what you haven't read of its output yet.)\n", j->id);
    }
    unlock(o);
    vec_free(&ex);
    return n;
}

bool bgjobs_have_report(BgJobs* o) {
    lock(o);
    bool any = false;
    for (u32 i = 0; i < BGJOB_MAX && !any; ++i) any = ended(&o->jobs[i]) && !o->jobs[i].reported;
    unlock(o);
    return any;
}

// ---- UI ----

u32 bgjobs_list(BgJobs* o, BgJobInfo* out, u32 cap, u32* gen) {
    u32 n = 0;
    lock(o);
    for (u32 i = 0; i < BGJOB_MAX && n < cap; ++i)
        if (o->jobs[i].id) fill_info(&o->jobs[i], &out[n++]);
    if (gen) *gen = o->gen;
    unlock(o);
    // Running first (oldest first), then ended ones newest first.
    for (u32 i = 1; i < n; ++i) {
        const BgJobInfo x = out[i];
        u32 k = i;
        for (; k > 0; --k) {
            const BgJobInfo* p = &out[k - 1];
            const bool xr = x.state == BGJ_RUNNING, pr = p->state == BGJ_RUNNING;
            const bool before = xr != pr ? xr : xr ? x.id < p->id : x.end_ms > p->end_ms;
            if (!before) break;
            out[k] = *p;
        }
        out[k] = x;
    }
    return n;
}

bool bgjobs_detail(BgJobs* o, u32 id, BgJobInfo* info, Vec<char>* command, Vec<char>* cwd, Vec<char>* output) {
    Vec<char> raw = {};
    BgJob* j = bgjobs_lock_find(o, id);
    if (j) {
        fill_info(j, info);
        if (command) {
            command->count = 0;
            const char* c = j->command ? j->command : "";
            buf_append(command, c, (u32)strlen(c));
        }
        if (cwd) {
            cwd->count = 0;
            buf_append(cwd, j->cwd, (u32)strlen(j->cwd));
        }
        if (output && j->log.count) vec_append(&raw, j->log.data, j->log.count);
    }
    unlock(o);
    if (j && output) {
        output->count = 0;
        u32 skip = 0;           // the dropped front may have cut a UTF-8 sequence
        while (skip < raw.count && skip < 3 && ((u8)raw.data[skip] & 0xC0) == 0x80) ++skip;
        shell_clean_output(raw.data ? raw.data + skip : "", raw.count - skip, output);
        if (!output->data) buf_append(output, "", 0);
    }
    vec_free(&raw);
    return j != nullptr;
}

bool bgjobs_stop(BgJobs* o, u32 id) {
    BgJob* j = bgjobs_lock_find(o, id);
    const bool running = j && j->state == BGJ_RUNNING;
    if (running && !j->by_user) {
        j->by_user = true;
        proc_kill(&j->proc);    // the exit wait marks it killed and fires BGE_STOPPED
        ++o->gen;
    }
    unlock(o);
    return running;
}
