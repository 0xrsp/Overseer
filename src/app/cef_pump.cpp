// CEF external message pump. CEF asks for work through on_schedule_message_pump_work (any thread). Requests are
// delivered to a private message-only window as *sent* messages (SendNotifyMessageW from a worker thread): the
// main loop's PeekMessage runs them without returning them, so CEF work draws no ImGui frame, counts as no input
// and also runs while the window is minimized. Only new page pixels wake a frame (render handler → app_wake).
// Delays and a heartbeat (CEF doesn't request every piece of work it has; cefclient keeps a 33 ms fallback timer
// too) are thread-pool timers.
#include "app/cef_internal.h"
#include "app/app.h"
#include "core/timer.h"
#include "include/capi/cef_app_capi.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <windows.h>
#include <stdio.h>

constexpr UINT WM_CEF_PUMP = WM_APP + 0x3A1;
constexpr i64 NONE = INT64_MAX;

static i32 s_depth;
static bool s_repump;                           // a request arrived while CEF was running: service again
static std::atomic<i64> s_due{ NONE };          // next requested pump, timer_now µs
static std::atomic<bool> s_sent, s_alive;
static HWND s_msg_hwnd;
static PTP_TIMER s_delay_timer, s_kick_timer, s_heartbeat;
static SRWLOCK s_timer_lock = SRWLOCK_INIT;
static i64 s_delay_armed = NONE;
static f64 s_started;
static u32 s_heartbeat_ms;                      // current period (0 = stopped)
static std::atomic<u32> s_n_requests, s_n_immediate, s_n_pumps, s_n_beats, s_n_sent, s_n_frames;
static f64 s_pump_time;

u32 cef_pump_stats(char* out, u32 cap) {
    return (u32)snprintf(out, cap, "requests %u (immediate %u), pumps %u (%.0f ms), heartbeats %u, sent %u, frames %u, paints %u (%u px), heartbeat %u ms\n",
                         s_n_requests.load(), s_n_immediate.load(), s_n_pumps.load(), s_pump_time * 1000.0, s_n_beats.load(),
                         s_n_sent.load(), s_n_frames.load(), g_cef_paints, g_cef_paint_px, s_heartbeat_ms);
}

static i64 now_us() { return (i64)(timer_now() * 1e6); }
bool cef_in_pump() { return s_depth > 0; }

static void arm(PTP_TIMER t, i64 delay_us) {
    if (!t) return;
    LARGE_INTEGER li;
    li.QuadPart = -(delay_us > 0 ? delay_us * 10 : 1);     // relative, 100 ns units
    FILETIME ft = { li.LowPart, (DWORD)li.HighPart };
    SetThreadpoolTimer(t, &ft, 0, 1);
}

static void send_pump() {
    ++s_n_sent;
    SendNotifyMessageW(s_msg_hwnd, WM_CEF_PUMP, 0, 0);
}

// Any thread: run the UI-thread service soon. From the UI thread itself the message goes out through a worker
// (SendNotifyMessage to an own-thread window would run the window procedure right here).
void cef_kick() {
    if (!s_alive.load() || s_sent.exchange(true)) return;
    if (cef_on_ui_thread()) arm(s_kick_timer, 0);
    else send_pump();
}

static void CALLBACK on_kick_timer(PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) { send_pump(); }

static void CALLBACK on_delay(PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) {
    AcquireSRWLockExclusive(&s_timer_lock);
    s_delay_armed = NONE;
    ReleaseSRWLockExclusive(&s_timer_lock);
    cef_kick();
}

static void CALLBACK on_heartbeat(PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) {
    ++s_n_beats;
    i64 cur = s_due.load();
    const i64 now = now_us();
    while (now < cur && !s_due.compare_exchange_weak(cur, now)) {}
    cef_kick();
}

static void heartbeat_set(u32 ms) {
    if (ms == s_heartbeat_ms || !s_heartbeat) return;
    s_heartbeat_ms = ms;
    if (!ms) {
        SetThreadpoolTimer(s_heartbeat, nullptr, 0, 0);
        return;
    }
    LARGE_INTEGER li;
    li.QuadPart = -(i64)ms * 10000;
    FILETIME ft = { li.LowPart, (DWORD)li.HighPart };
    SetThreadpoolTimer(s_heartbeat, &ft, ms, ms / 4);
}

