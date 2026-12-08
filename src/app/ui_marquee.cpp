// Marquee clock (ui_widgets.h): counts display refreshes (DWM) so a scrolling label steps evenly whatever the frame
// timing; the offsets themselves come from text/marquee.h.
#include "app/ui_widgets.h"
#include "text/marquee.h"
#include "zc/timer.h"
#include "zc/wake.h"
#include <windows.h>
#include <dwmapi.h>
#include <math.h>

namespace {
struct Refresh {
    u64 count;          // monotonic refresh counter
    f64 hz;
};
}

static Refresh display_refresh(f64 now) {
    DWM_TIMING_INFO ti = {};
    ti.cbSize = sizeof(ti);
    if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &ti)) && ti.rateRefresh.uiNumerator && ti.rateRefresh.uiDenominator) {
        const f64 hz = (f64)ti.rateRefresh.uiNumerator / (f64)ti.rateRefresh.uiDenominator;
        if (hz >= 1.0 && hz <= 1000.0) return { ti.cRefresh, hz };
    }
    return { (u64)(now * 60.0), 60.0 };     // no composition timing: a 60 Hz clock
}

f32 ui_marquee(UiMarquee* m, f32 over, f32 speed, f64 hold, bool frozen) {
    constexpr f64 GAP = 0.3;            // longer without a call (not drawn, window hidden): resume where it was
    constexpr f64 MAX_SLEEP = 0.2;      // holds wake at least this often, so they never look like a gap
    const f64 now = timer_now();
    const Refresh r = display_refresh(now);
    const bool fresh = m->last == 0.0 || now - m->last > GAP || r.count < m->refresh;
    const u64 passed = fresh ? 0 : r.count - m->refresh;
    m->refresh = r.count;
    m->last = now;
    if (!(over >= 0.5f)) {
        m->frames = 0;
        return 0.0f;
    }
    if (!frozen) m->frames += passed;
    const MarqueePos p = marquee_at(m->frames, (i32)ceilf(over < 1e6f ? over : 1e6f), r.hz, speed, hold);
    if (!frozen) {
        f64 wait = p.still ? (f64)p.still / r.hz - 0.002 : 0.0;     // gliding: a frame every refresh
        app_wake_in(wait < MAX_SLEEP ? wait : MAX_SLEEP);
    }
    return (f32)p.offset;
}
