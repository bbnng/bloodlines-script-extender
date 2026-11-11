#include "frame_stats.h"
#include <windows.h>
#include <mutex>

namespace blse {
namespace {
constexpr int capacity = 1024; // frame ends kept (enough for 1000 frames a second)
double ends[capacity];
int count = 0, next = 0;
std::mutex lock;
double now_seconds() {
    static LARGE_INTEGER frequency = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(frequency.QuadPart);
}
}

void frame_mark(double seconds) {
    std::lock_guard<std::mutex> g(lock);
    ends[next] = seconds;
    next = (next + 1) % capacity;
    if (count < capacity) ++count;
}

void frame_mark_now() { frame_mark(now_seconds()); }

bool frame_stats_at(double now, FrameStats& out) {
    std::lock_guard<std::mutex> g(lock);
    if (count < 2) return false;
    const int newest = (next + capacity - 1) % capacity;
    const int before = (next + capacity - 2) % capacity;
    FrameStats s;
    s.last_ms = (ends[newest] - ends[before]) * 1000.0;
    // Frames that ended within the second before `now` (the newest always counts).
    int n = 1;
    double oldest = ends[newest], worst = 0;
    for (int i = 1; i < count; ++i) {
        const int at = (newest + capacity - i) % capacity;
        const int later = (at + 1) % capacity;
        if (ends[at] < now - 1.0 && n > 1) break;
        const double gap = ends[later] - ends[at];
        if (gap > worst) worst = gap;
        oldest = ends[at];
        ++n;
        if (ends[at] < now - 1.0) break; // at least one interval, even after a long stall
    }
    const double span = ends[newest] - oldest;
    s.frames = n - 1;
    if (span > 0) {
        s.fps = s.frames / span;
        s.average_ms = span * 1000.0 / s.frames;
    }
    s.worst_ms = worst * 1000.0;
    out = s;
    return true;
}

bool frame_stats(FrameStats& out) { return frame_stats_at(now_seconds(), out); }

void reset_frame_stats() {
    std::lock_guard<std::mutex> g(lock);
    count = 0;
    next = 0;
}
}
