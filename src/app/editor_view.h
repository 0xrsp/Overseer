#pragma once
// Custom ImGui VS Code-style code/text/markdown editor view (app/editor_view.cpp).
// Draws one EditorTab: toolbar, Find/Replace overlay, Go-to-Line popup, Raw / Preview / Split panes, status bar.
#include "text/editor_files.h"
#include "text/highlight.h"
#include "text/md_sync.h"
#include "text/text_edit.h"
#include "text/vim_mode.h"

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

    // Cached syntax highlighting for buf
    Vec<HlSpan> hl_spans;
    Vec<u32> hl_line_first;     // per line: first index in hl_spans that overlaps or starts on that line
    u64 hl_gen;
    u8 hl_cached_lang;

    // Cached visual wrap layout (when word_wrap is on)
    Vec<u32> wrap_line;         // logical line index for each visual row
    Vec<u32> wrap_start;        // byte offset start of visual row
    Vec<u32> wrap_end;          // byte offset end of visual row (excludes '\n')
    Vec<u32> line_first_vrow;   // logical line -> first visual row index
    u64 wrap_gen;
    f32 wrap_width;
    f32 wrap_font_sz;

    // External disk change tracking
    u64 disk_mtime;
    u64 disk_size;
    bool disk_conflict;         // file changed on disk while tab has unsaved edits

    // Scroll & focus state
    f32 scroll_y;
    f32 scroll_x;
    f32 preview_scroll_y;
    f32 last_max_scroll_y;
    f32 last_preview_max_y;
    Vec<MdSyncAnchor> md_anchors;
    Vec<MdSyncPoint> sync_pts;
    f32 last_raw_doc_h;
    f32 last_raw_total_h;
    f32 last_raw_line_h;
    f32 last_raw_pad_t;
    f32 last_prev_doc_h;
    f32 last_prev_total_h;
    bool sync_need_init;
    bool prev_scroll_valid;
    bool scroll_to_cursor;
    bool focus_editor;
    bool dragging_sel;
    bool dragging_split;
    bool copied_whole_line;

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

    // Cursor blink & transient status toast
    f64 blink_t;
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
