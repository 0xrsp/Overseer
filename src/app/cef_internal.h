#pragma once
// Shared state of the CEF glue (cef_*.cpp) and the Browser panel. UI thread only unless noted.
#include "app/cef_browser.h"
#include "app/cef_ref.h"
#include "include/capi/cef_browser_capi.h"
#include "include/capi/cef_client_capi.h"
#include "include/capi/cef_registration_capi.h"
#include "include/capi/cef_request_context_capi.h"
#include "include/cef_version_info.h"

struct ID3D11Texture2D;
struct ID3D11ShaderResourceView;

// A texture the panel draws (copy of CEF's shared texture, or the software buffer uploaded).
struct CefTex {
    ID3D11Texture2D* tex;
    ID3D11ShaderResourceView* srv;
    u32 w, h, format;
};

struct CefTab {
    u32 id;                         // 0 = free slot
    u32 order;                      // tab strip position (creation order)
    bool closing;                   // close_browser sent, waiting for on_before_close
    bool crashed;                   // render process gone (reload recovers)
    bool popup_shown;               // <select> popup visible
    bool accelerated;               // frames arrive as shared GPU textures (else software buffers)
    cef_browser_t* browser;         // owned reference
    cef_browser_host_t* host;       // owned reference
    int browser_id;
    cef_registration_t* devtools_reg;   // owned; releasing it removes the observer
    BrowserTabInfo info;
    CefTex view, popup;
    cef_rect_t popup_rect;          // DIP, in view coordinates
    int cursor;                     // cef_cursor_type_t
    char tooltip[512];
    char start_url[2048];           // loaded once the CDP domains are enabled (so its events are seen)
    bool reset_history;             // drop the initial about:blank entry once the start URL has loaded
    f64 last_user_input;            // timer_now() of the last panel input into this tab
    bool user_nav_pending;          // the user started a navigation from the panel
    u8 access_mode;                 // PermMode: what the agent driving it may open (browser_tab_set_access)
    u32 access_root_count;
    char access_roots[BROWSER_ACCESS_ROOTS][512];
};
// True when the tab may load `url` (its access, see browser_tab_set_access). why: the reason when not.
bool cef_tab_url_allowed(const CefTab* t, const char* url, char* why, u32 cap);

extern CefTab g_cef_tabs[BROWSER_MAX_TABS];
CefTab* cef_tab_by_id(u32 id);                       // null when closed / closing
CefTab* cef_tab_by_browser(cef_browser_t* b);        // includes closing tabs; doesn't release b
void cef_tab_on_closed(CefTab* t);                   // on_before_close: frees the slot
u32 cef_tabs_alive();                                // slots in use (closing included)
void cef_tabs_close_all();
void cef_tabs_release_contexts();                   // cef_profiles.cpp
// The project's request context (created on first use when `create`); null for "" (the global context).
// *ready: browsers can be created with it (its on_request_context_initialized ran).
cef_request_context_t* cef_profile_ctx(const char* project, bool create, bool* ready);
void cef_tab_mark_user_nav(CefTab* t);               // panel-initiated navigation on this tab
void cef_tab_open_popup(u32 opener, const char* url);   // window.open / target=_blank → new tab (deferred)
void cef_tabs_frame();                               // deferred work (popups, start-up URL)

// cef_pump.cpp
bool cef_in_pump();                                  // inside cef_do_message_loop_work (CEF callbacks)
void cef_pump_once();                                // outside callbacks only
void cef_kick();                                     // [any] run the UI-thread service soon (even when minimized)
void cef_pump_request(i64 delay_ms);                 // [any] CEF asked for work in delay_ms
void cef_pump_frame();                               // HOOK_FRAME
void cef_pump_init();
void cef_pump_shutdown();

u32 cef_pump_stats(char* out, u32 cap);              // counters, for dev checks

// cef_devcheck.cpp: scripted input checks treat the (unfocused) window as active.
extern bool g_cef_dev_input;

// cef_main.cpp: what ade.exe (CEF's bootstrap) passed to RunWinMain.
void* cef_sandbox_info();                            // for cef_initialize / cef_execute_process
const cef_version_info_t* cef_boot_version();        // the bootstrap's CEF version + sandbox hash; null = none

// cef_app.cpp
bool cef_on_ui_thread();                             // [any]
const char* cef_data_root();                         // <data dir>\browser (UTF-8)
void cef_set_unavailable(const char* why);
bool cef_context_ready();                            // on_context_initialized ran
void cef_trace(const char* line);                    // dev: ADE_BROWSER_TRACE=1 → <data>\cef_trace.txt
void cef_profiles_wipe_pending(const char* root);    // cef_tabs.cpp: deletes profiles queued by clear_profile

// View geometry (cef_render.cpp): the panel sets the view's size / position every frame it is drawn.
void cef_view_set(f32 x_px, f32 y_px, u32 w_px, u32 h_px);    // client-area pixels
f32 cef_view_scale();
void cef_view_dip(int* w, int* h);
void cef_view_origin(f32* x_px, f32* y_px);
cef_render_handler_t* cef_render_handler();          // static handler (add_ref before handing out)
void cef_tex_release(CefTex* t);
bool cef_shared_texture_failed();                    // then new tabs use the software path
extern u32 g_cef_paints, g_cef_paint_px;             // accelerated paints / dirty pixels (dev counters)

// cef_client.cpp
cef_client_t* cef_client();                          // static client (add_ref before handing out)

// cef_cdp.cpp
void cef_cdp_attach(CefTab* t);                      // observer + Runtime / Network / Page enabled
void cef_cdp_detach(CefTab* t);                      // fails pending calls of the tab, drops its ring
void cef_cdp_shutdown();
bool cef_cdp_pending();                              // calls with a callback are waiting for a reply

// cef_marshal.cpp
void cef_marshal_run();                              // runs queued UI-thread calls
void cef_marshal_shutdown();                         // fails / runs what's queued, refuses new calls

// cef_input.cpp: forwards ImGui input over the view rect (screen = client pixels) to the tab.
struct CefViewInput {
    f32 x, y, w, h;                 // view rect, client pixels
    bool hovered;                   // the view item is hovered (no popup / other window over it)
    bool focused;                   // keyboard goes to the page
};
void cef_input_frame(CefTab* t, const CefViewInput* in);
void cef_input_focus(CefTab* t, bool focused);
int cef_input_imgui_cursor(int cef_cursor);          // cef_cursor_type_t → ImGuiMouseCursor
