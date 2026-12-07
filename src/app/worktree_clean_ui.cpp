// Worktree cleanup window (app/worktree_clean_ui.h). A worker thread scans the projects for stale worktrees
// (project/worktrees.h) and measures them; the modal lists them by project with checkboxes and sizes; "Clean up"
// deletes the checked ones on the same thread while the modal shows which one, how many and how many bytes.
#include "app/worktree_clean_ui.h"
#include "app/app.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/toast.h"
#include "app/ui_widgets.h"
#include "project/worktrees.h"
#include "zc/str.h"
#include "imgui.h"
#include <windows.h>
#include <atomic>
#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
struct PathSlot {
    char path[512];
};
struct LabelSlot {
    char label[128];
};
struct CleanJob {
    Vec<PathSlot> roots;
    Vec<LabelSlot> labels;      // parallel to roots: the project's name
    Vec<PathSlot> keep_roots;
};

enum Stage : u8 { ST_CLOSED, ST_SCANNING, ST_PICK, ST_REMOVING };
enum Decision : u8 { DEC_NONE, DEC_CANCEL, DEC_CLEAN };

const char* const MODAL_ID = "Clean up worktrees###wt_clean";
}  // namespace

// ---- worker <-> UI ------------------------------------------------------------------------------------------
// The scan is published once (s_scan_ready). After that the worker only writes item sizes (under s_lock) and the UI
// only `selected`, which the worker reads after the decision.
static SRWLOCK s_lock = SRWLOCK_INIT;
static HANDLE s_thread, s_decide;
static std::atomic<bool> s_busy;            // worker thread alive
static std::atomic<bool> s_cancel;          // hard stop: abandons the scan / current deletion (Cancel, shutdown)
static std::atomic<bool> s_stop;            // soft stop: no more worktrees after the current one
static std::atomic<bool> s_size_stop;       // ends background measuring (a decision was made)
static std::atomic<u8> s_decision;
static std::atomic<bool> s_scan_ready;
static std::atomic<u32> s_scan_done, s_scan_total;
static std::atomic<bool> s_measuring;
static std::atomic<u32> s_cur_item, s_cur_pos, s_sel_total;
static std::atomic<u64> s_bytes_base, s_cur_bytes, s_bytes_total, s_last_wake_ms;
static WorktreeScan s_scan;
static WorktreeCleanResult s_scan_res;
static bool s_done_pending, s_done_removal;  // under s_lock
static WorktreeCleanResult s_result;          // under s_lock

// ---- UI thread ----------------------------------------------------------------------------------------------
static u8 s_stage;
static bool s_open_popup;
static char s_scope[128];
static Vec<u64> s_sizes;                    // this frame's snapshot of the item sizes
static char s_last_status[256];
static bool s_last_err;

static void wake_throttled() {
    const u64 now = GetTickCount64();
    if (now - s_last_wake_ms.load() < 33) return;
    s_last_wake_ms = now;
    app_wake();
}

static void on_scan_progress(void*, u32 done, u32 total, const char*) {
    s_scan_done = done;
    s_scan_total = total;
    app_wake();
}

static void on_bytes(void*, u64 bytes) {
    s_cur_bytes = bytes;
    wake_throttled();
}

static u64 item_size(u32 i) {
    AcquireSRWLockShared(&s_lock);
    const u64 v = s_scan.items.data[i].size;
    ReleaseSRWLockShared(&s_lock);
    return v;
}

static void set_item_size(u32 i, u64 v) {
    AcquireSRWLockExclusive(&s_lock);
    s_scan.items.data[i].size = v;
    ReleaseSRWLockExclusive(&s_lock);
    wake_throttled();
}

static u64 measure(u32 i, std::atomic<bool>* stop) {
    bool complete = false;
    const u64 size = worktree_dir_size(s_scan.items.data[i].path, stop, &complete);
    if (complete) set_item_size(i, size);
    return complete ? size : WORKTREE_SIZE_UNKNOWN;
}

