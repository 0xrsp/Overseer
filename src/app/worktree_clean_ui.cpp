// Background worktree cleanup runner (app/worktree_clean_ui.h): snapshots project roots on the UI thread,
// runs worktree_clean_projects() on a worker thread, reports progress and shows a toast when done.
#include "app/worktree_clean_ui.h"
#include "app/app.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/toast.h"
#include "project/worktrees.h"
#include "zc/str.h"
#include <windows.h>
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
struct PathSlot {
    char path[512];
};

struct CleanJob {
    Vec<PathSlot> roots;
    Vec<PathSlot> keep_roots;
    char scope_name[128];       // "" = all projects; else single project's name
};
}  // namespace

static std::atomic<bool> s_busy;
static std::atomic<bool> s_cancel;
static SRWLOCK s_lock = SRWLOCK_INIT;
static HANDLE s_thread;
static bool s_done_pending;
static WorktreeCleanResult s_result;
static char s_result_scope[128];
static u32 s_prog_done, s_prog_total;
static char s_last_status[256];
static bool s_last_err;

static void on_progress(void*, u32 done, u32 total, const char*) {
    AcquireSRWLockExclusive(&s_lock);
    s_prog_done = done;
    s_prog_total = total;
    ReleaseSRWLockExclusive(&s_lock);
    app_wake();
}

static DWORD WINAPI clean_thread(void* param) {
    CleanJob* job = (CleanJob*)param;
    Vec<const char*> root_ptrs = {};
    Vec<const char*> keep_ptrs = {};
    for (u32 i = 0; i < job->roots.count; ++i) vec_push(&root_ptrs, (const char*)job->roots.data[i].path);
    for (u32 i = 0; i < job->keep_roots.count; ++i) vec_push(&keep_ptrs, (const char*)job->keep_roots.data[i].path);

    WorktreeCleanOpts opts = {};
    opts.roots = root_ptrs.data;
    opts.root_count = root_ptrs.count;
    opts.keep_roots = keep_ptrs.data;
    opts.keep_root_count = keep_ptrs.count;
    opts.min_age_ms = WORKTREE_CLEAN_MIN_AGE_MS;
    opts.cancel = &s_cancel;
    opts.on_progress = on_progress;

    WorktreeCleanResult res = {};
    worktree_clean_projects(&opts, &res);

    vec_free(&root_ptrs);
    vec_free(&keep_ptrs);

    AcquireSRWLockExclusive(&s_lock);
    s_result = res;
    str_copy(s_result_scope, sizeof(s_result_scope), job->scope_name);
    s_done_pending = true;
    ReleaseSRWLockExclusive(&s_lock);

    vec_free(&job->roots);
    vec_free(&job->keep_roots);
    free(job);

    s_busy = false;
    app_wake();
    return 0;
}

static void start_job(CleanJob* job) {
    if (s_thread) {
        CloseHandle(s_thread);
        s_thread = nullptr;
    }
    s_cancel = false;
    AcquireSRWLockExclusive(&s_lock);
    s_done_pending = false;
    s_prog_done = 0;
    s_prog_total = 0;
    ReleaseSRWLockExclusive(&s_lock);

    HANDLE h = CreateThread(nullptr, 0, clean_thread, job, 0, nullptr);
    if (!h) {
        vec_free(&job->roots);
        vec_free(&job->keep_roots);
        free(job);
        s_busy = false;
        toast_show("Couldn't start worktree cleanup.", nullptr);
        return;
    }
    s_thread = h;
    char msg[200];
    if (job->scope_name[0]) snprintf(msg, sizeof(msg), "Cleaning up worktrees for %s\xE2\x80\xA6", job->scope_name);
    else str_copy(msg, sizeof(msg), "Cleaning up project worktrees\xE2\x80\xA6");
    toast_show(msg, nullptr);
}

static void collect_all_roots(Vec<PathSlot>* out) {
    for (u32 i = 0; i < g_projects.rows.count; ++i) {
        const Project& p = g_projects.rows.data[i];
        for (u32 r = 0; r < p.root_count; ++r) {
            if (!p.roots[r][0]) continue;
            PathSlot s = {};
            str_copy(s.path, sizeof(s.path), p.roots[r]);
            vec_push(out, s);
        }
    }
}

