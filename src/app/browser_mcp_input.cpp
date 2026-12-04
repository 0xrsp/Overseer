// Browser MCP: element actions by ref (click, type, press, hover, select, drag) through CDP Input / DOM.
#include "app/browser_mcp_internal.h"
#include "browser/cdp_results.h"
#include "browser/keys.h"
#include "core/str.h"
#include <stdio.h>
#include <string.h>

constexpr u32 TYPE_TEXT_MAX = 64 * 1024;

// Focus emulation keeps focus / caret / key handling working while the app window is in the background.
static void focus_emulation(BmCall* c) {
    bm_cdp(c, "Emulation.setFocusEmulationEnabled", "{\"enabled\":true}", 3000);
}

static bool mouse(BmCall* c, const char* type, f64 x, f64 y, const char* button, u32 buttons, u32 clicks) {
    char p[256];
    snprintf(p, sizeof(p), "{\"type\":\"%s\",\"x\":%.2f,\"y\":%.2f,\"button\":\"%s\",\"buttons\":%u,\"clickCount\":%u}", type, x, y,
             button, buttons, clicks);
    return bm_input(c, "Input.dispatchMouseEvent", p) || bm_cdp_fail(c, "Mouse input");
}

static bool press_key(BmCall* c, const CdpKey* k) {
    Vec<char> p = {};
    cdp_key_event_params(k, true, &p);
    bool ok = bm_input(c, "Input.dispatchKeyEvent", p.data);
    if (ok) {
        cdp_key_event_params(k, false, &p);
        ok = bm_input(c, "Input.dispatchKeyEvent", p.data);
    }
    vec_free(&p);
    return ok || bm_cdp_fail(c, "Key input");
}

// Element under the click point when it isn't the target (or inside it): "<div#overlay>", else "".
static void hit_check(BmCall* c, u64 node, f64 x, f64 y, char* out, u32 cap) {
    out[0] = 0;
    char obj[128], args[96];
    if (!bm_node_object(c, node, obj, sizeof(obj))) {
        c->error = false;       // only a hint: never fails the action
        c->body.count = 0;
        return;
    }
    snprintf(args, sizeof(args), "[{\"value\":%.2f},{\"value\":%.2f}]", x, y);
    const char* fn = "function(x,y){const e=document.elementFromPoint(x,y);if(!e||e===this||this.contains(e)||"
                     "(e.contains&&e.contains(this)&&e.tagName==='LABEL'))return '';"
                     "if(this.nodeType!==1&&this.parentElement&&this.parentElement.contains(e))return '';"
                     "return '<'+e.tagName.toLowerCase()+(e.id?'#'+e.id:'')+(e.className&&typeof e.className==='string'?'.'+e.className.trim().split(/\\s+/).join('.'):'')+'>'}";
    if (bm_call_on(c, obj, fn, args)) {
        Vec<char> t = {};
        bool thrown = false;
        cdp_eval_text(c->res.data, c->res.count, 120, &t, &thrown);
        if (!thrown && t.data) str_copy(out, cap, t.data);
        vec_free(&t);
    } else {
        c->error = false;
        c->body.count = 0;
    }
}

// Resolves ref → node + label, then its centre (scrolled into view). no_box: the element has no layout box.
static bool target(BmCall* c, const char* ref, u64* node, char* label, u32 cap, f64* x, f64* y, bool* no_box) {
    *no_box = false;
    if (!bm_ref(c, ref, node, label, cap)) return false;
    return bm_node_center(c, *node, x, y, no_box);
}

// ---- browser_click ----------------------------------------------------------------------------------------

