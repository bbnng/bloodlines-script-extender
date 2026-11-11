#ifndef BLSE_FRAME_STATS_H
#define BLSE_FRAME_STATS_H
// Frame-rate figures (b0.5.38): measured by BLSE at the end of every frame the game draws (the HUD
// overlay's hook on the surface's FinishDrawing), so menus, the console and paused frames count too.
// The game's own limit is the `fps_max` setting (get_cvar).
namespace blse {
struct FrameStats {
    double fps = 0;        // frames a second over the last second
    double last_ms = 0;    // the last frame's time
    double average_ms = 0; // the average over the last second
    double worst_ms = 0;   // the longest frame over the last second
    int frames = 0;        // frames drawn in the last second
};
// A frame ended at `seconds` (any steadily increasing clock).
void frame_mark(double seconds);
// The QueryPerformanceCounter clock in seconds, then frame_mark.
void frame_mark_now();
// False until two frames were drawn.
bool frame_stats(FrameStats& out);
// The figures as of `now` (frames older than a second before it are left out). For tests and frame_stats.
bool frame_stats_at(double now, FrameStats& out);
void reset_frame_stats();
}
#endif
