// Dev checks for scripted GUI runs (DESIGN.md §13 dev environment variables), no effect otherwise:
//   ADE_BROWSER_URL=<url>        open a tab at start-up (cef_tabs.cpp)
//   ADE_BROWSER_CHECK=<dir>      once the first tab has loaded: AX tree (raw + snapshot), a cdp_call_sync from a
//                                worker thread, console / network rings → files in <dir>
//   ADE_BROWSER_SELECT=1         with CHECK: click the page's first <select> so its popup shows in a screenshot
//   ADE_BROWSER_INPUT=1          with CHECK: inject ImGui input (click the first text field, Ctrl+A, type, Enter,
//                                wheel) through the panel's input path; result + pump counters → input.txt / pump.txt
//   ADE_BROWSER_RESIZE=<w>x<h>   resize the main window 1.5 s after start (resize path of the view)
#include "app/cef_internal.h"
#include "agent/perm.h"
#include "app/app.h"
#include "app/panel.h"
#include "browser/ax_snapshot.h"
#include "browser/cdp_format.h"
#include "config/file_io.h"
#include "core/json.h"
#include "core/str.h"
#include "core/timer.h"
#include "imgui.h"
#include <windows.h>
#include <stdio.h>

bool g_cef_dev_input;

namespace {
struct Check {
    char dir[PATH_CAP];
    bool enabled, select, input, started, select_done;
    u32 tab;
    f64 t0, loaded_at, next;
    int resize_w, resize_h;
    bool resized;
    int step;                   // input script position (0 = not started, -1 = waiting for a reply)
    f32 tx, ty;                 // target field centre, DIP
    char stats1[160];
};
}  // namespace

static Check s_chk;

static void write_file(const char* name, const char* data, u32 len) {
    char p[PATH_CAP];
    if (path_join(p, sizeof(p), s_chk.dir, name)) file_write_atomic(p, data, len);
}

static void on_ax(void*, u32, bool ok, const char* json, u32 len) {
    write_file("axtree.json", json, len);
    if (!ok) return;
    Vec<char> out = {};
    AxSnapshotStats st;
    char err[128];
    if (ax_snapshot_build(json, len, nullptr, &out, &st, err, sizeof(err))) {
        buf_printf(&out, "\n# nodes %u, lines %u, refs %u%s\n", st.nodes, st.lines, st.refs, st.truncated ? ", truncated" : "");
        write_file("snapshot.txt", out.data, out.count);
    } else {
        write_file("snapshot.txt", err, (u32)strlen(err));
    }
    vec_free(&out);
}

static DWORD WINAPI worker(void* p) {
    const u32 tab = (u32)(uintptr_t)p;
    Vec<char> r = {}, txt = {};
    const bool ok = cdp_call_sync(tab, "Runtime.evaluate", "{\"expression\":\"document.title + ' | ' + location.protocol\",\"returnByValue\":true}", &r, 5000);
    buf_printf(&txt, "ok=%d\n%s\n", ok, r.data ? r.data : "");
    const bool bad = cdp_call_sync(tab, "No.suchMethod", nullptr, &r, 5000);
    buf_printf(&txt, "bad ok=%d\n%s\n", bad, r.data ? r.data : "");
    write_file("sync.txt", txt.data, txt.count);
    // Console + network from the ring.
    Vec<char> ev = {}, con = {};
    u64 last = 0;
    cdp_events_read(tab, 0, nullptr, &ev, &last);
    write_file("events.jsonl", ev.data, ev.count);
    NetLog* net = (NetLog*)calloc(1, sizeof(NetLog));
    for (u32 i = 0; net && i < ev.count;) {
        u32 e = i;
        while (e < ev.count && ev.data[e] != '\n') ++e;
        JsonDoc d = {};
        if (json_parse(&d, ev.data + i, e - i)) {
            const char* m = json_str(&d, json_get(&d, 0, "method"));
            // The raw params text: lines are {"seq":..,"method":"..","params":{...}}.
            const char* ps = strstr(ev.data + i, "\"params\":");
            if (ps && ps < ev.data + e) {
                ps += 9;
                const u32 plen = (u32)(ev.data + e - ps) - 1;
                if (cdp_format_console(m, ps, plen, &con)) buf_append(&con, "\n", 1);
                net_log_event(net, m, ps, plen);
            }
        }
        json_free(&d);
        i = e + 1;
    }
    write_file("console.txt", con.data, con.count);
    Vec<char> nl = {};
    if (net) net_log_format(net, false, &nl);
    write_file("network.txt", nl.data, nl.count);
    free(net);

    // An agent tab in its own project profile, created / inspected from this worker thread.
    struct Make { u32 id; char url[1024]; } mk = {};
    BrowserTabInfo first;
    if (browser_tab_info(tab, &first)) str_copy(mk.url, sizeof(mk.url), first.url);   // racy read: dev check only
    static char proj[65] = "chk-proj";
    char pv[65];
    if (GetEnvironmentVariableA("ADE_BROWSER_CHECK_PROJECT", pv, sizeof(pv))) str_copy(proj, sizeof(proj), pv[0] == '-' ? "" : pv);
    const bool ran = browser_run_on_ui([](void* u) {
        Make* m = (Make*)u;
        m->id = browser_tab_create(m->url, proj, true);
        browser_tab_set_access(m->id, PERM_FULL, nullptr, 0);      // the developer's check page may be a local file
    }, &mk, 5000);
    Vec<char> pr = {}, res = {};
    buf_printf(&pr, "run_on_ui=%d agent_tab=%u\n", ran, mk.id);
    for (int i = 0; i < 50 && mk.id; ++i) {
        const bool ok2 = cdp_call_sync(mk.id, "Runtime.evaluate", "{\"expression\":\"document.readyState+' '+location.protocol\",\"returnByValue\":true}", &res, 2000);
        if (ok2 && strstr(res.data, "complete") && !strstr(res.data, "about:")) break;
        Sleep(100);
    }
    buf_printf(&pr, "agent tab eval: %s\n", res.data ? res.data : "");
    char dir[PATH_CAP], p2[PATH_CAP];
    path_join(dir, sizeof(dir), cef_data_root(), "p-chk-proj");
    buf_printf(&pr, "profile dir exists=%d\n", path_is_dir(dir));
    if (!GetEnvironmentVariableA("ADE_BROWSER_CHECK_NOCLEAR", pv, sizeof(pv)))
        browser_run_on_ui([](void*) { browser_clear_profile(proj); }, nullptr, 5000);
    snprintf(p2, sizeof(p2), "%s.wipe", dir);
    buf_printf(&pr, "wipe marker=%d\n", path_is_file(p2));
    write_file("project.txt", pr.data, pr.count);
    vec_free(&pr);
    vec_free(&res);
    vec_free(&r);
    vec_free(&txt);
    vec_free(&ev);
    vec_free(&con);
    vec_free(&nl);
    return 0;
}