void bm_tool_click(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    const char* ref = bm_arg_str(a, obj, "ref");
    const char* button = bm_arg_str(a, obj, "button");
    if (!*button) button = "left";
    const bool dbl = bm_arg_bool(a, obj, "double", false);
    const u32 buttons = !strcmp(button, "right") ? 2 : !strcmp(button, "middle") ? 4 : 1;
    if (strcmp(button, "left") && strcmp(button, "right") && strcmp(button, "middle")) {
        bm_errorf(&c, "button must be left, right or middle.");
    } else if (bm_resolve_tab(&c, a, obj, false)) {
        u64 node = 0;
        char label[256];
        f64 x = 0, y = 0;
        bool no_box = false;
        const u64 seq = cdp_events_last_seq();
        focus_emulation(&c);
        if (target(&c, ref, &node, label, sizeof(label), &x, &y, &no_box)) {
            char over[160];
            hit_check(&c, node, x, y, over, sizeof(over));
            bool ok = mouse(&c, "mouseMoved", x, y, "none", 0, 0) && mouse(&c, "mousePressed", x, y, button, buttons, 1) &&
                      mouse(&c, "mouseReleased", x, y, button, 0, 1);
            if (ok && dbl) ok = mouse(&c, "mousePressed", x, y, button, buttons, 2) && mouse(&c, "mouseReleased", x, y, button, 0, 2);
            if (ok) {
                const char* verb = dbl ? "Double-clicked" : buttons == 2 ? "Right-clicked" : buttons == 4 ? "Middle-clicked" : "Clicked";
                bm_printf(&c, "%s %s (%s) at %.0f,%.0f.", verb, label, ref, x, y);
                if (over[0]) bm_notef(&c, "[Another element, %s, covers the target at that point: the click went to it.]", over);
                bm_settle(&c, seq);
            }
        } else if (no_box && !c.error) {
            // No layout box (hidden, display:contents, zero size): a DOM click still runs the handlers.
            char objid[128];
            if (!dbl && buttons == 1 && bm_node_object(&c, node, objid, sizeof(objid)) &&
                bm_call_on(&c, objid, "function(){this.click()}", nullptr)) {
                bm_printf(&c, "Clicked %s (%s) through the DOM: it has no visible box on the page.", label, ref);
                bm_settle(&c, seq);
            } else if (!c.error) {
                bm_errorf(&c, "%s (%s) is not visible on the page (no layout box), so it can't be clicked.", label, ref);
            }
        }
    }
    bm_end(&c);
}

// ---- browser_hover ----------------------------------------------------------------------------------------

void bm_tool_hover(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    if (bm_resolve_tab(&c, a, obj, false)) {
        const char* ref = bm_arg_str(a, obj, "ref");
        u64 node = 0;
        char label[256];
        f64 x = 0, y = 0;
        bool no_box = false;
        if (target(&c, ref, &node, label, sizeof(label), &x, &y, &no_box)) {
            if (mouse(&c, "mouseMoved", x, y, "none", 0, 0)) bm_printf(&c, "Mouse is over %s (%s) at %.0f,%.0f.", label, ref, x, y);
        } else if (no_box && !c.error) {
            bm_errorf(&c, "%s (%s) is not visible on the page (no layout box).", label, ref);
        }
    }
    bm_end(&c);
}

// ---- browser_drag -----------------------------------------------------------------------------------------

void bm_tool_drag(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    if (bm_resolve_tab(&c, a, obj, false)) {
        const char* from = bm_arg_str(a, obj, "from_ref");
        const char* to = bm_arg_str(a, obj, "to_ref");
        u64 n1 = 0, n2 = 0;
        char l1[256], l2[256];
        f64 x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        bool nb1 = false, nb2 = false;
        focus_emulation(&c);
        // The target is located after the source scrolled into view, so both positions are current.
        if (target(&c, from, &n1, l1, sizeof(l1), &x1, &y1, &nb1) && target(&c, to, &n2, l2, sizeof(l2), &x2, &y2, &nb2)) {
            bool ok = mouse(&c, "mouseMoved", x1, y1, "none", 0, 0) && mouse(&c, "mousePressed", x1, y1, "left", 1, 1);
            for (int i = 1; ok && i <= 8; ++i) {
                const f64 t = i / 8.0;
                ok = mouse(&c, "mouseMoved", x1 + (x2 - x1) * t, y1 + (y2 - y1) * t, "left", 1, 0);
                bm_sleep(16);
            }
            if (ok && mouse(&c, "mouseReleased", x2, y2, "left", 0, 1))
                bm_printf(&c, "Dragged %s (%s) to %s (%s).", l1, from, l2, to);
        } else if ((nb1 || nb2) && !c.error) {
            bm_errorf(&c, "%s is not visible on the page (no layout box).", nb1 ? from : to);
        }
    }
    bm_end(&c);
}

