// Unit tests for marquee timing (text/marquee.h): even whole-pixel steps, holds, the full cycle.
#include "text/marquee.h"
#include "test.h"
#include <math.h>

// Steps between consecutive frames of one glide are all the same size at the same cadence.
static bool even_glide(i32 over, f64 hz, f64 speed, f64 hold, i32 want_step, u32 want_every) {
    const u64 h = (u64)(hold * hz + 0.5);
    i32 prev = marquee_at(h, over, hz, speed, hold).offset;
    u32 since = 0;
    for (u64 f = h + 1; f < h + 10000; ++f) {
        const i32 o = marquee_at(f, over, hz, speed, hold).offset;
        ++since;
        if (o == over) return true;                             // the last step may be shorter
        if (o == prev) continue;
        if (o - prev != want_step || since != want_every) return false;
        prev = o;
        since = 0;
    }
    return false;
}

TEST(test_marquee_cadence, "marquee: whole-pixel steps at an even cadence") {
    CHECK(even_glide(100, 60.0, 60.0, 0.8, 1, 1));              // 1 px every frame
    CHECK(even_glide(100, 144.0, 60.0, 0.8, 1, 2));             // 1 px every 2 frames (72 px/s)
    CHECK(even_glide(100, 60.0, 30.0, 0.8, 1, 2));
    CHECK(even_glide(100, 60.0, 130.0, 0.8, 2, 1));             // 2 px every frame
    CHECK(even_glide(7, 59.94, 45.0, 1.5, 1, 1));
}

TEST(test_marquee_cycle, "marquee: hold, glide out, hold, glide back") {
    const i32 over = 10;
    const f64 hz = 60.0, hold = 0.5;                            // 30 hold frames, 10 glide frames
    CHECK(marquee_at(0, over, hz, 60.0, hold).offset == 0);
    CHECK(marquee_at(0, over, hz, 60.0, hold).still == 30);
    CHECK(marquee_at(29, over, hz, 60.0, hold).still == 1);
    CHECK(marquee_at(35, over, hz, 60.0, hold).offset == 5);
    CHECK(marquee_at(35, over, hz, 60.0, hold).still == 0);
    CHECK(marquee_at(40, over, hz, 60.0, hold).offset == over);
    CHECK(marquee_at(40, over, hz, 60.0, hold).still == 30);
    CHECK(marquee_at(73, over, hz, 60.0, hold).offset == over - 3);
    CHECK(marquee_at(80, over, hz, 60.0, hold).offset == 0);    // next cycle
    for (u64 f = 0; f < 400; ++f) {
        const i32 o = marquee_at(f, over, hz, 60.0, hold).offset;
        CHECK(o >= 0 && o <= over);
    }
}

TEST(test_marquee_degenerate, "marquee: no overflow and bad parameters stay in range") {
    CHECK(marquee_at(123, 0, 60.0, 60.0, 1.0).offset == 0);
    CHECK(marquee_at(123, -5, 60.0, 60.0, 1.0).offset == 0);
    const f64 nan = (f64)NAN;
    for (u64 f = 0; f < 200; ++f) {
        const i32 a = marquee_at(f, 20, nan, nan, nan).offset;
        const i32 b = marquee_at(f, 20, 0.0, -1.0, -3.0).offset;
        CHECK(a >= 0 && a <= 20 && b >= 0 && b <= 20);
    }
    CHECK(marquee_at(~0ull, 1 << 30, 240.0, 1e9, 0.0).offset >= 0);
}
