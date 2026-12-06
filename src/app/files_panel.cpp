// The "Files" panel (right sidebar tab): lazy directory tree + search across the active session's project roots
// (or chat scratch folder, or a selected project when no session is open). Files open in the built-in editor,
// image viewer, or safely via the shell; right-click offers Attach to chat, Reveal in Explorer, Open in Terminal,
// and Copy path.
#include "agent/fsutil.h"
#include "app/app.h"
#include "app/chat_view.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/terminal.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "project/chats.h"
#include "project/paths.h"
#include "text/editor_files.h"
#include "text/file_tree.h"
#include "text/highlight.h"
#include "text/link_target.h"
#include "zc/clipboard.h"
#include "zc/fileio.h"
#include "zc/fnv.h"
#include "zc/pathsafe.h"
#include "zc/shellopen.h"
#include "zc/str.h"
#include "imgui_internal.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 FILES_DIR_MAX = 5000;
constexpr u32 FILES_TREE_DEPTH_MAX = 32;
constexpr u32 FILES_SEARCH_MAX = 12000;
constexpr u32 FILES_SEARCH_DEPTH = 12;
constexpr u32 FILES_HITS_MAX = 400;
constexpr u32 FILES_WCAP = 4096;

struct SearchEntry {
    u32 name_off;
    u32 path_off;
    u32 rel_off;
    u64 size;
    u8 root_idx;
    bool is_dir;
    bool is_link;
};

struct SearchHit {
    u32 entry;
    i32 score;
};
}  // namespace

static FileTree s_tree;
static Vec<char> s_expanded;            // NUL-separated expanded directory full paths
static char s_selected[PATH_CAP];       // selected full path
static bool s_selected_is_dir;
static char s_roots[PROJECT_ROOTS_MAX][PATH_CAP];
static u32 s_root_count;
static char s_root_title[160];
static bool s_root_is_chat;
static bool s_chat_no_dir;
static u64 s_roots_sig;
static char s_pick_project[PROJECT_ID_LEN];     // fallback project when no session is active

static AgentSession* s_session;
static u32 s_seen_msgs = ~0u;
static u8 s_seen_state = 0xFF;
static bool s_scroll_to_sel;

// Search state
static char s_query[128];
static Vec<SearchEntry> s_search;
static Vec<char> s_search_pool;
static Vec<SearchHit> s_hits;
static bool s_search_loaded;
static u64 s_hits_query_hash = ~0ull;

// Context menu state (opened outside the clipper loop)
static char s_menu_path[PATH_CAP];
static char s_menu_rel[PATH_CAP];
static bool s_menu_is_dir;
static u8 s_menu_root_idx;
static bool s_open_menu;

// ---- helpers -----------------------------------------------------------------------------------------------

static bool paths_same(const char* a, const char* b) {
    for (;; ++a, ++b) {
        char x = *a == '/' ? '\\' : *a;
        char y = *b == '/' ? '\\' : *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return false;
        if (!x) return true;
    }
}

static const char* base_name(const char* path) {
    const char* name = path;
    for (const char* p = path; *p; ++p)
        if (*p == '\\' || *p == '/') name = p + 1;
    return name[0] ? name : path;
}

static bool join_rel(const char* parent_rel, const char* name, char* out, u32 cap) {
    if (!parent_rel || !parent_rel[0] || !strcmp(parent_rel, ".")) return str_copy(out, cap, name) == (u32)strlen(name);
    const int n = snprintf(out, cap, "%s/%s", parent_rel, name);
    return n > 0 && (u32)n < cap;
}

static void select_path(const char* path, bool is_dir) {
    str_copy(s_selected, sizeof(s_selected), path ? path : "");
    s_selected_is_dir = is_dir;
}

static void copy_to_clipboard(const char* text) {
    if (!text || !text[0]) return;
    if (!clipboard_set(app_hwnd(), text, (u32)strlen(text))) sessui_flash("Couldn't copy to the clipboard.", true);
}

static bool row_hovered(ImVec2 a, ImVec2 b) {
    if (ImGui::IsDragDropActive()) return false;
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.ActiveId && g.ActiveIdWindow != ImGui::GetCurrentWindowRead() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) return false;
    return ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseHoveringRect(a, b);
}

static bool text_clip(ImDrawList* dl, ImFont* f, f32 size, ImVec2 at, ImU32 col, const char* s, f32 max_x) {
    const f32 w = text_width(f, size, s, nullptr);
    if (at.x + w <= max_x) {
        dl->AddText(f, size, at, col, s);
        return false;
    }
    const f32 ell = text_width(f, size, "\xE2\x80\xA6", nullptr);
    if (at.x + ell >= max_x) return true;
    ImFontBaked* bk = f->GetFontBaked(size);
    const char* p = s;
    const char* end = s + strlen(s);
    f32 acc = 0.0f;
    while (p < end) {
        unsigned c;
        int k = ImTextCharFromUtf8(&c, p, end);
        if (k < 1) k = 1;
        const f32 adv = bk->GetCharAdvance((ImWchar)c);
        if (at.x + acc + adv > max_x - ell) break;
        acc += adv;
        p += k;
    }
    dl->AddText(f, size, at, col, s, p);
    dl->AddText(f, size, ImVec2(at.x + acc, at.y), col, "\xE2\x80\xA6");
    return true;
}

