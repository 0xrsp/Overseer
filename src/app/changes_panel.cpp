// The "Changes" panel (app/changes_panel.h): the active session's changed files (sess_changed_files + sess_original
// against the file on disk now), re-read when the transcript grows or the session changes; list on top, diff below.
#include "app/changes_panel.h"
#include "app/changes_panel_rows.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "zc/fileio.h"
#include "zc/str.h"
#include "project/paths.h"
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Vec<ChangeFile> s_files;
static i32 s_sel = -1;
static bool s_split;
static AgentSession* s_session;         // the files belong to it (null: none / demo)
static u32 s_seen_msgs = ~0u;
static u8 s_seen_state = 0xFF;
static bool s_demo_loaded;
static i32 s_revert = -1;               // file waiting for the revert confirmation
static bool s_revert_open;

static char s_pending[1024];             // changes_show: file to select once the files are loaded
static bool s_pending_set;

static void free_contents(Vec<ChangeFile>* v) {
    for (u32 i = 0; i < v->count; ++i) {
        free(v->data[i].before);
        free(v->data[i].after);
    }
    v->count = 0;
}

void changes_free(Vec<ChangeFile>* files) {
    free_contents(files);
    vec_free(files);
}

static void free_files() {
    free_contents(&s_files);
    changes_diff_reset();
}

static void finish_file(ChangeFile* f, const char* root) {
    const u32 rl = root ? (u32)strlen(root) : 0;
    const char* rel = f->path;
    if (rl && !_strnicmp(f->path, root, rl) && f->path[rl] == '\\') rel = f->path + rl + 1;
    str_copy(f->rel, sizeof(f->rel), rel);
    f->binary = (f->before && diff_is_binary(f->before, f->before_len)) || (f->after && diff_is_binary(f->after, f->after_len));
    if (!f->binary && !f->too_big) diff_count_texts(f->before, f->before_len, f->after, f->after_len, &f->added, &f->deleted);
}

static const char* session_root(AgentSession* s) {
    for (u32 i = 0; i < g_sessions.count; ++i)
        if (g_sessions.open[i].s == s) {
            static char root[PATH_CAP];     // project main folder or the chat's scratch folder
            return state_session_root(g_sessions.open[i].project, g_sessions.open[i].id, false, root, sizeof(root)) ? root : nullptr;
        }
    return nullptr;
}

void changes_load(AgentSession* s, const char* root, Vec<ChangeFile>* out) {
    free_contents(out);
    Vec<char> list = {};
    sess_changed_files(s, &list);
    for (u32 i = 0; i < list.count;) {
        const char* path = list.data + i;
        const u32 n = (u32)strlen(path);
        i += n + 1;
        if (!n) continue;
        ChangeFile* f = vec_push(out);
        if (!f) break;
        str_copy(f->path, sizeof(f->path), path);
        Vec<char> orig = {};
        bool existed = false;
        f->known = sess_original(s, path, &orig, &existed);
        if (f->known && existed) {
            f->existed = true;
            f->before_len = orig.count;
            vec_push(&orig, '\0');
            f->before = orig.data;          // ownership moves to the file entry
        } else {
            vec_free(&orig);
        }
        u32 len = 0;
        f->after = file_read_all(path, CHANGES_FILE_MAX, &len);
        f->after_len = len;
        f->exists = f->after != nullptr || path_is_file(path);
        f->too_big = f->exists && !f->after;
        if (f->before_len > CHANGES_FILE_MAX) f->too_big = true;
        finish_file(f, root);
    }
    vec_free(&list);
}

static bool same_path(const char* a, const char* b) {
    for (;; ++a, ++b) {
        char x = *a == '/' ? '\\' : *a, y = *b == '/' ? '\\' : *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return false;
        if (!x) return true;
    }
}

i32 changes_find(const ChangeFile* files, u32 n, const char* path) {
    if (!path || !path[0]) return -1;
    for (u32 i = 0; i < n; ++i)
        if (same_path(files[i].path, path)) return (i32)i;
    for (u32 i = 0; i < n; ++i)
        if (same_path(files[i].rel, path)) return (i32)i;
    return -1;
}