static void remove_selected(const WorktreeCleanOpts* opts, WorktreeCleanResult* res) {
    Vec<u32> sel = {};
    for (u32 i = 0; i < s_scan.items.count; ++i)
        if (s_scan.items.data[i].selected) vec_push(&sel, i);
    s_sel_total = sel.count;

    // Sizes the background pass didn't get to yet, so the byte total is known before the first deletion.
    s_measuring = true;
    app_wake();
    u64 total = 0;
    for (u32 k = 0; k < sel.count && !s_cancel.load() && !s_stop.load(); ++k) {
        u64 size = item_size(sel.data[k]);
        if (size == WORKTREE_SIZE_UNKNOWN) size = measure(sel.data[k], &s_cancel);
        if (size != WORKTREE_SIZE_UNKNOWN) total += size;
    }
    s_bytes_total = total;
    s_measuring = false;

    u64 base = 0;
    for (u32 k = 0; k < sel.count; ++k) {
        if (s_cancel.load() || s_stop.load()) {
            res->cancelled = true;
            break;
        }
        const u32 idx = sel.data[k];
        s_cur_bytes = 0;
        s_bytes_base = base;
        s_cur_item = idx;
        s_cur_pos = k + 1;
        app_wake();
        worktree_clean_remove(opts, &s_scan, idx, res, on_bytes, nullptr);
        const u64 size = item_size(idx);
        if (size != WORKTREE_SIZE_UNKNOWN) base += size;
    }
    s_cur_bytes = 0;
    s_bytes_base = base;
    vec_free(&sel);
}

static void job_free(CleanJob* job) {
    vec_free(&job->roots);
    vec_free(&job->labels);
    vec_free(&job->keep_roots);
    free(job);
}

static DWORD WINAPI clean_thread(void* param) {
    CleanJob* job = (CleanJob*)param;
    Vec<const char*> roots = {}, labels = {}, keep = {};
    for (u32 i = 0; i < job->roots.count; ++i) vec_push(&roots, (const char*)job->roots.data[i].path);
    for (u32 i = 0; i < job->labels.count; ++i) vec_push(&labels, (const char*)job->labels.data[i].label);
    for (u32 i = 0; i < job->keep_roots.count; ++i) vec_push(&keep, (const char*)job->keep_roots.data[i].path);

    WorktreeCleanOpts opts = {};
    opts.roots = roots.data;
    opts.root_labels = labels.data;
    opts.root_count = roots.count;
    opts.keep_roots = keep.data;
    opts.keep_root_count = keep.count;
    opts.min_age_ms = WORKTREE_CLEAN_MIN_AGE_MS;
    opts.cancel = &s_cancel;
    opts.on_progress = on_scan_progress;

    WorktreeScan scan = {};
    WorktreeCleanResult res = {};
    worktree_clean_scan(&opts, &scan, &res);
    AcquireSRWLockExclusive(&s_lock);
    s_scan = scan;
    s_scan_res = res;
    ReleaseSRWLockExclusive(&s_lock);
    s_scan_ready = true;
    app_wake();

    WorktreeCleanResult removal = {};
    bool removed = false;
    if (!res.cancelled && !res.no_git && s_scan.items.count) {
        for (u32 i = 0; i < s_scan.items.count && !s_size_stop.load(); ++i) measure(i, &s_size_stop);
        app_wake();
        while (s_decision.load() == DEC_NONE && !s_cancel.load()) WaitForSingleObject(s_decide, 500);
        if (s_decision.load() == DEC_CLEAN && !s_cancel.load()) {
            opts.on_progress = nullptr;
            remove_selected(&opts, &removal);
            removed = true;
        }
    }

    AcquireSRWLockExclusive(&s_lock);
    s_result = removed ? removal : res;
    s_done_removal = removed;
    s_done_pending = true;
    ReleaseSRWLockExclusive(&s_lock);
    vec_free(&roots);
    vec_free(&labels);
    vec_free(&keep);
    job_free(job);
    s_busy = false;
    app_wake();
    return 0;
}