static const char* file_icon(const char* name, bool is_dir, bool expanded) {
    if (is_dir) return expanded ? ICON_FOLDER_OPEN : ICON_FOLDER;
    if (link_is_image(name)) return ICON_IMAGE;
    if (editor_is_markdown(name)) return ICON_DOCUMENT;
    if (editor_lang_for_path(name) != HL_NONE) return ICON_CODE;
    return ICON_DOCUMENT;
}

// ---- expand state ------------------------------------------------------------------------------------------

static i32 find_expanded(const char* path) {
    for (u32 i = 0; i < s_expanded.count;) {
        const char* e = s_expanded.data + i;
        if (paths_same(e, path)) return (i32)i;
        i += (u32)strlen(e) + 1;
    }
    return -1;
}

static bool is_expanded_path(const char* path) { return find_expanded(path) >= 0; }

static void set_expanded_path(const char* path, bool open) {
    const i32 at = find_expanded(path);
    if (open && at < 0) vec_append(&s_expanded, path, (u32)strlen(path) + 1);
    else if (!open && at >= 0) {
        const u32 n = (u32)strlen(s_expanded.data + at) + 1;
        memmove(s_expanded.data + at, s_expanded.data + at + n, s_expanded.count - (u32)at - n);
        s_expanded.count -= n;
    }
}

// ---- directory loading -------------------------------------------------------------------------------------

static bool load_dir_children(u32 dir_idx);

