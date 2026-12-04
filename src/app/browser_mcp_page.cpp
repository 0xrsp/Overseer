// Browser MCP: reading the page (snapshot, screenshot, console, network, eval) and the viewport size.
#include "app/browser_mcp_internal.h"
#include "browser/ax_snapshot.h"
#include "browser/cdp_events.h"
#include "browser/cdp_results.h"
#include "core/str.h"
#include <stdio.h>
#include <string.h>

constexpr u32 SHOT_MAX_SIDE = 1568;                 // longest side of a screenshot (px)
constexpr u64 SHOT_MAX_PIXELS = 1568ull * 1000;     // and its area
constexpr u32 SHOT_PNG_MAX_B64 = 4u * 1024 * 1024;  // bigger PNGs are retaken as JPEG
constexpr f64 SHOT_FULL_MAX_H = 16384;              // CSS px of a full-page capture
constexpr u32 EVAL_MAX = 32 * 1024;

// ---- browser_snapshot -------------------------------------------------------------------------------------

void bm_tool_snapshot(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    if (bm_resolve_tab(&c, a, obj, false)) {
        i64 max = bm_arg_int(a, obj, "max_chars", 48000);
        max = max < 2000 ? 2000 : max > 200000 ? 200000 : max;
        if (!bm_cdp(&c, "Accessibility.getFullAXTree", nullptr, 20000)) {
            bm_cdp_fail(&c, "Reading the page");
        } else {
            AxSnapshotOptions opt;
            opt.max_bytes = (u32)max;
            Vec<char> snap = {};
            AxSnapshotStats st = {};
            char err[128];
            if (!ax_snapshot_build(c.res.data, c.res.count, &opt, &snap, &st, err, sizeof(err))) {
                bm_errorf(&c, "The page's accessibility tree could not be read: %s", err);
            } else {
                bm_page_header(&c);
                bm_printf(&c, "Refs are valid until the page navigates or re-renders the element.\n\n");
                if (snap.count) buf_append(&c.body, snap.data, snap.count);
                else bm_printf(&c, "(the page has no accessible content yet)\n");
                if (st.truncated) bm_printf(&c, "\n[snapshot cut at %u bytes; pass a larger max_chars to see more]", (u32)max);
            }
            vec_free(&snap);
        }
    }
    bm_end(&c);
}

// ---- browser_screenshot -----------------------------------------------------------------------------------

static bool eval_number(BmCall* c, const char* expr, f64* v) {
    char p[256];
    snprintf(p, sizeof(p), "{\"expression\":\"%s\",\"returnByValue\":true}", expr);
    if (!bm_cdp(c, "Runtime.evaluate", p)) return false;
    JsonDoc d = {};
    bool ok = json_parse(&d, c->res.data, c->res.count);
    const JsonNode* n = ok ? json_node(&d, json_get(&d, json_get(&d, 0, "result"), "value")) : nullptr;
    ok = n && n->kind == JSON_NUMBER;
    if (ok) *v = n->num;
    json_free(&d);
    return ok;
}

static bool capture(BmCall* c, const CdpRect* r, f64 scale, bool beyond, bool jpeg, Vec<char>* data) {
    char p[400];
    snprintf(p, sizeof(p),
             "{\"format\":\"%s\",%s\"captureBeyondViewport\":%s,\"clip\":{\"x\":%.2f,\"y\":%.2f,\"width\":%.2f,\"height\":%.2f,\"scale\":%.4f}}",
             jpeg ? "jpeg" : "png", jpeg ? "\"quality\":80," : "", beyond ? "true" : "false", r->x, r->y, r->w, r->h, scale);
    if (!bm_cdp(c, "Page.captureScreenshot", p, 30000)) return bm_cdp_fail(c, "Screenshot");
    JsonDoc d = {};
    bool ok = json_parse(&d, c->res.data, c->res.count);
    const u32 n = ok ? json_get(&d, 0, "data") : JSON_NONE;
    ok = json_kind(&d, n) == JSON_STRING && json_node(&d, n)->len > 0;
    if (ok) {
        data->count = 0;
        buf_append(data, json_str(&d, n), json_node(&d, n)->len);
        buf_append(data, "", 1);
        --data->count;
    }
    json_free(&d);
    return ok ? true : bm_errorf(c, "The screenshot came back empty.");
}

