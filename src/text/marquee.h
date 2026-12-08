#pragma once
// Marquee timing: where a label (or strip) `over` px wider than its slot is scrolled to at a given display frame.
// Pure: the clock is a count of display refreshes, so the steps are whole pixels at an even cadence (1 px every n
// frames, or k px every frame) instead of wall-clock positions rounded to pixels, which judder.
#include "zc/types.h"

struct MarqueePos {
    i32 offset;         // whole px in [0, over]
    u32 still;          // frames the offset holds from this one on (0 while gliding: it may move next frame)
};

// Cycle: hold `hold` s at 0, glide to `over` at about `speed` px/s, hold, glide back. hz: the display refresh rate.
// The glide speed is rounded down to an even cadence of whole pixels per frame (at least 1 px every few frames).
MarqueePos marquee_at(u64 frame, i32 over, f64 hz, f64 speed, f64 hold);