static bool read_dir_entries(const char* dir_path, const char* dir_rel, u32 parent, u8 root_idx, u32 depth,
                             u32* out_first, u32* out_count) {
    *out_first = FT_NONE;
    *out_count = 0;
    wchar_t wpat[FILES_WCAP];
    if (!fs_wide(dir_path, wpat, FILES_WCAP)) return false;
    const size_t wlen = wcslen(wpat);
    if (wlen + 3 >= FILES_WCAP) return false;
    if (wlen && wpat[wlen - 1] != L'\\') wcscpy_s(wpat + wlen, FILES_WCAP - wlen, L"\\*");
    else wcscpy_s(wpat + wlen, FILES_WCAP - wlen, L"*");

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(wpat, FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return false;

    const u32 first = s_tree.nodes.count;
    u32 count = 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        char name[512];
        if (!utf8_from_wide(name, sizeof(name), fd.cFileName)) continue;
        char full[PATH_CAP], rel[PATH_CAP];
        if (!path_join(full, sizeof(full), dir_path, name) || !join_rel(dir_rel, name, rel, sizeof(rel))) continue;
        const bool is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const bool is_link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        const u64 size = ((u64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        const u64 mtime = ((u64)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        if (ft_add_node(&s_tree, parent, root_idx, depth, name, full, rel, is_dir, is_link, size, mtime) == FT_NONE) break;
        ++count;
    } while (count < FILES_DIR_MAX && FindNextFileW(h, &fd));
    FindClose(h);

    ft_sort_range(&s_tree, first, count);
    *out_first = count ? first : FT_NONE;
    *out_count = count;
    return true;
}

static void expand_saved_children(u32 first, u32 count) {
    if (first == FT_NONE) return;
    for (u32 i = 0; i < count; ++i) {
        const u32 ci = first + i;
        if (!s_tree.nodes.data[ci].is_dir) continue;
        char cpath[PATH_CAP];
        str_copy(cpath, sizeof(cpath), ft_str(&s_tree, s_tree.nodes.data[ci].path_off));
        if (is_expanded_path(cpath)) {
            s_tree.nodes.data[ci].expanded = true;
            load_dir_children(ci);
        }
    }
}

static bool load_dir_children(u32 dir_idx) {
    if (dir_idx >= s_tree.nodes.count) return false;
    if (s_tree.nodes.data[dir_idx].loaded) return true;
    if (s_tree.nodes.data[dir_idx].depth >= FILES_TREE_DEPTH_MAX) {
        s_tree.nodes.data[dir_idx].loaded = true;
        return true;
    }
    char dir_path[PATH_CAP], dir_rel[PATH_CAP];
    str_copy(dir_path, sizeof(dir_path), ft_str(&s_tree, s_tree.nodes.data[dir_idx].path_off));
    str_copy(dir_rel, sizeof(dir_rel), ft_str(&s_tree, s_tree.nodes.data[dir_idx].rel_off));
    const u32 child_depth = s_tree.nodes.data[dir_idx].depth + 1;
    const u8 root_idx = s_tree.nodes.data[dir_idx].root_idx;

    u32 first = FT_NONE, count = 0;
    const bool ok = read_dir_entries(dir_path, dir_rel, dir_idx, root_idx, child_depth, &first, &count);
    s_tree.nodes.data[dir_idx].first_child = first;
    s_tree.nodes.data[dir_idx].child_count = count;
    s_tree.nodes.data[dir_idx].loaded = true;
    if (ok) expand_saved_children(first, count);
    return ok;
}

static void load_single_root_contents(const char* root_path, u8 root_idx) {
    u32 first = FT_NONE, count = 0;
    if (!read_dir_entries(root_path, ".", FT_NONE, root_idx, 0, &first, &count)) return;
    for (u32 i = 0; i < count; ++i) vec_push(&s_tree.roots, first + i);
    expand_saved_children(first, count);
}

static void rebuild_tree() {
    ft_clear(&s_tree);
    if (s_root_count == 1) {
        load_single_root_contents(s_roots[0], 0);
    } else {
        for (u32 r = 0; r < s_root_count; ++r) {
            const char* name = base_name(s_roots[r]);
            const u32 idx = ft_add_node(&s_tree, FT_NONE, (u8)r, 0, name, s_roots[r], ".", true, false, 0, 0);
            if (idx == FT_NONE) break;
            vec_push(&s_tree.roots, idx);
            const bool exp = r == 0 || is_expanded_path(s_roots[r]);
            if (exp) {
                set_expanded_path(s_roots[r], true);
                s_tree.nodes.data[idx].expanded = true;
                load_dir_children(idx);
            }
        }
    }
    ft_rebuild_visible(&s_tree);
    s_search_loaded = false;
    s_hits_query_hash = ~0ull;
}

static void toggle_dir(u32 idx) {
    if (idx >= s_tree.nodes.count || !s_tree.nodes.data[idx].is_dir) return;
    const bool next = !s_tree.nodes.data[idx].expanded;
    s_tree.nodes.data[idx].expanded = next;
    char path[PATH_CAP];
    str_copy(path, sizeof(path), ft_str(&s_tree, s_tree.nodes.data[idx].path_off));
    set_expanded_path(path, next);
    if (next && !s_tree.nodes.data[idx].loaded) load_dir_children(idx);
    ft_rebuild_visible(&s_tree);
}

static void collapse_all() {
    s_expanded.count = 0;
    for (u32 i = 0; i < s_tree.nodes.count; ++i) s_tree.nodes.data[i].expanded = false;
    ft_rebuild_visible(&s_tree);
}

// ---- search walk -------------------------------------------------------------------------------------------

static u32 search_add_str(const char* s) {
    if (!s) s = "";
    const u32 len = (u32)strlen(s);
    const u32 off = s_search_pool.count;
    if (!vec_append(&s_search_pool, s, len + 1)) return 0;
    return off;
}

static WalkAction search_visit(void* user, const WalkEntry* e) {
    const u8 root_idx = *(const u8*)user;
    if (e->is_dir && ft_search_skip_dir(e->name)) return WALK_SKIP_DIR;
    if (s_search.count >= FILES_SEARCH_MAX) return WALK_STOP;
    char full[PATH_CAP], rel_win[PATH_CAP];
    str_copy(rel_win, sizeof(rel_win), e->rel);
    for (char* c = rel_win; *c; ++c)
        if (*c == '/') *c = '\\';
    if (!path_join(full, sizeof(full), s_roots[root_idx], rel_win)) return WALK_CONTINUE;
    SearchEntry* se = vec_push(&s_search);
    if (!se) return WALK_STOP;
    se->name_off = search_add_str(e->name);
    se->path_off = search_add_str(full);
    se->rel_off = search_add_str(e->rel);
    se->size = e->size;
    se->root_idx = root_idx;
    se->is_dir = e->is_dir;
    se->is_link = e->is_link;
    return WALK_CONTINUE;
}

static void ensure_search_cache() {
    if (s_search_loaded) return;
    s_search.count = 0;
    s_search_pool.count = 0;
    for (u8 r = 0; r < s_root_count && s_search.count < FILES_SEARCH_MAX; ++r)
        fs_walk(s_roots[r], FILES_SEARCH_DEPTH, search_visit, &r);
    s_search_loaded = true;
    s_hits_query_hash = ~0ull;
}

static int cmp_hits(const void* pa, const void* pb) {
    const SearchHit* a = (const SearchHit*)pa;
    const SearchHit* b = (const SearchHit*)pb;
    if (a->score != b->score) return a->score > b->score ? -1 : 1;
    const char* ra = s_search_pool.data + s_search.data[a->entry].rel_off;
    const char* rb = s_search_pool.data + s_search.data[b->entry].rel_off;
    return _stricmp(ra, rb);
}

static void rebuild_hits() {
    const u64 h = fnv1a64_str(s_query);
    if (h == s_hits_query_hash) return;
    s_hits_query_hash = h;
    s_hits.count = 0;
    for (u32 i = 0; i < s_search.count; ++i) {
        const SearchEntry* e = &s_search.data[i];
        const char* rel = s_search_pool.data + e->rel_off;
        const char* name = s_search_pool.data + e->name_off;
        const i32 sc = ft_score_match(rel, name, s_query);
        if (sc < 0) continue;
        SearchHit* hit = vec_push(&s_hits);
        if (!hit) break;
        hit->entry = i;
        hit->score = sc;
    }
    if (s_hits.count > 1) qsort(s_hits.data, s_hits.count, sizeof(SearchHit), cmp_hits);
    if (s_hits.count > FILES_HITS_MAX) s_hits.count = FILES_HITS_MAX;
}

// Expands all ancestor folders along `full_path` in the tree and selects it.
static void reveal_in_tree(const char* full_path, u8 root_idx) {
    if (root_idx >= s_root_count) return;
    const char* root = s_roots[root_idx];
    const u32 rl = (u32)strlen(root);
    if (_strnicmp(full_path, root, rl)) return;
    const char* p = full_path + rl;
    if (*p == '\\' || *p == '/') ++p;
    char cur[PATH_CAP];
    str_copy(cur, sizeof(cur), root);
    if (s_root_count > 1) set_expanded_path(cur, true);
    while (*p) {
        const char* sep = p;
        while (*sep && *sep != '\\' && *sep != '/') ++sep;
        if (!*sep) break;      // last component (don't force-expand the target itself unless dir)
        char seg[512];
        const u32 sl = (u32)(sep - p);
        if (sl >= sizeof(seg)) break;
        memcpy(seg, p, sl);
        seg[sl] = 0;
        if (!path_join(cur, sizeof(cur), cur, seg)) break;
        set_expanded_path(cur, true);
        p = sep + 1;
    }
    select_path(full_path, true);
    s_query[0] = 0;
    rebuild_tree();
    s_scroll_to_sel = true;
}

// ---- actions -----------------------------------------------------------------------------------------------

static void open_file_entry(const char* path) {
    if (!path || !path[0]) return;
    if (link_is_image(path) && ui_open_image(path)) return;
    ui_open_file(path);
}

static void open_item(const char* path, bool is_dir, u8 root_idx, bool from_search) {
    if (is_dir) {
        if (from_search) reveal_in_tree(path, root_idx);
        return;
    }
    open_file_entry(path);
}

static void reveal_in_explorer(const char* path, bool is_dir) {
    if (is_dir) {
        ui_open_folder(path);
        return;
    }
    char err[PATH_CAP + 64];
    if (!path_abs_safe(path) || !shell_select_in_folder(path, err, sizeof(err)))
        sessui_flash("Couldn't show the file in Explorer.", true);
}

// ---- root tracking -----------------------------------------------------------------------------------------

static u64 compute_roots_sig(const char roots[][PATH_CAP], u32 count, const char* title, bool is_chat, bool chat_no_dir) {
    u64 h = FNV1A64_BASIS;
    h = fnv1a64_seed(&count, sizeof(count), h);
    h = fnv1a64_seed(&is_chat, sizeof(is_chat), h);
    h = fnv1a64_seed(&chat_no_dir, sizeof(chat_no_dir), h);
    if (title) h = fnv1a64_str(title, h);
    for (u32 i = 0; i < count; ++i) h = fnv1a64_str(roots[i], h, true);
    return h;
}

static const Project* fallback_project() {
    if (!g_projects.rows.count) return nullptr;
    if (s_pick_project[0]) {
        if (const Project* p = projects_find(&g_projects, s_pick_project)) return p;
    }
    const Project* best = &g_projects.rows.data[0];
    for (u32 i = 1; i < g_projects.rows.count; ++i) {
        const Project* p = &g_projects.rows.data[i];
        if (p->last_used_ms > best->last_used_ms) best = p;
    }
    str_copy(s_pick_project, sizeof(s_pick_project), best->id);
    return best;
}

static void refresh_if_needed(bool force) {
    char next_roots[PROJECT_ROOTS_MAX][PATH_CAP] = {};
    u32 next_count = 0;
    char next_title[160] = "";
    bool next_is_chat = false;
    bool next_chat_no_dir = false;

    AgentSession* s = state_active_session();
    if (s) {
        const OpenSession& o = g_sessions.open[g_sessions.active];
        if (chats_is(o.project)) {
            next_is_chat = true;
            str_copy(next_title, sizeof(next_title), "Chat files");
            char dir[PATH_CAP];
            if (chats_scratch_dir(o.id, false, dir, sizeof(dir)) && path_is_dir(dir)) {
                str_copy(next_roots[next_count++], PATH_CAP, dir);
            } else {
                next_chat_no_dir = true;
            }
        } else if (const Project* p = projects_find(&g_projects, o.project)) {
            str_copy(next_title, sizeof(next_title), p->name[0] ? p->name : (p->root_count ? base_name(p->roots[0]) : p->id));
            for (u32 i = 0; i < p->root_count && next_count < PROJECT_ROOTS_MAX; ++i) {
                if (path_is_dir(p->roots[i])) str_copy(next_roots[next_count++], PATH_CAP, p->roots[i]);
            }
        }
    } else if (const Project* p = fallback_project()) {
        str_copy(next_title, sizeof(next_title), p->name[0] ? p->name : (p->root_count ? base_name(p->roots[0]) : p->id));
        for (u32 i = 0; i < p->root_count && next_count < PROJECT_ROOTS_MAX; ++i) {
            if (path_is_dir(p->roots[i])) str_copy(next_roots[next_count++], PATH_CAP, p->roots[i]);
        }
    }

    const u64 sig = compute_roots_sig(next_roots, next_count, next_title, next_is_chat, next_chat_no_dir);
    u32 msgs = ~0u;
    u8 state = 0xFF;
    if (s) {
        sess_lock_read(s);
        const Transcript* t = sess_transcript(s);
        msgs = t ? t->msgs.count : 0;
        const SessStatus* st = sess_status(s);
        state = st ? st->state : (u8)SS_IDLE;
        sess_unlock_read(s);
    }

    const bool changed = force || sig != s_roots_sig || s != s_session || msgs != s_seen_msgs || state != s_seen_state;
    if (!changed) return;

    if (sig != s_roots_sig) {
        s_expanded.count = 0;
        select_path("", false);
        s_query[0] = 0;
    }
    s_roots_sig = sig;
    s_root_count = next_count;
    for (u32 i = 0; i < next_count; ++i) str_copy(s_roots[i], PATH_CAP, next_roots[i]);
    str_copy(s_root_title, sizeof(s_root_title), next_title);
    s_root_is_chat = next_is_chat;
    s_chat_no_dir = next_chat_no_dir;
    s_session = s;
    s_seen_msgs = msgs;
    s_seen_state = state;
    rebuild_tree();
}

// ---- row rendering -----------------------------------------------------------------------------------------

static i32 selected_visible_index() {
    if (!s_selected[0]) return -1;
    for (u32 i = 0; i < s_tree.visible.count; ++i) {
        const u32 ni = s_tree.visible.data[i];
        if (paths_same(ft_str(&s_tree, s_tree.nodes.data[ni].path_off), s_selected)) return (i32)i;
    }
    return -1;
}

static void queue_menu(const char* path, const char* rel, bool is_dir, u8 root_idx) {
    str_copy(s_menu_path, sizeof(s_menu_path), path);
    str_copy(s_menu_rel, sizeof(s_menu_rel), rel);
    s_menu_is_dir = is_dir;
    s_menu_root_idx = root_idx;
    s_open_menu = true;
}

static void draw_row(const char* id_str, const char* name, const char* sub_rel, const char* path, const char* rel,
                     u32 depth, u64 size, u8 root_idx, bool is_dir, bool expanded, bool is_link, bool from_search,
                     bool* out_toggle_dir, bool* out_open) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 h = px(ImGui::GetFrameHeight());
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    const bool sel = s_selected[0] && paths_same(s_selected, path);

    ImGui::PushID(id_str);
    ImGui::SetNextItemAllowOverlap();
    const bool clicked = ImGui::InvisibleButton("##row", ImVec2(w, h));
    const bool dbl = ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        select_path(path, is_dir);
        queue_menu(path, rel, is_dir, root_idx);
    }
    const bool hov = row_hovered(a, ImVec2(a.x + w, a.y + h));
    if (hov && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
        if (ui_begin_item_tooltip()) {
            ImGui::TextUnformatted(path);
            if (!is_dir) {
                char sz[32];
                ft_format_size(size, sz, sizeof(sz));
                ImGui::TextDisabled("%s", sz);
            } else if (is_link) {
                ImGui::TextDisabled("Symbolic link / junction");
            }
            ui_end_tooltip();
        }
    }

    if (sel) dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), col32(g_pal.primary_container), px(fs * 0.2f));
    else if (hov) ui_hot_rect(dl, a, ImVec2(a.x + w, a.y + h));

    const bool dim_entry = ft_is_dim_entry(name);
    const f32 indent = (f32)depth * px(fs * 0.9f);
    const f32 cy = a.y + h * 0.5f;
    f32 x = a.x + px(fs * 0.35f) + indent;

    if (!from_search) {
        if (is_dir) {
            const ImU32 chev_col = col32(sel ? g_pal.on_primary_container : g_pal.on_surface_variant);
            ui_icon(dl, ImVec2(x + px(fs * 0.35f), cy), expanded ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT, px(fs * 0.60f), chev_col);
        }
        x += px(fs * 0.95f);
    }

    const ImU32 icon_col = is_dir ? col32(g_pal.primary, dim_entry ? 0.65f : 0.9f)
                                  : col32(sel ? g_pal.on_primary_container : g_pal.on_surface_variant, dim_entry ? 0.65f : 1.0f);
    ui_icon(dl, ImVec2(x + px(fs * 0.5f), cy), file_icon(name, is_dir, expanded), fs, icon_col);
    x += px(fs * 1.25f);

    // Trailing area: hover buttons or file size.
    const f32 bs = px(h * 0.82f);
    const f32 btn_pad = px((h - bs) * 0.5f);
    const bool has_sess = state_active_session() != nullptr;
    f32 right = a.x + w - px(fs * 0.4f);

    if (hov) {
        if (is_dir) {
            ImGui::SetCursorScreenPos(ImVec2(a.x + w - bs - btn_pad, a.y + btn_pad));
            if (ui_icon_button("##exp", ICON_FOLDER_OPEN, "Open in Explorer", bs)) ui_open_folder(path);
            right = a.x + w - bs - btn_pad * 2.0f;
        } else {
            ImGui::SetCursorScreenPos(ImVec2(a.x + w - bs - btn_pad, a.y + btn_pad));
            if (ui_icon_button("##open", ICON_OPEN_NEW, "Open", bs)) *out_open = true;
            ImGui::SetCursorScreenPos(ImVec2(a.x + w - bs * 2.0f - btn_pad * 2.0f, a.y + btn_pad));
            if (ui_icon_button("##att", ICON_ATTACH, has_sess ? "Attach to chat" : "Open a session to attach files", bs, false, has_sess))
                chat_attach_path(path);
            right = a.x + w - bs * 2.0f - btn_pad * 3.0f;
        }
    } else if (!is_dir) {
        char sz[32];
        ft_format_size(size, sz, sizeof(sz));
        const f32 sf = px(fs * 0.82f);
        const f32 sw = text_width(g_fonts.regular, sf, sz, nullptr);
        if (right - sw > x + px(fs * 4.0f)) {
            dl->AddText(g_fonts.regular, sf, ImVec2(right - sw, a.y + px((h - sf) * 0.5f)),
                        col32(sel ? g_pal.on_primary_container : g_pal.on_surface_variant, 0.8f), sz);
            right -= sw + px(fs * 0.5f);
        }
    }

    const f32 ty = a.y + px((h - fs) * 0.5f);
    const ImU32 name_col = col32(sel ? g_pal.on_primary_container : g_pal.on_surface, dim_entry ? 0.72f : 1.0f);
    if (from_search && sub_rel && sub_rel[0]) {
        const f32 nw = text_width(g_fonts.regular, fs, name, nullptr);
        dl->PushClipRect(ImVec2(x, a.y), ImVec2(right, a.y + h), true);
        dl->AddText(g_fonts.regular, fs, ImVec2(x, ty), name_col, name);
        const f32 sf = px(fs * 0.84f);
        if (x + nw + px(fs * 0.6f) < right) {
            dl->AddText(g_fonts.regular, sf, ImVec2(x + nw + px(fs * 0.5f), a.y + px((h - sf) * 0.5f)),
                        col32(sel ? g_pal.on_primary_container : g_pal.on_surface_variant, 0.85f), sub_rel);
        }
        dl->PopClipRect();
    } else {
        text_clip(dl, g_fonts.regular, fs, ImVec2(x, ty), name_col, name, right);
    }

    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(w, h));
    ImGui::PopID();

    if (dbl) {
        select_path(path, is_dir);
        if (is_dir && !from_search) *out_toggle_dir = true;
        else *out_open = true;
    } else if (clicked) {
        select_path(path, is_dir);
        if (is_dir && !from_search) *out_toggle_dir = true;
    }
}

