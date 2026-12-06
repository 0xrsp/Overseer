#pragma once
// Ctrl+F find bar and match highlighting for the Chat panel (app/chat_view.cpp).
// Search logic lives in text/chat_search.h; this layer handles the Material bar, keyboard shortcuts,
// highlight rects in md_flow / tool rows, and exact scroll-to-match measurement.
#include "imgui.h"
#include "text/chat_search.h"

struct Transcript;
struct StreamAccum;
struct MdFlow;
struct MdRun;

// ---- bar & shortcuts -------------------------------------------------------------------------------------

bool chat_find_is_open();
bool chat_find_can_open();          // true when the Chat panel has a session, subagent or demo transcript
const char* chat_find_query();
bool chat_find_case_sensitive();
bool chat_find_whole_word();
void chat_find_open_bar();          // opens Find (prefilling from any single-line chat selection) and focuses input
void chat_find_open_at(const char* query, bool case_sensitive, bool whole_word, const ChatMatch* target);
void chat_find_close_bar();
void chat_find_frame_begin(bool has_chat, f32 col_w);

f32 chat_find_height(f32 width);
void chat_find_draw_bar(f32 width, f32 height);

// ---- transcript sync & scroll ----------------------------------------------------------------------------

// Re-indexes matches when the query, options, transcript, live stream or expand state changed.
void chat_find_sync(const Transcript* t, const StreamAccum* live, u32 first_visible_msg);

// Returns true once per step / query edit when the view should ensure the active match is visible.
// Measures the target message at `col_w` to obtain the match's exact [rel_y0, rel_y1] within that message.
bool chat_find_take_scroll(const Transcript* t, const StreamAccum* live, f32 col_w,
                           u32* out_msg, f32* out_rel_y0, f32* out_rel_y1, bool* out_step);

// ---- draw / measure hooks (called from chat_message, chat_tools, md_render, md_flow) ---------------------

void chat_find_begin_msg(u32 msg_index, bool measure);
void chat_find_end_msg();
void chat_find_scope(u32 part, u8 sub, u32 block = 0);
void chat_find_set_sub(u8 sub, u32 block = 0);
void chat_find_block(u32 block);
void chat_find_run_offset(u32 off);
void chat_find_measure_scope(f32 y0, f32 y1);
void chat_find_measure_sub_range(u8 sub_lo, u8 sub_hi, f32 y0, f32 y1);

// Highlights (or records target Y during measure) any match overlapping [pb, pe) of a flow_text run starting at run_b.
void chat_find_piece(const MdFlow* f, const MdRun* r, const char* run_b, const char* pb, const char* pe, f32 x);

// Highlights (or records target Y when dl == null) any match in a single-line label drawn at text_pos clipped to max_x.
void chat_find_line(ImDrawList* dl, ImFont* font, f32 size, ImVec2 text_pos, f32 max_x,
                    f32 row_y, f32 row_h, const char* s, u32 len);