void bm_tool_screenshot(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    const char* ref = bm_arg_str(a, obj, "ref");
    const bool full = bm_arg_bool(a, obj, "full_page", false);
    if (bm_resolve_tab(&c, a, obj, false)) {
        CdpLayout lm;
        f64 dpr = 1.0;
        char label[256] = "";
        CdpRect r = {};
        bool ok = true;
        if (!eval_number(&c, "window.devicePixelRatio", &dpr) || dpr <= 0 || dpr > 8) dpr = 1.0;
        if (*ref) {
            u64 node = 0;
            char p[96];
            ok = bm_ref(&c, ref, &node, label, sizeof(label));
            snprintf(p, sizeof(p), "{\"backendNodeId\":%llu}", (unsigned long long)node);
            if (ok) bm_cdp(&c, "DOM.scrollIntoViewIfNeeded", p);
            if (ok && !bm_cdp(&c, "DOM.getBoxModel", p)) ok = bm_cdp_fail(&c, "Locating the element");
            if (ok && !cdp_box_rect(c.res.data, c.res.count, true, &r)) ok = bm_errorf(&c, "%s (%s) has no visible box.", label, ref);
        }
        if (ok && (!bm_cdp(&c, "Page.getLayoutMetrics", nullptr) || !cdp_layout_metrics(c.res.data, c.res.count, &lm)))
            ok = c.error ? false : bm_errorf(&c, "The page size could not be read.");
        if (ok) {
            if (*ref) {
                r.x += lm.page_x;
                r.y += lm.page_y;
            } else if (full) {
                r = { 0, 0, lm.content_w > 0 ? lm.content_w : lm.view_w, lm.content_h > 0 ? lm.content_h : lm.view_h };
                if (r.h > SHOT_FULL_MAX_H) {
                    r.h = SHOT_FULL_MAX_H;
                    bm_notef(&c, "[The page is taller than %.0f px: the capture stops there.]", SHOT_FULL_MAX_H);
                }
            } else {
                r = { lm.page_x, lm.page_y, lm.view_w, lm.view_h };
            }
            const f64 s = shot_scale(r.w * dpr, r.h * dpr, SHOT_MAX_SIDE, SHOT_MAX_PIXELS);
            Vec<char> data = {};
            bool jpeg = false;
            ok = capture(&c, &r, s, full || *ref, false, &data);
            if (ok && data.count > SHOT_PNG_MAX_B64) {
                jpeg = true;
                ok = capture(&c, &r, s, full || *ref, true, &data);
            }
            if (ok) {
                u32 w = 0, h = 0;
                if (!jpeg) png_size_b64(data.data, data.count, &w, &h);
                if (!mcp_result_image(c.out, data.data, data.count, jpeg ? "image/jpeg" : "image/png")) {
                    bm_errorf(&c, "The screenshot is too large to return.");
                } else {
                    bm_printf(&c, "Screenshot of %s%s%s", *ref ? label : full ? "the whole page" : "the viewport", *ref ? " " : "", *ref ? ref : "");
                    if (w) bm_printf(&c, ", %ux%u px", w, h);
                    bm_printf(&c, " (%.0fx%.0f CSS px", r.w, r.h);
                    if (s < 0.999) bm_printf(&c, ", scaled to %.0f%%", s * 100.0);
                    bm_printf(&c, ")%s.\n", jpeg ? ", JPEG" : "");
                    bm_page_header(&c);
                }
            }
            vec_free(&data);
        }
    }
    bm_end(&c);
}

// ---- browser_console / browser_network --------------------------------------------------------------------

void bm_tool_console(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    u8 level = CON_INFO;
    const char* lv = bm_arg_str(a, obj, "level");
    if (*lv && !console_level_parse(lv, &level)) {
        bm_errorf(&c, "level must be error, warning, info or debug.");
    } else if (bm_resolve_tab(&c, a, obj, false)) {
        const bool since_last = bm_arg_bool(a, obj, "since_last", true);
        const u64 after = since_last ? bm_console_seq(c.tab) : 0;
        Vec<char> ev = {}, lines = {};
        u64 last = after;
        // Whole ring, every domain (Runtime.* and Log.entryAdded: CSP, failed loads); non-console events are skipped.
        cdp_events_read(c.tab, 0, nullptr, &ev, &last);
        ConsoleSummary sum = {};
        console_collect(ev.data, ev.count, after, level, BM_TEXT_MAX, &lines, &sum);
        bm_set_console_seq(c.tab, last > after ? last : after);
        const char* when = since_last ? " since your last check" : "";
        if (!sum.shown && !sum.omitted) {
            bm_printf(&c, "No console messages%s", when);
        } else {
            bm_printf(&c, "Console%s (%u error%s, %u warning%s):\n", when, sum.errors, sum.errors == 1 ? "" : "s", sum.warnings,
                      sum.warnings == 1 ? "" : "s");
            buf_append(&c.body, lines.data, lines.count);
            if (sum.omitted) bm_printf(&c, "[%u more messages not shown]\n", sum.omitted);
        }
        if (sum.filtered) bm_printf(&c, "%s(%u below level %s not shown)", sum.shown || sum.omitted ? "" : ". ", sum.filtered, *lv ? lv : "info");
        else if (!sum.shown && !sum.omitted) bm_printf(&c, ".");
        vec_free(&ev);
        vec_free(&lines);
    }
    bm_end(&c);
}