// ---- browser_type / browser_press -------------------------------------------------------------------------

// Focuses the element; when it can't take focus directly, clicks it.
static bool focus_node(BmCall* c, u64 node, const char* label, const char* ref) {
    char p[96];
    snprintf(p, sizeof(p), "{\"backendNodeId\":%llu}", (unsigned long long)node);
    f64 x, y;
    bool no_box = false;
    if (!bm_node_center(c, node, &x, &y, &no_box) && c->error) return false;
    if (bm_cdp(c, "DOM.focus", p)) return true;
    bool stale = false;
    char msg[256];
    cdp_error_text(c->res.data, c->res.count, msg, sizeof(msg), &stale);
    if (stale) return bm_cdp_fail(c, "Focusing the element");
    if (no_box) return bm_errorf(c, "%s (%s) can't take keyboard focus and isn't visible.", label, ref);
    return mouse(c, "mouseMoved", x, y, "none", 0, 0) && mouse(c, "mousePressed", x, y, "left", 1, 1) &&
           mouse(c, "mouseReleased", x, y, "left", 0, 1);
}

static const char* SELECT_ALL_FN =
    "function(){if(typeof this.select==='function'&&'value' in this){this.select();return}"
    "const r=document.createRange();r.selectNodeContents(this);const s=getSelection();s.removeAllRanges();s.addRange(r)}";
static const char* CARET_END_FN =
    "function(){try{if(typeof this.value==='string'&&this.setSelectionRange){const n=this.value.length;this.setSelectionRange(n,n);return}}catch(e){}"
    "if(this.isContentEditable){const r=document.createRange();r.selectNodeContents(this);r.collapse(false);const s=getSelection();"
    "s.removeAllRanges();s.addRange(r)}}";
static const char* VALUE_FN =
    "function(){if(this.type==='password')return '('+this.value.length+' characters, hidden)';"
    "const v=typeof this.value==='string'?this.value:(this.innerText||'');return v.length>300?v.slice(0,300)+'\\u2026':v}";

void bm_tool_type(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    const char* ref = bm_arg_str(a, obj, "ref");
    const char* text = bm_arg_str(a, obj, "text");
    const bool submit = bm_arg_bool(a, obj, "submit", false);
    const bool clear = bm_arg_bool(a, obj, "clear", true);
    if (strlen(text) > TYPE_TEXT_MAX) {
        bm_errorf(&c, "text is longer than %u bytes.", TYPE_TEXT_MAX);
    } else if (bm_resolve_tab(&c, a, obj, false)) {
        u64 node = 0;
        char label[256], objid[128];
        const u64 seq = cdp_events_last_seq();
        focus_emulation(&c);
        if (bm_ref(&c, ref, &node, label, sizeof(label)) && focus_node(&c, node, label, ref) &&
            bm_node_object(&c, node, objid, sizeof(objid)) && bm_call_on(&c, objid, clear ? SELECT_ALL_FN : CARET_END_FN, nullptr)) {
            bool ok = true;
            if (*text) {
                Vec<char> p = {};
                JsonWriter w;
                jw_init(&w, &p);
                jw_obj_begin(&w);
                jw_key(&w, "text");
                jw_str(&w, text);
                jw_obj_end(&w);
                buf_append(&p, "", 1);
                ok = bm_cdp(&c, "Input.insertText", p.data) || bm_cdp_fail(&c, "Typing");
                vec_free(&p);
            } else if (clear) {
                CdpKey k;
                cdp_key_parse("Backspace", &k);
                ok = press_key(&c, &k);
            }
            if (ok) {
                Vec<char> v = {};
                bool thrown = false;
                if (bm_call_on(&c, objid, VALUE_FN, nullptr)) cdp_eval_text(c.res.data, c.res.count, 400, &v, &thrown);
                c.error = false;
                c.body.count = 0;
                bm_printf(&c, "%s %s (%s). Value now: \"%s\"", clear ? "Filled" : "Typed into", label, ref, v.data && !thrown ? v.data : "?");
                vec_free(&v);
                if (submit) {
                    CdpKey k;
                    cdp_key_parse("Enter", &k);
                    if (press_key(&c, &k)) {
                        bm_printf(&c, "\nPressed Enter.");
                        bm_settle(&c, seq);
                    }
                }
            }
        }
    }
    bm_end(&c);
}