static void start_job(CleanJob* job, const char* scope) {
    if (s_thread) {
        CloseHandle(s_thread);
        s_thread = nullptr;
    }
    if (!s_decide) s_decide = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    worktree_scan_free(&s_scan);
    s_scan_res = {};
    s_cancel = false;
    s_stop = false;
    s_size_stop = false;
    s_decision = DEC_NONE;
    s_scan_ready = false;
    s_scan_done = 0;
    s_scan_total = 0;
    s_measuring = false;
    s_cur_item = 0;
    s_cur_pos = 0;
    s_sel_total = 0;
    s_bytes_base = 0;
    s_cur_bytes = 0;
    s_bytes_total = 0;
    s_done_pending = false;
    str_copy(s_scope, sizeof(s_scope), scope ? scope : "");

    HANDLE h = s_decide ? CreateThread(nullptr, 0, clean_thread, job, 0, nullptr) : nullptr;
    if (!h) {
        job_free(job);
        s_busy = false;
        toast_show("Couldn't start worktree cleanup.", nullptr);
        return;
    }
    s_thread = h;
    s_stage = ST_SCANNING;
    s_open_popup = true;
    app_wake();
}

static void add_root(CleanJob* job, const char* root, const char* label) {
    PathSlot s = {};
    str_copy(s.path, sizeof(s.path), root);
    vec_push(&job->roots, s);
    LabelSlot l = {};
    str_copy(l.label, sizeof(l.label), label);
    vec_push(&job->labels, l);
}

static void collect_keep_roots(CleanJob* job) {
    for (u32 i = 0; i < g_projects.rows.count; ++i) {
        const Project& p = g_projects.rows.data[i];
        for (u32 r = 0; r < p.root_count; ++r) {
            if (!p.roots[r][0]) continue;
            PathSlot s = {};
            str_copy(s.path, sizeof(s.path), p.roots[r]);
            vec_push(&job->keep_roots, s);
        }
    }
}

static void add_project_roots(CleanJob* job, const Project* p) {
    for (u32 r = 0; r < p->root_count; ++r)
        if (p->roots[r][0]) add_root(job, p->roots[r], p->name[0] ? p->name : p->id);
}

bool wt_clean_busy() { return s_busy.load() || s_stage != ST_CLOSED; }

void wt_clean_start_all() {
    if (wt_clean_busy() || s_busy.exchange(true)) return;
    CleanJob* job = (CleanJob*)calloc(1, sizeof(CleanJob));
    if (!job) {
        s_busy = false;
        return;
    }
    for (u32 i = 0; i < g_projects.rows.count; ++i) add_project_roots(job, &g_projects.rows.data[i]);
    if (!job->roots.count) {
        job_free(job);
        s_busy = false;
        str_copy(s_last_status, sizeof(s_last_status), g_projects.rows.count ? "No project folders to scan." : "No projects added yet.");
        s_last_err = false;
        toast_show(s_last_status, nullptr);
        return;
    }
    collect_keep_roots(job);
    start_job(job, nullptr);
}

void wt_clean_start_project(const char* project_id) {
    const Project* p = project_id ? projects_find(&g_projects, project_id) : nullptr;
    if (!p || !p->root_count || wt_clean_busy() || s_busy.exchange(true)) return;
    CleanJob* job = (CleanJob*)calloc(1, sizeof(CleanJob));
    if (!job) {
        s_busy = false;
        return;
    }
    add_project_roots(job, p);
    collect_keep_roots(job);
    start_job(job, p->name[0] ? p->name : p->id);
}

