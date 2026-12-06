#pragma once
// Mouse text selection in one scrolling view (the chat list): text drawn through the flow layout (app/md_flow.h)
// between textsel_begin and textsel_end can be selected by dragging (a double click takes a word) and copied with
// Ctrl+C or the context menu. Selection points live in the view's content space, so they scroll with the text;
// the joining rules are in text/text_sel.h.
#include "imgui.h"
#include "zc/types.h"

struct MdFlow;
struct MdRun;

// In the view's window, once its content origin (screen position of content y 0) is known. key: identity of the
// content (a different one clears the selection). Returns true when this frame copies: the caller then lays out
// every line in textsel_range, not just the visible ones.
bool textsel_begin(u64 key, ImVec2 origin);
void textsel_end();
void textsel_range(f32* y0, f32* y1);       // content y span of the selection
bool textsel_has();                         // something selected
bool textsel_selected_line(char* out, u32 cap); // single-line visible selection for Ctrl+F prefill
void textsel_copy();                        // copy the selection on the next frame (context menu)
void textsel_clear();
bool textsel_collecting();                  // this frame copies: off-screen text is laid out and drawn too

// From the flow layout for every drawn piece of text [b, e) starting at screen x on the flow's current line.
void textsel_piece(const MdFlow* f, const MdRun* r, const char* b, const char* e, f32 x);