void bm_tool_press(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    const char* key = bm_arg_str(a, obj, "key");
    const char* ref = bm_arg_str(a, obj, "ref");
    CdpKey k;
    if (!cdp_key_parse(key, &k)) {
        bm_errorf(&c, "Unknown key \"%s\". Examples: Enter, Tab, Shift+Tab, Escape, Backspace, ArrowDown, PageDown, Home, F5, Ctrl+A, a.", key);
    } else if (bm_resolve_tab(&c, a, obj, false)) {
        u64 node = 0;
        char label[256] = "";
        const u64 seq = cdp_events_last_seq();
        focus_emulation(&c);
        if (!*ref || (bm_ref(&c, ref, &node, label, sizeof(label)) && focus_node(&c, node, label, ref))) {
            if (press_key(&c, &k)) {
                if (*ref) bm_printf(&c, "Pressed %s on %s (%s).", key, label, ref);
                else bm_printf(&c, "Pressed %s.", key);
                bm_settle(&c, seq);
            }
        }
    }
    bm_end(&c);
}

// ---- browser_select ---------------------------------------------------------------------------------------

static const char* SELECT_FN =
    "function(vals){if(!(this instanceof HTMLSelectElement))return {error:'not a native <select> element (click custom dropdowns instead)'};"
    "const want=new Set(vals);let n=0;for(const o of this.options){const m=want.has(o.value)||want.has(o.label)||want.has(o.text.trim());"
    "if(this.multiple)o.selected=m;else if(m&&!n)o.selected=true;if(m)n++}"
    "if(!n)return {error:'no option matches. Options: '+[...this.options].slice(0,60).map(o=>JSON.stringify(o.label||o.value)).join(', ')};"
    "this.dispatchEvent(new Event('input',{bubbles:true}));this.dispatchEvent(new Event('change',{bubbles:true}));"
    "return {selected:[...this.selectedOptions].map(o=>o.label||o.value)}}";

void bm_tool_select(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    const char* ref = bm_arg_str(a, obj, "ref");
    const u32 vals = json_get(a, obj, "values");
    Vec<char> args = {};
    {
        JsonWriter w;
        jw_init(&w, &args);
        jw_arr_begin(&w);
        jw_obj_begin(&w);
        jw_key(&w, "value");
        jw_arr_begin(&w);
        u32 n = 0;
        if (json_kind(a, vals) == JSON_ARRAY)
            for (u32 v = json_node(a, vals)->first; v != JSON_NONE && n < 50; v = json_node(a, v)->next, ++n) jw_str(&w, json_str(a, v));
        jw_arr_end(&w);
        jw_obj_end(&w);
        jw_arr_end(&w);
        buf_append(&args, "", 1);
        if (!n) bm_errorf(&c, "values must list at least one option value or label.");
    }
    u64 node = 0;
    char label[256], objid[128];
    if (!c.error && bm_resolve_tab(&c, a, obj, false) && bm_ref(&c, ref, &node, label, sizeof(label)) &&
        bm_node_object(&c, node, objid, sizeof(objid)) && bm_call_on(&c, objid, SELECT_FN, args.data)) {
        JsonDoc d = {};
        if (json_parse(&d, c.res.data, c.res.count)) {
            const u32 v = json_get(&d, json_get(&d, 0, "result"), "value");
            const char* err = json_str(&d, json_get(&d, v, "error"));
            const u32 sel = json_get(&d, v, "selected");
            if (*err) {
                bm_errorf(&c, "%s (%s): %s", label, ref, err);
            } else {
                bm_printf(&c, "Selected in %s (%s):", label, ref);
                if (json_kind(&d, sel) == JSON_ARRAY)
                    for (u32 s = json_node(&d, sel)->first; s != JSON_NONE; s = json_node(&d, s)->next) bm_printf(&c, " \"%s\"", json_str(&d, s));
            }
        }
        json_free(&d);
    }
    vec_free(&args);
    bm_end(&c);
}