// ---- keyboard navigation -----------------------------------------------------------------------------------

static void handle_tree_keys() {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) || ImGui::GetIO().WantTextInput) return;
    if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) {
        refresh_if_needed(true);
        return;
    }
    if (!s_tree.visible.count) return;
    i32 idx = selected_visible_index();
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
        idx = idx < 0 ? 0 : (idx + 1 < (i32)s_tree.visible.count ? idx + 1 : idx);
        const FileTreeNode& sel_n = s_tree.nodes.data[s_tree.visible.data[idx]];
        select_path(ft_str(&s_tree, sel_n.path_off), sel_n.is_dir);
        s_scroll_to_sel = true;
    } else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
        idx = idx <= 0 ? 0 : idx - 1;
        const FileTreeNode& sel_n = s_tree.nodes.data[s_tree.visible.data[idx]];
        select_path(ft_str(&s_tree, sel_n.path_off), sel_n.is_dir);
        s_scroll_to_sel = true;
    } else if (idx >= 0) {
        const u32 ni = s_tree.visible.data[idx];
        const FileTreeNode& n = s_tree.nodes.data[ni];
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            if (n.is_dir && !n.expanded) toggle_dir(ni);
            else if (n.is_dir && n.expanded && n.child_count > 0) {
                const FileTreeNode& ch = s_tree.nodes.data[n.first_child];
                select_path(ft_str(&s_tree, ch.path_off), ch.is_dir);
                s_scroll_to_sel = true;
            }
        } else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            if (n.is_dir && n.expanded) toggle_dir(ni);
            else if (n.parent != FT_NONE) {
                const FileTreeNode& par = s_tree.nodes.data[n.parent];
                select_path(ft_str(&s_tree, par.path_off), par.is_dir);
                s_scroll_to_sel = true;
            }
        } else if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
            if (n.is_dir) toggle_dir(ni);
            else open_file_entry(ft_str(&s_tree, n.path_off));
        }
    }
}