void bm_tool_network(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    if (bm_resolve_tab(&c, a, obj, false)) {
        const bool since_last = bm_arg_bool(a, obj, "since_last", true);
        const bool failed = bm_arg_bool(a, obj, "failed_only", false);
        const u64 after = since_last ? bm_network_seq(c.tab) : 0;
        Vec<char> ev = {}, lines = {};
        u64 last = after;
        // Older requests' later events are needed to place the since-last cut: read the whole ring.
        cdp_events_read(c.tab, 0, "Network.", &ev, &last);
        NetSummary sum = {};
        net_collect(ev.data, ev.count, after, failed, BM_TEXT_MAX, &lines, &sum);
        bm_set_network_seq(c.tab, last > after ? last : after);
        const char* when = since_last ? " since your last check" : "";
        if (!sum.total) {
            bm_printf(&c, "No requests%s.", when);
        } else {
            bm_printf(&c, "%u request%s%s, %u failed%s\n", sum.total, sum.total == 1 ? "" : "s", when, sum.failed, failed ? " (failures only):" : ":");
            buf_append(&c.body, lines.data, lines.count);
            if (failed && !sum.failed) bm_printf(&c, "(none failed)\n");
        }
        vec_free(&ev);
        vec_free(&lines);
    }
    bm_end(&c);
}

// ---- browser_eval -----------------------------------------------------------------------------------------

void bm_tool_eval(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    const char* expr = bm_arg_str(a, obj, "expression");
    const char* ref = bm_arg_str(a, obj, "ref");
    if (!*expr || strlen(expr) > 100 * 1024) {
        bm_errorf(&c, "expression must be 1 to 102400 bytes of JavaScript.");
    } else if (bm_resolve_tab(&c, a, obj, false)) {
        Vec<char> p = {};
        JsonWriter w;
        jw_init(&w, &p);
        jw_obj_begin(&w);
        bool ok = true;
        const char* method = "Runtime.evaluate";
        if (*ref) {
            u64 node = 0;
            char label[256], objid[128];
            ok = bm_ref(&c, ref, &node, label, sizeof(label)) && bm_node_object(&c, node, objid, sizeof(objid));
            if (ok) {
                Vec<char> fn = {};
                buf_printf(&fn, "function(){return (\n");
                buf_append(&fn, expr, (u32)strlen(expr));
                buf_printf(&fn, "\n).call(this,this)}");
                method = "Runtime.callFunctionOn";
                jw_key(&w, "objectId");
                jw_str(&w, objid);
                jw_key(&w, "functionDeclaration");
                jw_str_n(&w, fn.data, fn.count);
                vec_free(&fn);
            }
        } else {
            jw_key(&w, "expression");
            jw_str(&w, expr);
            jw_key(&w, "timeout");
            jw_u64(&w, 10000);
        }
        jw_key(&w, "returnByValue");
        jw_bool(&w, true);
        jw_key(&w, "awaitPromise");
        jw_bool(&w, true);
        jw_key(&w, "userGesture");
        jw_bool(&w, true);
        jw_obj_end(&w);
        buf_append(&p, "", 1);
        if (ok && !bm_cdp(&c, method, p.data, 15000)) {
            bm_cdp_fail(&c, "Running the script");
        } else if (ok) {
            Vec<char> t = {};
            bool thrown = false;
            cdp_eval_text(c.res.data, c.res.count, EVAL_MAX, &t, &thrown);
            if (thrown) bm_errorf(&c, "The script threw: %s", t.data ? t.data : "");
            else buf_append(&c.body, t.data, t.count);
            vec_free(&t);
        }
        vec_free(&p);
    }
    bm_end(&c);
}

// ---- browser_resize ---------------------------------------------------------------------------------------

void bm_tool_resize(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    const i64 w = bm_arg_int(a, obj, "width", -1), h = bm_arg_int(a, obj, "height", -1);
    const bool mobile = bm_arg_bool(a, obj, "mobile", false);
    if (w < 0 || h < 0 || w > 3840 || h > 4320 || (w == 0) != (h == 0) || (w && (w < 200 || h < 200))) {
        bm_errorf(&c, "width and height must both be 200..3840 / 200..4320 CSS px, or both 0 to restore the panel size.");
    } else if (bm_resolve_tab(&c, a, obj, false)) {
        bool ok;
        if (!w) {
            ok = bm_cdp(&c, "Emulation.clearDeviceMetricsOverride", nullptr);
            bm_cdp(&c, "Emulation.setTouchEmulationEnabled", "{\"enabled\":false}");
        } else {
            char p[200];
            snprintf(p, sizeof(p), "{\"width\":%lld,\"height\":%lld,\"deviceScaleFactor\":0,\"mobile\":%s}", (long long)w, (long long)h,
                     mobile ? "true" : "false");
            ok = bm_cdp(&c, "Emulation.setDeviceMetricsOverride", p);
            snprintf(p, sizeof(p), "{\"enabled\":%s}", mobile ? "true" : "false");
            if (ok) bm_cdp(&c, "Emulation.setTouchEmulationEnabled", p);
        }
        f64 iw = 0, ih = 0;
        if (!ok) {
            bm_cdp_fail(&c, "Resizing");
        } else if (eval_number(&c, "window.innerWidth", &iw) && eval_number(&c, "window.innerHeight", &ih)) {
            if (w) bm_printf(&c, "Viewport is now %.0fx%.0f CSS px%s.", iw, ih, mobile ? ", mobile emulation on" : "");
            else bm_printf(&c, "Viewport restored to the panel size (%.0fx%.0f CSS px).", iw, ih);
        } else {
            bm_printf(&c, "Viewport size set.");
        }
    }
    bm_end(&c);
}
