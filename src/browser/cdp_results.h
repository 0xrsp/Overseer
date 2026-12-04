#pragma once
// CDP command results → what the browser tools need (pure): element geometry, page metrics, JS results, error
// text, screenshot sizing, bounded text.
#include "core/vec.h"

struct CdpRect {
    f64 x, y, w, h;             // CSS pixels
};

// DOM.getBoxModel result → bounding rect of the border quad (`border`) or the content quad. False when
// malformed or empty (zero width / height).
bool cdp_box_rect(const char* json, u32 len, bool border, CdpRect* out);

struct CdpLayout {
    f64 page_x, page_y;         // scroll offset of the visual viewport (CSS px)
    f64 view_w, view_h;         // visual viewport size (CSS px)
    f64 content_w, content_h;   // whole document (CSS px)
};
// Page.getLayoutMetrics result (css* members). False when malformed.
bool cdp_layout_metrics(const char* json, u32 len, CdpLayout* out);

// Runtime.evaluate / Runtime.callFunctionOn result (returnByValue) → text: strings as they are, other values as
// JSON, undefined as "undefined"; at most max_bytes (cut with a note). Thrown exceptions set *is_error and give
// the exception text.
void cdp_eval_text(const char* json, u32 len, u32 max_bytes, Vec<char>* out, bool* is_error);

// CDP error object ({"code":..,"message":..,"data":..} or {"message":..} for local failures) → one line.
// *stale_ref when the error says the node is gone (refs from an older snapshot / document).
void cdp_error_text(const char* json, u32 len, char* out, u32 cap, bool* stale_ref);

// Cuts `v` (from byte `start` on) to max_bytes at a UTF-8 boundary and appends `note` when it was longer.
// Keeps the NUL terminator. Returns true when cut.
bool text_cap(Vec<char>* v, u32 start, u32 max_bytes, const char* note);

// Scale (<= 1) that makes a w x h pixel image fit max_side on its longer side and max_pixels in area.
f64 shot_scale(f64 w, f64 h, u32 max_side, u64 max_pixels);

// Width / height of a base64 PNG (from its IHDR chunk). False when it isn't one.
bool png_size_b64(const char* b64, u32 len, u32* w, u32* h);

// DOM.describeNode result → short label for tool results: `<input#email type=email name=email>`,
// `<a href=/docs>`, `text "Sign in"`. Attribute values are cut; `out` always NUL-terminated. False when malformed.
bool cdp_node_label(const char* json, u32 len, char* out, u32 cap);

// JSON string literal of `s` (quoted, escaped), appended: a valid JS string expression too.
void js_string(Vec<char>* out, const char* s);