// 30 Hz while something is going on (loading, CDP replies awaited, the user working in the page, a browser
// closing, start-up), 2 Hz when idle. CEF's own trickle of requests (~15/s on an idle page) doesn't count.
static bool busy() {
    const f64 now = timer_now();
    if (now - s_started < 5.0 || cef_cdp_pending()) return true;
    for (const CefTab& t : g_cef_tabs)
        if (t.id && (t.info.loading || t.closing || now - t.last_user_input < 3.0)) return true;
    return false;
}

static void arm_delay(i64 due, i64 now) {
    AcquireSRWLockExclusive(&s_timer_lock);
    if (due < s_delay_armed) {
        s_delay_armed = due;
        arm(s_delay_timer, due - now);
    }
    ReleaseSRWLockExclusive(&s_timer_lock);
}

void cef_pump_request(i64 delay_ms) {
    if (delay_ms < 0) delay_ms = 0;
    if (delay_ms > 60000) delay_ms = 60000;
    const i64 now = now_us(), due = now + delay_ms * 1000;
    ++s_n_requests;
    i64 cur = s_due.load();
    while (due < cur && !s_due.compare_exchange_weak(cur, due)) {}
    if (delay_ms == 0) {
        ++s_n_immediate;
        if (s_depth) s_repump = true;   // inside the pump: serviced right after it (no message round trip)
        else cef_kick();
        return;
    }
    arm_delay(due, now);
}

void cef_pump_once() {
    if (s_depth || browser_state() != BROWSER_READY) return;
    s_due.store(NONE);
    ++s_n_pumps;
    ++s_depth;
    const f64 t0 = timer_now();
    cef_do_message_loop_work();
    s_pump_time += timer_now() - t0;
    --s_depth;
}

// UI thread, outside CEF: queued calls, due CEF work, deferred tab work.
static bool s_in_service;

static void service() {
    s_in_service = true;
    cef_marshal_run();
    if (browser_state() != BROWSER_READY) {
        heartbeat_set(0);
        s_in_service = false;
        return;
    }
    s_repump = false;
    if (s_due.load() <= now_us()) cef_pump_once();
    cef_tabs_frame();
    heartbeat_set(busy() ? 33 : 500);
    s_in_service = false;
    const i64 due = s_due.load(), now = now_us();
    if (s_repump || due <= now) {
        s_repump = false;
        cef_kick();
    } else if (due != NONE) {
        arm_delay(due, now);    // its timer may have been spent on an earlier request
    }
}

void cef_pump_frame() {
    ++s_n_frames;
    if (!s_depth && !s_in_service) service();
}

// Sent messages arrive whenever the UI thread waits inside a Win32 call (CEF peeking messages, a SendMessage in
// create_browser_sync, a modal loop, ...). Only service at the top level of the main loop; otherwise defer.
static LRESULT CALLBACK msg_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m != WM_CEF_PUMP) return DefWindowProcW(h, m, w, l);
    s_sent.store(false);
    const ImGuiContext* g = ImGui::GetCurrentContext();
    if (s_depth || s_in_service) {
        s_repump = true;            // serviced again when the current service / pump returns
    } else if (g && g->WithinFrameScope) {
        app_wake();                 // inside a frame (a panel calling CEF): the frame hook services
    } else {
        service();
    }
    return 0;
}

void cef_pump_init() {
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = msg_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ade-cef-pump";
    RegisterClassExW(&wc);
    s_msg_hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    s_delay_timer = CreateThreadpoolTimer(on_delay, nullptr, nullptr);
    s_kick_timer = CreateThreadpoolTimer(on_kick_timer, nullptr, nullptr);
    s_heartbeat = CreateThreadpoolTimer(on_heartbeat, nullptr, nullptr);
    s_alive.store(s_msg_hwnd && s_delay_timer && s_kick_timer && s_heartbeat);
    s_started = timer_now();
}

void cef_pump_shutdown() {
    s_alive.store(false);
    PTP_TIMER timers[] = { s_delay_timer, s_kick_timer, s_heartbeat };
    for (PTP_TIMER t : timers) {
        if (!t) continue;
        SetThreadpoolTimer(t, nullptr, 0, 0);
        WaitForThreadpoolTimerCallbacks(t, TRUE);
        CloseThreadpoolTimer(t);
    }
    s_delay_timer = s_kick_timer = s_heartbeat = nullptr;
    s_heartbeat_ms = 0;
    if (s_msg_hwnd) DestroyWindow(s_msg_hwnd);
    s_msg_hwnd = nullptr;
    UnregisterClassW(L"ade-cef-pump", GetModuleHandleW(nullptr));
}
