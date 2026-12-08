#include "text/marquee.h"
#include <math.h>

MarqueePos marquee_at(u64 frame, i32 over, f64 hz, f64 speed, f64 hold) {
    if (over <= 0) return { 0, 0 };
    if (!(hz >= 1.0 && hz <= 1000.0)) hz = 60.0;            // also NaN
    if (!(speed > 0.0)) speed = 1.0;
    if (!(hold >= 0.0 && hold <= 60.0)) hold = 0.0;
    // step px every n frames: k px each frame when that is at least 1 px a frame, else 1 px every n frames.
    u64 step = 1, n = 1;
    const f64 per_frame = speed / hz;
    if (per_frame >= 1.0) step = (u64)per_frame;
    else {
        const f64 frames = floor(1.0 / per_frame + 0.5);
        n = frames < 1.0 ? 1 : frames > 64.0 ? 64 : (u64)frames;
    }
    const u64 h = (u64)(hold * hz + 0.5);
    const u64 g = ((u64)over + step - 1) / step * n;        // glide frames: the last step lands on `over`
    const u64 t = frame % (2 * h + 2 * g);
    if (t < h) return { 0, (u32)(h - t) };
    if (t < h + g) {
        const u64 d = (t - h) / n * step;
        return { (i32)(d < (u64)over ? d : (u64)over), 0 };
    }
    if (t < 2 * h + g) return { over, (u32)(2 * h + g - t) };
    const u64 d = (t - 2 * h - g) / n * step;
    return { over - (i32)(d < (u64)over ? d : (u64)over), 0 };
}
