#pragma once
// Custom ImGui VS Code-style code/text/markdown editor view (app/editor_view.cpp).
// Draws one EditorTab: toolbar, Find/Replace overlay, Go-to-Line popup, Raw (CodeCanvas) / Preview / Split panes, status bar.
#include "ce/code_canvas.h"
#include "ce/editor_files.h"
#include "ce/highlight.h"
#include "ce/text_edit.h"
#include "ce/vim_mode.h"
#include "text/md_sync.h"

struct EditorTab {
    char path[PATH_CAP];
    char title[256];
    u8 hl_lang;                 // HlLang
    bool is_markdown;
    u8 md_mode;                 // EditorMdMode (Raw / Preview / Split)
    bool word_wrap;
    f32 split_ratio;            // 0.2 .. 0.8 (default 0.5)

    TextBuf buf;
    VimState vim;
    TextSearch search;
    CodeCanvas canvas;

    // External disk change tracking
    u64 disk_mtime;
    u64 disk_size;
    bool disk_conflict;         // file changed on disk while tab has unsaved edits

    // Markdown preview scroll & split-sync state
    f32 preview_scroll_y;
    f32 last_preview_max_y;
    Vec<MdSyncAnchor> md_anchors;
    Vec<MdSyncPoint> sync_pts;
    f32 last_prev_doc_h;
    f32 last_prev_total_h;
    bool sync_need_init;
    bool prev_scroll_valid;
    bool scroll_to_cursor;
    bool focus_editor;
    bool dragging_split;

    // Find / replace overlay
    bool find_open;
    bool replace_open;
    bool find_focus;
    char find_buf[256];
    char replace_buf[256];
    bool find_case;
    bool find_word;

    // Go to line popup
    bool goto_open;
    bool goto_focus;
    char goto_buf[32];

    // Transient status toast & markdown cache
    char toast[128];
    f64 toast_until;
    u64 md_cache_key;
};

struct EditorViewActions {
    bool save;
    bool reload;
    bool close_tab;
    bool force_close_tab;
    bool next_tab;
    bool prev_tab;
    bool open_external;
    bool show_in_explorer;
    bool vim_toggled;
    bool md_mode_changed;
    bool wrap_toggled;
};

void editor_tab_init(EditorTab* t);
void editor_tab_free(EditorTab* t);
void editor_tab_set_toast(EditorTab* t, const char* msg, f64 duration_s = 2.5);
void editor_tab_goto_line(EditorTab* t, u32 one_based_line);

// Draws toolbar, optional disk-conflict banner, editor/preview pane(s), overlays, and status bar inside the
// current ImGui window's remaining content region.
void editor_view_draw(EditorTab* t, bool vim_enabled, EditorViewActions* out);