bool wt_clean_status(char* out, u32 cap, bool* is_err) {
    if (is_err) *is_err = false;
    if (s_stage == ST_SCANNING) {
        const u32 done = s_scan_done.load(), total = s_scan_total.load();
        if (total > 0) snprintf(out, cap, "Checking worktrees (%u / %u)\xE2\x80\xA6", done < total ? done + 1 : total, total);
        else str_copy(out, cap, "Scanning projects for worktrees\xE2\x80\xA6");
        return true;
    }
    if (s_stage == ST_PICK) {
        str_copy(out, cap, "Choosing worktrees to clean up\xE2\x80\xA6");
        return true;
    }
    if (s_stage == ST_REMOVING) {
        snprintf(out, cap, "Deleting worktrees (%u / %u)\xE2\x80\xA6", s_cur_pos.load(), s_sel_total.load());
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

// ---- modal --------------------------------------------------------------------------------------------------

static void close_window(u8 decision) {
    if (s_stage == ST_SCANNING) s_cancel = true;
    s_decision = decision;
    s_size_stop = true;
    if (s_decide) SetEvent(s_decide);
    s_stage = ST_CLOSED;
}

static void removal_summary(const WorktreeCleanResult* r, char* out, u32 cap) {
    char freed[32], buf[96];
    ui_fmt_bytes(r->bytes_freed, freed, sizeof(freed));
    if (r->removed) snprintf(out, cap, "Removed %u %s, freed %s.", r->removed, r->removed == 1 ? "worktree" : "worktrees", freed);
    else str_copy(out, cap, "No worktrees removed.");
    if (r->failed) {
        snprintf(buf, sizeof(buf), " %u couldn't be removed (files in use?).", r->failed);
        str_append(out, cap, buf);
    }
    const u32 kept = r->kept_recent + r->kept_dirty + r->kept_unpushed + r->kept_locked;
    if (kept) {
        snprintf(buf, sizeof(buf), " %u kept: changed since the scan.", kept);
        str_append(out, cap, buf);
    }
    if (r->cancelled) str_append(out, cap, " Stopped early.");
}

// Why the other worktrees aren't listed: "Not listed: 2 with uncommitted changes · 1 locked."
static void kept_line(const WorktreeCleanResult* r, char* out, u32 cap) {
    out[0] = 0;
    char buf[64];
    auto add = [&](u32 n, const char* what) {
        if (!n) return;
        snprintf(buf, sizeof(buf), "%s%u %s", out[0] ? " \xC2\xB7 " : "Not listed: ", n, what);
        str_append(out, cap, buf);
    };
    add(r->kept_dirty, "with uncommitted changes");
    add(r->kept_unpushed, "with unpushed commits");
    add(r->kept_recent, "used in the last 24 h");
    add(r->kept_locked, "locked");
    if (out[0]) str_append(out, cap, ".");
}

// Text right-aligned at right_x on the current line.
static void text_right(f32 right_x, ImVec4 col, const char* s) {
    ImGui::SameLine();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::CalcTextSize(s).x;
    if (right_x - w > p.x) ImGui::SetCursorScreenPos(ImVec2(right_x - w, p.y));
    ImGui::TextColored(col, "%s", s);
}

static void size_text(u64 size, char* out, u32 cap) {
    if (size == WORKTREE_SIZE_UNKNOWN) str_copy(out, cap, "\xE2\x80\xA6");
    else ui_fmt_bytes(size, out, cap);
}

static void draw_title() {
    ImGui::PushFont(g_fonts.bold, ImGui::GetFontSize() * 1.1f);
    if (s_scope[0]) ImGui::Text("Clean up worktrees \xE2\x80\x94 %s", s_scope);
    else ImGui::TextUnformatted("Clean up project worktrees");
    ImGui::PopFont();
}

static void draw_scanning() {
    const u32 done = s_scan_done.load(), total = s_scan_total.load();
    char overlay[48] = "";
    if (total) snprintf(overlay, sizeof(overlay), "%u / %u", done < total ? done + 1 : total, total);
    ImGui::TextUnformatted(total ? "Checking worktrees\xE2\x80\xA6" : "Finding project worktrees\xE2\x80\xA6");
    ImGui::ProgressBar(total ? (f32)done / (f32)total : 0.0f, ImVec2(-FLT_MIN, 0.0f), overlay);
    ImGui::Spacing();
    if (ui_button("Cancel", UI_BTN_TONAL) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) close_window(DEC_CANCEL);
}

static void draw_row(u32 i, f32 right_x, f32 size_w) {
    WorktreeCandidate* c = &s_scan.items.data[i];
    ImGui::PushID((int)i);
    ImGui::Indent();
    ui_checkbox("##wt", &c->selected);
    ImGui::SameLine();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushClipRect(ImVec2(p.x, p.y - 2000.0f), ImVec2(right_x - size_w, p.y + 2000.0f), true);
    ImGui::TextUnformatted(c->name);
    ui_item_tooltip("%s", c->path);
    const char* branch = !strncmp(c->entry.branch, "refs/heads/", 11) ? c->entry.branch + 11 : c->entry.branch;
    if (!branch[0]) branch = "detached";
    if (strcmp(branch, c->name)) {
        ImGui::SameLine();
        ImGui::TextColored(ui_col_dim(), "%s", branch);
    }
    char ago[48];
    ui_time_ago(c->last_touch_ms, ago, sizeof(ago));
    ImGui::SameLine();
    ImGui::TextColored(ui_col_dim(), "\xC2\xB7 %s", ago);
    ImGui::PopClipRect();
    char size[32];
    size_text(s_sizes.data[i], size, sizeof(size));
    text_right(right_x, ui_col_dim(), size);
    ImGui::Unindent();
    ImGui::PopID();
}

static void draw_pick() {
    const WorktreeCleanResult& r = s_scan_res;
    const u32 n = s_scan.items.count;
    char kept[256];
    kept_line(&r, kept, sizeof(kept));
    if (r.no_git || r.cancelled || !n) {
        if (r.no_git) ui_colored_wrapped(ui_col_error(), "Couldn't find git, so no worktrees were checked.");
        else if (r.cancelled) ImGui::TextUnformatted("The scan was cancelled.");
        else if (!r.repos_checked) ImGui::TextUnformatted("No git repositories found in your projects.");
        else ImGui::TextUnformatted(r.worktrees_found ? "No worktrees to clean up." : "No project worktrees found.");
        if (kept[0]) ui_hint(kept);
        ImGui::Spacing();
        if (ui_button("Close", UI_BTN_FILLED) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) close_window(DEC_CANCEL);
        return;
    }

    s_sizes.count = 0;
    if (!vec_reserve(&s_sizes, n)) return;
    s_sizes.count = n;
    AcquireSRWLockShared(&s_lock);
    for (u32 i = 0; i < n; ++i) s_sizes.data[i] = s_scan.items.data[i].size;
    ReleaseSRWLockShared(&s_lock);

    u32 sel = 0;
    u64 sel_bytes = 0;
    bool sel_unknown = false;
    for (u32 i = 0; i < n; ++i) {
        if (!s_scan.items.data[i].selected) continue;
        ++sel;
        if (s_sizes.data[i] == WORKTREE_SIZE_UNKNOWN) sel_unknown = true;
        else sel_bytes += s_sizes.data[i];
    }

    ui_hint("No uncommitted changes, no unpushed commits and no activity for 24 hours. Cleaning up deletes each "
            "checked worktree's folder and its merged branch.");
    ImGui::Spacing();

    const f32 fs = ImGui::GetFontSize();
    const f32 size_w = floorf(fs * 6.0f);
    {
        bool all = sel == n;
        const f32 right_x = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x - ImGui::GetStyle().WindowPadding.x;
        if (ui_checkbox("Select all##wt_all", &all, sel > 0 && sel < n))
            for (u32 i = 0; i < n; ++i) s_scan.items.data[i].selected = all;
        char bytes[32], summary[96];
        ui_fmt_bytes(sel_bytes, bytes, sizeof(bytes));
        snprintf(summary, sizeof(summary), "%u of %u selected \xC2\xB7 %s%s", sel, n, bytes, sel_unknown ? "+" : "");
        text_right(right_x, ui_col_dim(), summary);
    }

    const f32 row_h = ImGui::GetFrameHeightWithSpacing();
    const f32 list_h = fminf((f32)(n + s_scan.repos.count) * row_h + ImGui::GetStyle().WindowPadding.y * 2.0f, floorf(fs * 22.0f));
    if (ui_begin_pane("##wt_list", ImVec2(0.0f, list_h))) {
        const f32 right_x = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        for (u32 a = 0; a < n;) {
            const u32 repo = s_scan.items.data[a].repo;
            u32 b = a, gsel = 0;
            u64 gbytes = 0;
            bool gunknown = false;
            for (; b < n && s_scan.items.data[b].repo == repo; ++b) {
                if (s_scan.items.data[b].selected) ++gsel;
                if (s_sizes.data[b] == WORKTREE_SIZE_UNKNOWN) gunknown = true;
                else gbytes += s_sizes.data[b];
            }
            const u32 cnt = b - a;
            ImGui::PushID((int)(0x10000 + repo));
            bool gall = gsel == cnt;
            if (ui_checkbox("##grp", &gall, gsel > 0 && gsel < cnt))
                for (u32 i = a; i < b; ++i) s_scan.items.data[i].selected = gall;
            ImGui::SameLine();
            ImGui::PushFont(g_fonts.bold, 0.0f);
            ImGui::TextUnformatted(s_scan.repos.data[repo].label);
            ImGui::PopFont();
            ImGui::SameLine();
            ImGui::TextColored(ui_col_dim(), "%u", cnt);
            char size[32];
            ui_fmt_bytes(gbytes, size, sizeof(size));
            if (gunknown) str_append(size, sizeof(size), "+");
            text_right(right_x, ui_col_dim(), size);
            ImGui::PopID();
            for (u32 i = a; i < b; ++i) draw_row(i, right_x, size_w);
            a = b;
        }
    }
    ImGui::EndChild();
    if (kept[0]) ui_hint(kept);

    ImGui::Spacing();
    char label[48];
    snprintf(label, sizeof(label), sel ? "Clean up %u###wt_go" : "Clean up###wt_go", sel);
    ImGui::BeginDisabled(!sel);
    const bool go = ui_button(label, UI_BTN_DANGER);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ui_button("Cancel", UI_BTN_TEXT) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        close_window(DEC_CANCEL);
    } else if (go) {
        s_decision = DEC_CLEAN;
        s_size_stop = true;
        SetEvent(s_decide);
        s_stage = ST_REMOVING;
    }
}

static void draw_removing() {
    const u32 pos = s_cur_pos.load(), total = s_sel_total.load();
    const u64 btotal = s_bytes_total.load();
    char left[400], right[96];
    f32 frac = 0.0f;
    if (s_measuring.load() || !pos) {
        str_copy(left, sizeof(left), "Measuring the selected worktrees\xE2\x80\xA6");
        right[0] = 0;
    } else {
        const u32 idx = s_cur_item.load();
        const WorktreeCandidate* c = &s_scan.items.data[idx < s_scan.items.count ? idx : 0];
        u64 cur_size = item_size(idx < s_scan.items.count ? idx : 0);
        if (cur_size == WORKTREE_SIZE_UNKNOWN) cur_size = 0;
        u64 cur = s_cur_bytes.load();
        if (cur > cur_size) cur = cur_size;
        const u64 done = s_bytes_base.load() + cur;
        char cs[32], ds[32], ts[32];
        ui_fmt_bytes(cur_size, cs, sizeof(cs));
        ui_fmt_bytes(done, ds, sizeof(ds));
        ui_fmt_bytes(btotal, ts, sizeof(ts));
        snprintf(left, sizeof(left), "Deleting %s/%s (%s)", s_scan.repos.data[c->repo].label, c->name, cs);
        snprintf(right, sizeof(right), "%u / %u  (%s / %s)", pos, total, ds, ts);
        frac = btotal ? (f32)((f64)done / (f64)btotal) : (f32)(pos - 1) / (f32)(total ? total : 1);
        if (frac > 1.0f) frac = 1.0f;
    }
    const f32 right_x = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const f32 right_w = right[0] ? ImGui::CalcTextSize(right).x + ImGui::GetFontSize() : 0.0f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushClipRect(ImVec2(p.x, p.y), ImVec2(right_x - right_w, p.y + ImGui::GetTextLineHeightWithSpacing()), true);
    ImGui::TextUnformatted(left);
    ImGui::PopClipRect();
    if (right[0]) text_right(right_x, ui_col_dim(), right);
    char pct[16];
    snprintf(pct, sizeof(pct), "%.0f%%", (f64)frac * 100.0);
    ImGui::ProgressBar(frac, ImVec2(-FLT_MIN, 0.0f), pct);
    ImGui::Spacing();
    const bool stopping = s_stop.load();
    ImGui::BeginDisabled(stopping);
    if (ui_button(stopping ? "Stopping\xE2\x80\xA6" : "Stop", UI_BTN_TONAL)) s_stop = true;
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui_col_dim(), "Stops after the current worktree.");
}

