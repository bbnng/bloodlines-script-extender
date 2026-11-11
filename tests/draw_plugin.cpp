// Test fixture (b0.5.49): draw and device callbacks. Built twice: draw_plugin.dll stays loaded;
// with DRAW_DECLINE (draw_reject_plugin.dll) it adds its callbacks and then declines to load.
#include "blse_api.h"
#include <cstring>

static const BLSE_HostAPI* host = nullptr;
static int before_calls = 0, after_calls = 0, lost_calls = 0, reset_calls = 0;
static int load_checks = 0;   // bits: which load-time expectations held
static int mode = 0;          // 1: crash in the next draw callback; 2: the before callback removes the after one
static BLSE_DrawFrame last = {};
static unsigned before_frame = 0;
static void* last_device = reinterpret_cast<void*>(1);

static void BLSE_CALL on_after(const BLSE_DrawFrame* f, void* user);
static void BLSE_CALL on_before(const BLSE_DrawFrame* f, void* user) {
    if (user != &before_calls) return;
    ++before_calls;
    last = *f;
    before_frame = f->frame;
    if (mode == 1) { volatile int* p = nullptr; *p = 1; }
    if (mode == 2) { host->remove_draw_callback(host->context, BLSE_DRAW_AFTER_OVERLAY, on_after, &after_calls); mode = 0; }
}
static void BLSE_CALL on_after(const BLSE_DrawFrame* f, void* user) {
    if (user != &after_calls) return;
    ++after_calls;
    if (f->frame != before_frame || f->when != BLSE_DRAW_AFTER_OVERLAY) after_calls += 1000; // must be the same frame
}
static void BLSE_CALL on_device(int event, void* device, void*) {
    last_device = device;
    if (event == BLSE_DEVICE_LOST) ++lost_calls;
    if (event == BLSE_DEVICE_RESET) ++reset_calls;
}

extern "C" BLSE_EXPORT void __cdecl draw_plugin_counts(int* before, int* after, int* lost, int* reset) {
    *before = before_calls; *after = after_calls; *lost = lost_calls; *reset = reset_calls;
}
extern "C" BLSE_EXPORT int __cdecl draw_plugin_load_checks() { return load_checks; }
extern "C" BLSE_EXPORT void __cdecl draw_plugin_set_mode(int m) { mode = m; }
extern "C" BLSE_EXPORT void __cdecl draw_plugin_last(BLSE_DrawFrame* out) { *out = last; }

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* h) {
    if (!h || !BLSE_HOST_HAS(h, model_animations)) return 0;
    host = h;
    if (h->add_draw_callback(h->context, BLSE_DRAW_BEFORE_OVERLAY, on_before, &before_calls) == 1) load_checks |= 1;
    if (h->add_draw_callback(h->context, BLSE_DRAW_AFTER_OVERLAY, on_after, &after_calls) == 1) load_checks |= 2;
    if (h->add_draw_callback(h->context, BLSE_DRAW_BEFORE_OVERLAY, on_before, &before_calls) == 0) load_checks |= 4; // a duplicate
    if (h->add_draw_callback(h->context, 7, on_before, nullptr) == 0 && h->add_draw_callback(h->context, 0, nullptr, nullptr) == 0) load_checks |= 8;
    if (h->add_device_callback(h->context, on_device, nullptr) == 1 && h->add_device_callback(h->context, on_device, nullptr) == 0) load_checks |= 16;
    if (h->d3d9_device(h->context) == nullptr) load_checks |= 32; // no game here
    if (h->remove_draw_callback(h->context, BLSE_DRAW_AFTER_OVERLAY, on_before, &before_calls) == 0) load_checks |= 64; // not added that way
    // a button sound and model animations too: they must go with the plugin on
    // every path (declining to load, disabled, its manager destroyed).
    if (h->set_button_sound(h->context, "game_menu", "draw_test_button", "click", "ui/draw_test.wav", 1.0f, 100) == 1) load_checks |= 128;
    if (h->add_model_animations(h->context, "models/draw_test/target.mdl", "models/draw_test/anims.mdl", 0) == 1) load_checks |= 256;
    // a new item class goes when the plugin declines or its manager goes, but stays when it
    // is disabled after a crash (saves may hold its items).
    if (BLSE_HOST_HAS(h, item_classes) && h->add_item_class(h->context, "item_w_draw_test_blade", "item_w_katana") == 1) load_checks |= 512;
#ifdef DRAW_DECLINE
    return 0;
#else
    return 1;
#endif
}
