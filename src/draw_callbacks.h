#ifndef BLSE_DRAW_CALLBACKS_H
#define BLSE_DRAW_CALLBACKS_H
// Drawing for native plugins (b0.5.49): callbacks on every painted frame, just before and just
// after BLSE's HUD overlay draws (inside the overlay's paint hook, hud_overlay.cpp), and the game's
// Direct3D 9 device with its lost/reset events.
// The device: shaderapidx9.dll's CShaderAPIDX8 (CreateInterface "ShaderApi027") keeps it at +0x1C
// (code checked). Lost/reset: the material system (CreateInterface "VMaterialSystem074") calls its
// release functions before every Reset and its restore functions after (IMaterialSystem slots 118
// AddReleaseFunc and 120 AddRestoreFunc, code checked); BLSE adds one of each the first time a plugin
// asks for drawing or the device. Nothing is installed before that. See docs/plugins/drawing.md.
#include "message_bus.h"
#include <cstdint>
namespace blse {
enum DrawWhen { draw_before_overlay = 0, draw_after_overlay = 1 };
// Flags of a painted frame (the same bits as BLSE_DRAW_* in blse_api.h).
enum DrawFlag : std::uint32_t {
    draw_level = 1,    // a level runs
    draw_hud = 2,      // BLSE's overlay shows over the game
    draw_menu = 4,     // a game screen other than the console, or the game UI, is up
    draw_console = 8,  // the console is open
    draw_loading = 16, // the loading screen is up (also while it fades out)
};
struct DrawFrame {
    int when = draw_before_overlay;
    int width = 0, height = 0;
    std::uint32_t flags = 0;
    int overlay_alpha = 0; // 0..255
    void* device = nullptr;
    std::uint32_t frame = 0;
};
enum DeviceEvent { device_lost = 1, device_reset = 2 };
typedef void (*DrawCallback)(void* user, const DrawFrame& frame);
typedef void (*DeviceCallback)(void* user, int event, void* device);

// Registry (main thread). Callbacks run in the order added. Removing one while callbacks run is safe
// (it is skipped and erased afterwards). Additions wait for the next dispatch.
// add_* also starts watching the device (once).
bool add_draw_callback(Owner owner, int when, DrawCallback fn, void* user);
bool remove_draw_callback(Owner owner, int when, DrawCallback fn, void* user);
bool add_device_callback(Owner owner, DeviceCallback fn, void* user);
bool remove_device_callback(Owner owner, DeviceCallback fn, void* user);
void draw_remove_owner(Owner owner);
std::size_t draw_callback_count();   // live ones, both kinds of draw callbacks
std::size_t device_callback_count();
bool draw_callbacks_active();         // any draw callback: the overlay hook asks this every frame
bool draw_callbacks_active_phase(int when); // any live callback for a specific phase (before/after overlay)

// Runs the draw callbacks for one phase. Called by the overlay's paint hook on the main thread;
// `frame.device` is filled here. With a device: flushes the game's buffered drawing first, and saves
// the device state (a D3DSBT_ALL state block, render targets 0-3, the depth-stencil surface) before
// each callback and restores it after. Without a device (no game, an unknown shaderapidx9.dll, the
// device lost), the callbacks still run with device NULL.
void run_draw_callbacks(DrawFrame frame);

// The game's IDirect3DDevice9*, or null: unavailable (shaderapidx9.dll or MaterialSystem.dll not the
// analyzed code, so device loss could not be passed on), not created yet, or lost (between the
// material system's release and restore calls). Starts watching the device. Main thread.
void* d3d9_device();
// Why the device is unavailable ("" when it is available).
const char* d3d9_unavailable_reason();
bool d3d9_device_lost();

// An engine restart: BLSE knows a MaterialSystem.dll by its address only, and one
// loaded again at the same address would not have BLSE's release/restore functions, so plugins would
// miss device loss. Everything is checked again and, while callbacks exist, the functions are added
// again at once. If the DLL stayed, its lists then hold them twice (AddReleaseFunc at rva 0x5180 appends
// without a duplicate check): harmless, on_release/on_restore ignore a repeat call. Main thread.
void draw_callbacks_engine_restart();

// For tests: the check a device pointer must pass (its methods in executable memory; the vtable anywhere).
bool device_plausible_for_tests(void* device);
// For tests: the release/restore functions as the material system would call them.
void simulate_device_release_for_tests();
void simulate_device_restore_for_tests();

// Internal D3D9 helpers shared with the HUD overlay renderer (hud_d3d9.h).
void flush_game_drawing();
struct D3D9SavedState {
    void* block;
    void* targets[4];
    void* depth;
    bool reused;                 // `block` is BLSE's persistent one (not released on restore)
    // Vertex streams with an offset: IDirect3DStateBlock9::Capture keeps the offset the block was made
    // with (both Windows' d3d9 and DXVK), so a reused block does not put it back by itself.
    void* streams[16];
    unsigned stream_offsets[16];
    unsigned stream_strides[16];
};
bool d3d9_save_state(void* device, D3D9SavedState& saved);
void d3d9_restore_state(void* device, D3D9SavedState& saved);
// Lightweight save/restore for BLSE's own HUD pass, which never changes render targets or depth
// stencil: a reused block of just the states hud_d3d9.cpp sets (create_minimal_hud_sb), without
// per-frame SetRenderTarget flushes; a fresh D3DSBT_ALL block if that is unavailable.
bool d3d9_save_hud_state(void* device, D3D9SavedState& saved);
void d3d9_restore_hud_state(void* device, D3D9SavedState& saved);
void set_internal_device_release(void (*fn)());
}
#endif