static void draw_modal() {
    if (s_open_popup && s_stage != ST_CLOSED) {
        s_open_popup = false;
        if (!ImGui::IsPopupOpen(MODAL_ID)) ImGui::OpenPopup(MODAL_ID);
    }
    if (!ImGui::IsPopupOpen(MODAL_ID)) return;
    if (s_stage == ST_SCANNING && s_scan_ready.load()) s_stage = ST_PICK;

    const f32 fs = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(floorf(fs * 42.0f), 0.0f));
    if (!ImGui::BeginPopupModal(MODAL_ID, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
        return;
    draw_title();
    ImGui::Spacing();
    switch (s_stage) {
        case ST_SCANNING: draw_scanning(); break;
        case ST_PICK: draw_pick(); break;
        case ST_REMOVING: draw_removing(); break;
        default: break;
    }
    if (s_stage == ST_CLOSED) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

APP_HOOK(wt_clean_frame, HOOK_FRAME) {
    bool finished = false, removal = false;
    WorktreeCleanResult res = {};
    AcquireSRWLockExclusive(&s_lock);
    if (s_done_pending) {
        s_done_pending = false;
        finished = true;
        removal = s_done_removal;
        res = s_result;
    }
    ReleaseSRWLockExclusive(&s_lock);
    if (finished) {
        if (s_thread) {
            WaitForSingleObject(s_thread, 100);
            CloseHandle(s_thread);
            s_thread = nullptr;
        }
        if (removal) {
            removal_summary(&res, s_last_status, sizeof(s_last_status));
            s_last_err = res.failed > 0 && res.removed == 0;
            toast_show(s_last_status, nullptr);
            s_stage = ST_CLOSED;
        }
    }
    draw_modal();
    if (s_stage == ST_CLOSED && !s_busy.load() && (s_scan.items.data || s_scan.repos.data)) {
        worktree_scan_free(&s_scan);
        vec_free(&s_sizes);
    }
}

APP_HOOK(wt_clean_shutdown, HOOK_SHUTDOWN) {
    s_cancel = true;
    s_size_stop = true;
    s_decision = DEC_CANCEL;
    if (s_decide) SetEvent(s_decide);
    if (s_thread) {
        WaitForSingleObject(s_thread, 5000);
        CloseHandle(s_thread);
        s_thread = nullptr;
    }
}
