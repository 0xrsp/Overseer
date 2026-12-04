#include "core/timer.h"
#include <windows.h>

f64 timer_now() {
    static f64 inv_freq;
    if (inv_freq == 0.0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        inv_freq = 1.0 / (f64)f.QuadPart;
    }
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (f64)c.QuadPart * inv_freq;
}