static bool reply_xy(const char* json, u32 len, int* x, int* y) {
    JsonDoc d = {};
    bool ok = json_parse(&d, json, len) && sscanf(json_str(&d, json_get(&d, json_get(&d, 0, "result"), "value")), "%d,%d", x, y) == 2;
    json_free(&d);
    return ok;
}

// Clicks the first <select> at host level (no ImGui) so its popup widget opens.
static void on_select_rect(void*, u32 tab, bool ok, const char* json, u32 len) {
    CefTab* t = cef_tab_by_id(tab);
    int x, y;
    if (!ok || !t || !reply_xy(json, len, &x, &y)) return;
    cef_mouse_event_t e = { x, y, 0 };
    t->host->send_mouse_move_event(t->host, &e, 0);
    t->host->send_mouse_click_event(t->host, &e, MBT_LEFT, 0, 1);
    t->host->send_mouse_click_event(t->host, &e, MBT_LEFT, 1, 1);
}

static void on_field_rect(void*, u32, bool ok, const char* json, u32 len) {
    int x, y;
    if (ok && reply_xy(json, len, &x, &y)) {
        s_chk.tx = (f32)x;
        s_chk.ty = (f32)y;
        s_chk.step = 1;
    } else {
        s_chk.step = 100;
    }
    app_wake();
}

static void on_input_result(void*, u32, bool, const char* json, u32 len) {
    Vec<char> out = {};
    buf_append(&out, json, len);
    buf_append(&out, "\n", 1);
    write_file("input.txt", out.data, out.count);
    vec_free(&out);
}

static const char* RECT_JS = "{\"expression\":\"(()=>{const r=document.querySelector('%s').getBoundingClientRect();"
                             "return Math.round(r.x+r.width/2)+','+Math.round(r.y+r.height/2)})()\",\"returnByValue\":true}";