void wt_clean_start_all() {
    if (s_busy.exchange(true)) return;
    if (!g_projects.rows.count) {
        s_busy = false;
        str_copy(s_last_status, sizeof(s_last_status), "No projects added yet.");
        s_last_err = false;
        toast_show(s_last_status, nullptr);
        return;
    }
    CleanJob* job = (CleanJob*)calloc(1, sizeof(CleanJob));
    if (!job) {
        s_busy = false;
        return;
    }
    collect_all_roots(&job->roots);
    collect_all_roots(&job->keep_roots);
    if (!job->roots.count) {
        vec_free(&job->roots);
        vec_free(&job->keep_roots);
        free(job);
        s_busy = false;
        str_copy(s_last_status, sizeof(s_last_status), "No project folders to scan.");
        s_last_err = false;
        toast_show(s_last_status, nullptr);
        return;
    }
    start_job(job);
}

void wt_clean_start_project(const char* project_id) {
    if (s_busy.exchange(true)) return;
    const Project* p = project_id ? projects_find(&g_projects, project_id) : nullptr;
    if (!p || !p->root_count) {
        s_busy = false;
        return;
    }
    CleanJob* job = (CleanJob*)calloc(1, sizeof(CleanJob));
    if (!job) {
        s_busy = false;
        return;
    }
    str_copy(job->scope_name, sizeof(job->scope_name), p->name[0] ? p->name : p->id);
    for (u32 r = 0; r < p->root_count; ++r) {
        if (!p->roots[r][0]) continue;
        PathSlot s = {};
        str_copy(s.path, sizeof(s.path), p->roots[r]);
        vec_push(&job->roots, s);
    }
    collect_all_roots(&job->keep_roots);
    start_job(job);
}

bool wt_clean_busy() { return s_busy.load(); }

bool wt_clean_status(char* out, u32 cap, bool* is_err) {
    if (is_err) *is_err = false;
    if (s_busy.load()) {
        AcquireSRWLockShared(&s_lock);
        const u32 done = s_prog_done, total = s_prog_total;
        ReleaseSRWLockShared(&s_lock);
        if (total > 0) snprintf(out, cap, "Checking worktrees (%u / %u)\xE2\x80\xA6", done < total ? done + 1 : total, total);
        else str_copy(out, cap, "Scanning projects for worktrees\xE2\x80\xA6");
        return true;
    }
    if (!s_last_status[0]) {
        out[0] = 0;
        return false;
    }
    str_copy(out, cap, s_last_status);
    if (is_err) *is_err = s_last_err;
    return true;
}

APP_HOOK(wt_clean_frame, HOOK_FRAME) {
    bool finished = false;
    WorktreeCleanResult res = {};
    char scope[128] = {};
    AcquireSRWLockExclusive(&s_lock);
    if (s_done_pending) {
        s_done_pending = false;
        res = s_result;
        str_copy(scope, sizeof(scope), s_result_scope);
        finished = true;
    }
    ReleaseSRWLockExclusive(&s_lock);
    if (!finished) return;

    if (s_thread) {
        WaitForSingleObject(s_thread, 100);
        CloseHandle(s_thread);
        s_thread = nullptr;
    }
    char summary[220];
    worktree_clean_summary(&res, summary, sizeof(summary));
    if (scope[0]) snprintf(s_last_status, sizeof(s_last_status), "%s: %s", scope, summary);
    else str_copy(s_last_status, sizeof(s_last_status), summary);
    s_last_err = res.no_git || (res.failed > 0 && res.removed == 0);
    if (!res.cancelled) toast_show(s_last_status, nullptr);
}

APP_HOOK(wt_clean_shutdown, HOOK_SHUTDOWN) {
    s_cancel = true;
    if (s_thread) {
        WaitForSingleObject(s_thread, 5000);
        CloseHandle(s_thread);
        s_thread = nullptr;
    }
}
