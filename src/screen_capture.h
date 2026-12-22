#ifndef BLSE_SCREEN_CAPTURE_H
#define BLSE_SCREEN_CAPTURE_H
// Screenshots from Direct3D 9 (0.8): blse_screenshot [name] saves the next finished frame as
// blse\screenshots\<name>.png (a time stamp without a name).
#include <string>
namespace blse {
void init_screen_capture(const std::wstring& blse_root, void (*log)(const char*));
bool request_screenshot(const char* name); // main thread; the frame is saved when it is finished
void screen_capture_frame_end();           // the overlay's surface FinishDrawing, after the game's
void screen_capture_reset();               // engine restart / device reset: drops stale Present hook state
} // namespace blse
#endif