// One step of the injected input script per call (ImGui queues these events for the next frame).
static void input_step(f64 now) {
    if (s_chk.step <= 0 || s_chk.step >= 100 || now < s_chk.next) {
        if (s_chk.step > 0 && s_chk.step < 100) app_wake_in(s_chk.next - now);
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    f32 vx, vy;
    cef_view_origin(&vx, &vy);
    const f32 s = cef_view_scale();
    f64 wait = 0.12;
    switch (s_chk.step) {
        case 1: io.AddMousePosEvent(vx + s_chk.tx * s, vy + s_chk.ty * s); break;
        case 2: io.AddMouseButtonEvent(0, true); break;
        case 3: io.AddMouseButtonEvent(0, false); break;
        case 4: io.AddKeyEvent(ImGuiMod_Ctrl, true); io.AddKeyEvent(ImGuiKey_LeftCtrl, true); io.AddKeyEvent(ImGuiKey_A, true); break;
        case 5: io.AddKeyEvent(ImGuiKey_A, false); io.AddKeyEvent(ImGuiKey_LeftCtrl, false); io.AddKeyEvent(ImGuiMod_Ctrl, false); break;
        case 6: io.AddInputCharactersUTF8("ada@ade.dev \xF0\x9F\x98\x80"); break;     // + an emoji (surrogate pair)
        case 7: io.AddKeyEvent(ImGuiKey_Backspace, true); break;     // removes the emoji (one character)...
        case 8: io.AddKeyEvent(ImGuiKey_Backspace, false); break;    // ...the space is trimmed by type=email
        case 9: io.AddKeyEvent(ImGuiKey_Enter, true); break;
        case 10: io.AddKeyEvent(ImGuiKey_Enter, false); break;
        case 11: io.AddMousePosEvent(vx + 200 * s, vy + 300 * s); io.AddMouseWheelEvent(0, -3); wait = 0.8; break;
        case 12:
            cdp_call(s_chk.tab, "Runtime.evaluate",
                     "{\"expression\":\"document.getElementById('out').textContent+' | scrollY='+Math.round(scrollY)+"
                     "' | focus='+document.activeElement.id+' | email='+document.getElementById('email').value\",\"returnByValue\":true}",
                     on_input_result, nullptr);
            cef_pump_stats(s_chk.stats1, sizeof(s_chk.stats1));
            wait = 4.0;     // idle period measured by the pump counters
            break;
        case 13: {
            char st2[160], out[400];
            cef_pump_stats(st2, sizeof(st2));
            const int n = snprintf(out, sizeof(out), "start of 4 s idle: %safter 4 s idle:    %s", s_chk.stats1, st2);
            write_file("pump.txt", out, (u32)n);
            s_chk.step = 100;
            return;
        }
    }
    ++s_chk.step;
    s_chk.next = now + wait;
    app_wake_in(wait);
}

APP_HOOK(cef_devcheck_init, HOOK_INIT) {
    s_chk.t0 = timer_now();
    char v[64];
    if (GetEnvironmentVariableA("ADE_BROWSER_RESIZE", v, sizeof(v)) && sscanf(v, "%dx%d", &s_chk.resize_w, &s_chk.resize_h) == 2)
        app_wake_in(1.5);
    const DWORD n = GetEnvironmentVariableA("ADE_BROWSER_CHECK", s_chk.dir, sizeof(s_chk.dir));
    s_chk.enabled = n && n < sizeof(s_chk.dir) && dir_create_all(s_chk.dir);
    s_chk.select = GetEnvironmentVariableA("ADE_BROWSER_SELECT", v, sizeof(v)) > 0;
    s_chk.input = s_chk.enabled && GetEnvironmentVariableA("ADE_BROWSER_INPUT", v, sizeof(v)) > 0;
    g_cef_dev_input = s_chk.input;
}

APP_HOOK(cef_devcheck_frame, HOOK_FRAME) {
    const f64 now = timer_now();
    if (s_chk.resize_w > 0 && !s_chk.resized) {
        if (now - s_chk.t0 >= 1.5) {
            s_chk.resized = true;
            const f32 s = app_dpi_scale();
            SetWindowPos((HWND)app_hwnd(), nullptr, 0, 0, (int)(s_chk.resize_w * s), (int)(s_chk.resize_h * s),
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        } else {
            app_wake_in(1.5 - (now - s_chk.t0));
        }
    }
    if (!s_chk.enabled || browser_state() != BROWSER_READY) return;
    if (!s_chk.tab) {
        BrowserTabInfo i;
        if (browser_tab_list(&i, 1)) s_chk.tab = i.id;
        return;
    }
    if (s_chk.started) {
        input_step(now);
        return;
    }
    BrowserTabInfo i;
    if (!browser_tab_info(s_chk.tab, &i)) return;
    if (i.loading) { s_chk.loaded_at = 0; return; }
    if (s_chk.loaded_at == 0) { s_chk.loaded_at = now; app_wake_in(0.5); return; }
    if (now - s_chk.loaded_at < 0.5) { app_wake_in(0.5); return; }
    s_chk.started = true;
    const CefTab* t = cef_tab_by_id(s_chk.tab);
    char r[128];
    const int rn = snprintf(r, sizeof(r), "accelerated=%d view=%ux%u scale=%.2f\n", t && t->accelerated, t ? t->view.w : 0,
                            t ? t->view.h : 0, cef_view_scale());
    write_file("render.txt", r, (u32)rn);
    cdp_call(s_chk.tab, "Accessibility.getFullAXTree", nullptr, on_ax, nullptr);
    HANDLE th = CreateThread(nullptr, 0, worker, (void*)(uintptr_t)s_chk.tab, 0, nullptr);
    if (th) CloseHandle(th);
    char js[400];
    if (s_chk.select && !s_chk.select_done) {
        s_chk.select_done = true;
        snprintf(js, sizeof(js), RECT_JS, "select");
        cdp_call(s_chk.tab, "Runtime.evaluate", js, on_select_rect, nullptr);
    }
    if (s_chk.input) {
        s_chk.step = -1;
        snprintf(js, sizeof(js), RECT_JS, "input[type=email]");
        cdp_call(s_chk.tab, "Runtime.evaluate", js, on_field_rect, nullptr);
    } else {
        s_chk.step = 12;            // just the idle measurement
        s_chk.next = now + 1.0;
        app_wake_in(1.0);
    }
}