static void load_session(AgentSession* s) {
    char keep[1024] = {};
    if (s_sel >= 0 && (u32)s_sel < s_files.count) str_copy(keep, sizeof(keep), s_files.data[s_sel].path);
    free_files();
    s_sel = -1;
    changes_load(s, session_root(s), &s_files);
    if (keep[0]) s_sel = changes_find(s_files.data, s_files.count, keep);
    if (s_pending_set) {
        const i32 want = changes_find(s_files.data, s_files.count, s_pending);
        if (want >= 0) s_sel = want;
        s_pending_set = false;
    }
    if (s_sel < 0 && s_files.count) s_sel = 0;
}

// ---- demo ----------------------------------------------------------------------------------------------

static char* dup(const char* s, u32* len) {
    *len = (u32)strlen(s);
    char* p = (char*)malloc(*len + 1);
    if (p) memcpy(p, s, *len + 1);
    return p;
}

static void load_demo() {
    free_files();
    static const char BEFORE[] =
        "// net/http.cpp (excerpt)\n#include \"net/http.h\"\n\nHttpResult http_send(HttpClient* c, const HttpRequest* req) {\n"
        "    HttpResult r = {};\n    if (!open_request(c, req, &r)) return r;\n    if (!WinHttpSendRequest(r.handle, nullptr, 0, nullptr, 0, 0, 0)) {\n"
        "        r.error = GetLastError();\n        return r;\n    }\n    read_response(&r);\n    return r;   // 429 / 503 are returned as-is\n}\n";
    static const char AFTER[] =
        "// net/http.cpp (excerpt)\n#include \"net/http.h\"\n#include \"net/retry.h\"\n\nHttpResult http_send(HttpClient* c, const HttpRequest* req) {\n"
        "    HttpResult r = {};\n    if (!open_request(c, req, &r)) return r;\n    if (!WinHttpSendRequest(r.handle, nullptr, 0, nullptr, 0, 0, 0)) {\n"
        "        r.error = GetLastError();\n        return r;\n    }\n    for (u32 attempt = 0;; ++attempt) {\n        read_response(&r);\n"
        "        if (!should_retry(c, &r, attempt)) break;\n        Sleep(backoff_ms(c, attempt, r.retry_after_ms));\n    }\n"
        "    return r;   // gives up after max_attempts\n}\n";
    static const char NEW_FILE[] =
        "#include \"test.h\"\n#include \"net/retry.h\"\n\nTEST(test_backoff, \"net: retry backoff schedule\") {\n"
        "    HttpClient c = {};\n    c.base_delay_ms = 250;\n    CHECK(backoff_ms(&c, 0, 0) >= 200);\n}\n";
    static const char OLD_DOC[] = "# Retries\n\nNot implemented yet.\n";
    struct Demo { const char* rel; const char* before; const char* after; };
    static const Demo DEMO[] = { { "src\\net\\http.cpp", BEFORE, AFTER }, { "tests\\test_retry.cpp", nullptr, NEW_FILE }, { "docs\\retries.md", OLD_DOC, nullptr } };
    for (const Demo& d : DEMO) {
        ChangeFile* f = vec_push(&s_files);
        if (!f) break;
        snprintf(f->path, sizeof(f->path), "C:\\demo\\%s", d.rel);
        if (d.before) f->before = dup(d.before, &f->before_len);
        if (d.after) f->after = dup(d.after, &f->after_len);
        f->existed = d.before != nullptr;
        f->exists = d.after != nullptr;
        f->known = true;
        finish_file(f, "C:\\demo");
    }
    s_sel = 0;
    char v[16];
    s_split = GetEnvironmentVariableA("ADE_DEMO_CHANGES", v, sizeof(v)) && !strcmp(v, "split");     // dev: side by side
}

// ---- actions -------------------------------------------------------------------------------------------

static void open_file(const ChangeFile* f) {
    if (f->exists) ui_open_file(f->path);
}

bool changes_revert_file(const ChangeFile* f) {
    if (!f->known) return false;
    if (f->existed) return file_write_atomic(f->path, f->before ? f->before : "", f->before_len);
    return !f->exists || file_delete(f->path);
}

void changes_reload() { s_seen_msgs = ~0u; }

void changes_show(const char* path) {
    s_pending_set = path && path[0];
    str_copy(s_pending, sizeof(s_pending), s_pending_set ? path : "");
    changes_reload();
    panel_focus("Changes");
}