// Dev: with ADE_DEMO_FILES the panel is brought to front for screenshots.
APP_HOOK(files_demo_focus, HOOK_FRAME) {
    static u32 s_frames;
    if (++s_frames == 3 && demo_env("ADE_DEMO_FILES")) panel_focus("Files");
}

// ---- panel -------------------------------------------------------------------------------------------------

PANEL(draw_files_panel, "Files", DOCK_RIGHT) {
    refresh_if_needed(false);
    const f32 fs = ImGui::GetFontSize();
    const f32 fh = ImGui::GetFrameHeight();
    const ImGuiStyle& st = ImGui::GetStyle();

    // Header: active project / chat root name + Collapse all, Refresh, Open in Explorer buttons.
    const bool has_session = state_active_session() != nullptr;
    const f32 btn_sz = fh;
    const f32 btns_w = btn_sz * 3.0f + st.ItemSpacing.x * 2.0f;
    const f32 avail_w = ImGui::GetContentRegionAvail().x;

    if (!has_session && g_projects.rows.count > 1) {
        ImGui::SetNextItemWidth(avail_w - btns_w - st.ItemSpacing.x);
        if (ui_combo_begin("##files_prj", s_root_title[0] ? s_root_title : "Project")) {
            for (u32 i = 0; i < g_projects.rows.count; ++i) {
                const Project* p = &g_projects.rows.data[i];
                const char* label = p->name[0] ? p->name : (p->root_count ? base_name(p->roots[0]) : p->id);
                const bool sel = !strcmp(p->id, s_pick_project);
                ImGui::PushID(p->id);
                if (ui_selectable(label, sel)) {
                    str_copy(s_pick_project, sizeof(s_pick_project), p->id);
                    refresh_if_needed(true);
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    } else {
        const char* title = s_root_title[0] ? s_root_title : "Files";
        const ImVec2 tp = ImGui::GetCursorScreenPos();
        const f32 tw = avail_w - btns_w - st.ItemSpacing.x;
        ImGui::Dummy(ImVec2(tw > 0 ? tw : 1.0f, fh));
        if (s_root_count && ui_begin_item_tooltip()) {
            for (u32 i = 0; i < s_root_count; ++i) ImGui::TextUnformatted(s_roots[i]);
            ui_end_tooltip();
        }
        text_clip(ImGui::GetWindowDrawList(), g_fonts.bold, fs, ImVec2(tp.x + px(fs * 0.2f), tp.y + px((fh - fs) * 0.5f)),
                  col32(g_pal.on_surface), title, tp.x + tw);
    }

    ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - btns_w);
    if (ui_icon_button("##collapse", ICON_CHEVRON_UP, "Collapse all", btn_sz, false, s_root_count > 0 && s_query[0] == 0))
        collapse_all();
    ImGui::SameLine();
    if (ui_icon_button("##refresh", ICON_REFRESH, "Refresh (F5)", btn_sz, false, s_root_count > 0))
        refresh_if_needed(true);
    ImGui::SameLine();
    if (ui_icon_button("##explore_root", ICON_FOLDER_OPEN, "Open folder in Explorer", btn_sz, false, s_root_count > 0))
        ui_open_folder(s_roots[0]);

    if (!s_root_count) {
        ImGui::Dummy(ImVec2(0, px(fs * 0.4f)));
        if (s_root_is_chat && s_chat_no_dir)
            ui_hint("This chat has no scratch folder yet.\nFiles created during the chat appear here.");
        else
            ui_hint("Open a session or add a project folder to browse files.");
        return;
    }

    // Search field.
    const ImVec2 pad = st.FramePadding;
    const f32 icon_w = px(fs * 1.6f);
    const bool has_query = s_query[0] != 0;
    const f32 clear_w = has_query ? fh + st.ItemSpacing.x : 0.0f;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - clear_w);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pad.x + icon_w, pad.y));
    ImGui::InputTextWithHint("##files_search", "Search files", s_query, sizeof(s_query));
    ImGui::PopStyleVar();
    const ImVec2 smin = ImGui::GetItemRectMin(), smax = ImGui::GetItemRectMax();
    ui_icon(ImGui::GetWindowDrawList(), ImVec2(smin.x + pad.x + fs * 0.5f, (smin.y + smax.y) * 0.5f), ICON_SEARCH, fs,
            ImGui::GetColorU32(ImGuiCol_TextDisabled));
    if (has_query) {
        ImGui::SameLine();
        if (ui_icon_button("##clear_search", ICON_CLOSE, "Clear search", fh)) s_query[0] = 0;
    }
    ImGui::Dummy(ImVec2(0, px(fs * 0.2f)));

    // Selected footer height reservation.
    const bool has_sel = s_selected[0] != 0;
    const f32 foot_h = has_sel ? fh + st.ItemSpacing.y * 2.0f + 2.0f : 0.0f;

    // Tree or search results list.
    const f32 list_h = ImGui::GetContentRegionAvail().y - foot_h;
    if (ImGui::BeginChild("##files_tree", ImVec2(0, list_h > 40.0f ? list_h : 40.0f), ImGuiChildFlags_None)) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(st.ItemSpacing.x, 0.0f));
        const f32 row_h = px(fh);
        if (s_query[0]) {
            ensure_search_cache();
            rebuild_hits();
            if (!s_hits.count) {
                ImGui::Dummy(ImVec2(0, px(fs * 0.3f)));
                ImGui::TextDisabled("No files match \xE2\x80\x9C%s\xE2\x80\x9D", s_query);
            } else {
                ImGuiListClipper clip;
                clip.Begin((int)s_hits.count, row_h);
                bool do_open = false;
                char open_path[PATH_CAP] = "";
                bool open_dir = false;
                u8 open_root = 0;
                while (clip.Step()) {
                    for (int row = clip.DisplayStart; row < clip.DisplayEnd; ++row) {
                        const SearchEntry& e = s_search.data[s_hits.data[row].entry];
                        const char* name = s_search_pool.data + e.name_off;
                        const char* path = s_search_pool.data + e.path_off;
                        const char* rel = s_search_pool.data + e.rel_off;
                        char sub[PATH_CAP] = "";
                        const char* slash = strrchr(rel, '/');
                        if (slash && slash > rel) str_copy_n(sub, sizeof(sub), rel, (u32)(slash - rel));
                        char id_buf[32];
                        snprintf(id_buf, sizeof(id_buf), "s%d", row);
                        bool dummy_tog = false, clicked_open = false;
                        draw_row(id_buf, name, sub, path, rel, 0, e.size, e.root_idx, e.is_dir, false, e.is_link, true,
                                 &dummy_tog, &clicked_open);
                        if (clicked_open) {
                            do_open = true;
                            str_copy(open_path, sizeof(open_path), path);
                            open_dir = e.is_dir;
                            open_root = e.root_idx;
                        }
                    }
                }
                if (do_open) open_item(open_path, open_dir, open_root, true);
            }
        } else {
            handle_tree_keys();
            if (s_scroll_to_sel) {
                const i32 si = selected_visible_index();
                if (si >= 0) ImGui::SetScrollY((f32)si * row_h);
                s_scroll_to_sel = false;
            }
            if (!s_tree.visible.count) {
                ImGui::Dummy(ImVec2(0, px(fs * 0.3f)));
                ImGui::TextDisabled("Empty folder");
            } else {
                ImGuiListClipper clip;
                clip.Begin((int)s_tree.visible.count, row_h);
                i32 toggle_idx = -1;
                char open_path[PATH_CAP] = "";
                bool do_open = false;
                while (clip.Step()) {
                    for (int row = clip.DisplayStart; row < clip.DisplayEnd; ++row) {
                        const u32 ni = s_tree.visible.data[row];
                        const FileTreeNode& n = s_tree.nodes.data[ni];
                        const char* name = ft_str(&s_tree, n.name_off);
                        const char* path = ft_str(&s_tree, n.path_off);
                        const char* rel = ft_str(&s_tree, n.rel_off);
                        char id_buf[32];
                        snprintf(id_buf, sizeof(id_buf), "t%u", ni);
                        bool want_tog = false, want_open = false;
                        draw_row(id_buf, name, nullptr, path, rel, n.depth, n.size, n.root_idx, n.is_dir, n.expanded,
                                 n.is_link, false, &want_tog, &want_open);
                        if (want_tog) toggle_idx = (i32)ni;
                        if (want_open) {
                            do_open = true;
                            str_copy(open_path, sizeof(open_path), path);
                        }
                    }
                }
                if (toggle_idx >= 0) toggle_dir((u32)toggle_idx);
                if (do_open) open_file_entry(open_path);
            }
        }
        ImGui::PopStyleVar();
        if (s_open_menu) {
            ImGui::OpenPopup("##files_menu");
            s_open_menu = false;
        }
        if (ImGui::BeginPopup("##files_menu")) {
            if (s_menu_is_dir) {
                if (s_query[0]) {
                    if (ImGui::MenuItem("Reveal in tree")) reveal_in_tree(s_menu_path, s_menu_root_idx);
                }
                if (ImGui::MenuItem("Open in Explorer")) ui_open_folder(s_menu_path);
                if (ImGui::MenuItem("Open in Terminal")) terminal_open_shell(s_menu_path);
            } else {
                if (ImGui::MenuItem("Open")) open_file_entry(s_menu_path);
                if (ImGui::MenuItem("Open externally")) ui_open_file_external(s_menu_path);
                if (ImGui::MenuItem("Reveal in Explorer")) reveal_in_explorer(s_menu_path, false);
                if (ImGui::MenuItem("Attach to chat", nullptr, false, state_active_session() != nullptr))
                    chat_attach_path(s_menu_path);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Copy path")) copy_to_clipboard(s_menu_path);
            if (ImGui::MenuItem("Copy relative path", nullptr, false, s_menu_rel[0] && strcmp(s_menu_rel, ".")))
                copy_to_clipboard(s_menu_rel);
            ImGui::EndPopup();
        }
    }
    ImGui::EndChild();

    // Footer for selected item.
    if (has_sel) {
        ImGui::Separator();
        const bool sel_dir = s_selected_is_dir;
        const char* btn_label = sel_dir ? "Explore" : "Open";
        const f32 bw = ImGui::CalcTextSize(btn_label).x + st.FramePadding.x * 2.0f;
        const f32 cw = ImGui::GetContentRegionAvail().x;
        const ImVec2 fp = ImGui::GetCursorScreenPos();
        const f32 tx_max = fp.x + cw - bw - st.ItemSpacing.x;
        const char* shown_name = base_name(s_selected);
        for (u32 r = 0; r < s_root_count; ++r) {
            const u32 rl = (u32)strlen(s_roots[r]);
            if (!_strnicmp(s_selected, s_roots[r], rl) && (s_selected[rl] == '\\' || s_selected[rl] == '/')) {
                shown_name = s_selected + rl + 1;
                break;
            }
        }
        ImGui::Dummy(ImVec2(cw - bw - st.ItemSpacing.x > 0 ? cw - bw - st.ItemSpacing.x : 1.0f, fh));
        ui_item_tooltip("%s", s_selected);
        text_clip(ImGui::GetWindowDrawList(), g_fonts.regular, px(fs * 0.88f),
                  ImVec2(fp.x + px(fs * 0.2f), fp.y + px((fh - fs * 0.88f) * 0.5f)), col32(g_pal.on_surface_variant),
                  shown_name, tx_max);
        ImGui::SameLine();
        if (ImGui::Button(btn_label)) {
            if (sel_dir) ui_open_folder(s_selected);
            else open_file_entry(s_selected);
        }
    }
}