static void revert(ChangeFile* f) {
    const bool ok = changes_revert_file(f);
    if (!ok) sessui_flash("Couldn't revert the file (in use or read-only?).", true);
    else sessui_flash(f->existed ? "File restored." : "File deleted (it didn't exist before the session).", false);
    s_seen_msgs = ~0u;      // reload
}

static void revert_dialog() {
    if (s_revert_open) {
        ImGui::OpenPopup("Revert file?");
        s_revert_open = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Revert file?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    if (s_revert < 0 || (u32)s_revert >= s_files.count) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    ChangeFile* f = &s_files.data[s_revert];
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + px(ImGui::GetFontSize() * 30));
    ImGui::Text(f->existed ? "%s is restored to its content before this session (+%u / \xE2\x88\x92%u lines are undone)."
                           : "%s didn't exist before this session and is deleted.",
                f->rel, f->added, f->deleted);
    ImGui::TextDisabled("Other edits made to it since are lost too.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    if (ui_button("Revert", UI_BTN_DANGER)) {
        if (s_session && f->known) revert(f);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// ---- drawing -------------------------------------------------------------------------------------------

static void counts(ImDrawList* dl, f32 right, f32 y, u32 add, u32 del, f32 size) {
    char a[16], d[16];
    snprintf(a, sizeof(a), "+%u", add);
    snprintf(d, sizeof(d), "\xE2\x88\x92%u", del);
    const f32 dw = text_width(g_fonts.mono, size, d, nullptr), aw = text_width(g_fonts.mono, size, a, nullptr);
    dl->AddText(g_fonts.mono, size, ImVec2(right - dw, y), col32(g_pal.error), d);
    dl->AddText(g_fonts.mono, size, ImVec2(right - dw - aw - size * 0.6f, y), col32(g_pal.ok), a);
}

static void file_row(u32 i) {
    ChangeFile* f = &s_files.data[i];
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize(), h = px(ImGui::GetFrameHeight());
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    ImGui::PushID((int)i);
    if (ImGui::InvisibleButton("##file", ImVec2(w, h))) s_sel = (i32)i;
    const bool hov = ImGui::IsItemHovered();
    if (hov) ui_item_tooltip("%s", f->path);
    if (ImGui::BeginPopupContextItem("##file_menu")) {
        if (ImGui::MenuItem("Open file", nullptr, false, f->exists && s_session)) open_file(f);
        if (ImGui::MenuItem("Open externally", nullptr, false, f->exists && s_session)) ui_open_file_external(f->path);
        if (ImGui::MenuItem("Revert file\xE2\x80\xA6", nullptr, false, s_session && f->known)) {
            s_revert = (i32)i;
            s_revert_open = true;
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    if ((i32)i == s_sel) dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), col32(g_pal.primary_container), px(fs * 0.2f));
    else if (hov) ui_hot_rect(dl, a, ImVec2(a.x + w, a.y + h));       // no hover box: the row lights up
    const char* tag = !f->existed ? "A" : !f->exists ? "D" : "M";
    const ImVec4 tc = !f->existed ? g_pal.ok : !f->exists ? g_pal.error : g_pal.warn;
    const f32 ty = a.y + px((h - fs) * 0.5f);
    dl->AddText(g_fonts.bold, fs, ImVec2(a.x + px(fs * 0.4f), ty), col32(tc), tag);
    const f32 sf = px(fs * 0.86f);
    const f32 cnt_w = px(fs * 5.5f);
    if (!f->binary && !f->too_big) counts(dl, a.x + w - px(fs * 0.4f), a.y + px((h - sf) * 0.5f), f->added, f->deleted, sf);
    // Path: folder dim, file name normal.
    const char* name = strrchr(f->rel, '\\');
    name = name ? name + 1 : f->rel;
    const f32 x = a.x + px(fs * 1.6f), right = a.x + w - cnt_w;
    dl->PushClipRect(ImVec2(x, a.y), ImVec2(right, a.y + h), true);
    dl->AddText(g_fonts.regular, fs, ImVec2(x, ty), col32(g_pal.on_surface), name);
    if (name != f->rel) {
        const f32 nw = text_width(g_fonts.regular, fs, name, nullptr);
        dl->AddText(g_fonts.regular, sf, ImVec2(x + nw + px(fs * 0.5f), a.y + px((h - sf) * 0.5f)), col32(g_pal.on_surface_variant), f->rel, name - 1);
    }
    dl->PopClipRect();
    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(w, h));
}

static void refresh_if_needed() {
    AgentSession* s = state_active_session();
    if (!s) {
        if (s_session) { free_files(); s_session = nullptr; s_seen_msgs = ~0u; }
        if (demo_env("ADE_DEMO_CHANGES") && !s_demo_loaded) {
            load_demo();
            s_demo_loaded = true;
        }
        return;
    }
    s_demo_loaded = false;
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    const u32 msgs = t ? t->msgs.count : 0;
    const SessStatus* st = sess_status(s);
    const u8 state = st ? st->state : (u8)SS_IDLE;
    sess_unlock_read(s);
    if (s != s_session || msgs != s_seen_msgs || state != s_seen_state) {
        s_session = s;
        s_seen_msgs = msgs;
        s_seen_state = state;
        load_session(s);
    }
}

// Dev: with ADE_DEMO_CHANGES the panel is brought to front for screenshots (the Browser tab is first otherwise).
APP_HOOK(changes_demo_focus, HOOK_FRAME) {
    static u32 s_frames;
    if (++s_frames == 3 && demo_env("ADE_DEMO_CHANGES")) panel_focus("Changes");
}

PANEL(draw_changes, "Changes", DOCK_RIGHT) {
    refresh_if_needed();
    const f32 fs = ImGui::GetFontSize();
    if (!s_files.count) {
        ImGui::TextDisabled(s_session ? "No files changed in this session yet." : "Files the agent changes show up here.");
        return;
    }
    u32 add = 0, del = 0;
    for (u32 i = 0; i < s_files.count; ++i) {
        add += s_files.data[i].added;
        del += s_files.data[i].deleted;
    }
    ImGui::Text("%u file%s changed", s_files.count, s_files.count == 1 ? "" : "s");
    ImGui::SameLine();
    const ImVec2 cp = ImGui::GetCursorScreenPos();
    counts(ImGui::GetWindowDrawList(), cp.x + px(fs * 6), cp.y, add, del, fs);
    ImGui::NewLine();
    const f32 row_h = px(ImGui::GetFrameHeight());
    const f32 avail_h = ImGui::GetContentRegionAvail().y;
    f32 list_h = row_h * (f32)s_files.count + 2;
    if (list_h > avail_h * 0.35f) list_h = px(avail_h * 0.35f);
    if (ImGui::BeginChild("##files", ImVec2(0, list_h), ImGuiChildFlags_None)) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
        for (u32 i = 0; i < s_files.count; ++i) file_row(i);
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    ImGui::Separator();
    if (s_sel >= 0 && (u32)s_sel < s_files.count) {
        ChangeFile* f = &s_files.data[s_sel];
        // Toolbar: file, view mode, actions.
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(f->rel);
        const bool can_split = f->existed && f->exists && !f->binary && !f->too_big;
        const char* l_open = "Open";
        const char* l_rev = "Revert\xE2\x80\xA6";
        const char* l_mode = s_split ? "Unified" : "Side by side";
        const ImGuiStyle& st = ImGui::GetStyle();
        f32 bw = ImGui::CalcTextSize(l_open).x + ImGui::CalcTextSize(l_rev).x + st.FramePadding.x * 4 + st.ItemSpacing.x;
        if (can_split) bw += ImGui::CalcTextSize(l_mode).x + st.FramePadding.x * 2 + st.ItemSpacing.x;
        const f32 tw = ImGui::GetContentRegionAvail().x;
        if (ImGui::CalcTextSize(f->rel).x + bw + st.ItemSpacing.x < tw) ImGui::SameLine(ImGui::GetCursorPosX() + tw - bw);
        if (can_split) {
            if (ImGui::Button(l_mode)) s_split = !s_split;
            ImGui::SameLine();
        }
        ImGui::BeginDisabled(!s_session || !f->exists);
        if (ImGui::Button(l_open)) open_file(f);
        ImGui::EndDisabled();
        theme_help("Open the file");
        ImGui::SameLine();
        ImGui::BeginDisabled(!s_session || !f->known);
        if (ImGui::Button(l_rev)) {
            s_revert = s_sel;
            s_revert_open = true;
        }
        ImGui::EndDisabled();
        theme_help("Put back the content from before this session");
        changes_diff_draw(f, can_split && s_split, ImGui::GetContentRegionAvail().y);
    }
    revert_dialog();
}
