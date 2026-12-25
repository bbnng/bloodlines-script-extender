#ifndef BLSE_FX_SCREEN_H
#define BLSE_FX_SCREEN_H
// Screen overlays: full-screen materials drawn the way the game draws its Discipline looks
// (Obfuscate, Blood Shield, Auspex blur, Celerity's motion blur), at the same point of the frame and at
// full resolution: after the world and the first-person view model, under the HUD and BLSE's overlay.
//
// client.dll (analyzed build): CViewRender's view render (0x1019DBD0) draws, after the 3D view and the
// view model, the crossfade, then one of cinematic bars / motion blur / Obfuscate / Blood Shield /
// insight blur / noise, then UpdateScreenDelayTexture (0x10198720), then `call DrawRedVision`
// (0x1019E05D -> 0x1019F480, thiscall with the view setup). BLSE redirects that one call (5 bytes, the
// relative target is checked): its function draws the mods' overlays, then calls DrawRedVision.
// Each overlay is CViewRender::ScreenFeedbackOverlay (0x1019E530; thiscall, 8 stack arguments: view,
// IMaterial*, alpha 0..1, blur radius (a float in texture coordinates: the game passes 0.005 for red
// vision, 0.002 for Obfuscate and Blood Shield, 0.004 for Auspex; used only by materials with $blur),
// expand 0..1, r, g, b; ret 0x20) with the mod's material. Materials that show the screen read the
// frame-buffer copy texture 0: before drawing, BLSE copies the frame into it the way DrawRedVision does
// (frame_full: GetFullFrameFrameBufferTexture 0x10198380, a back-buffer-sized texture, copied by
// IMaterialSystem slot 61 and bound by slot 62), or binds the game's 512x512 screen-delay texture
// (frame_delay: SetScreenDelayTexture 0x10198640, refreshed at a cvar-limited rate, which Obfuscate,
// Blood Shield and Auspex use: a soft, trailing picture). The binding is put back afterwards. Materials come from IMaterialSystem::FindMaterial (MaterialSystem.dll
// "VMaterialSystem074" slot 25, name, &found, complain) with a reference held (IMaterial slots 12/13).
//
// Overlays are client-side drawing only: nothing is saved, nothing is spawned. They stay across level
// changes, loads and engine restarts (the redirect is made again in a new client.dll); they are drawn
// while a level runs. Owner-scoped ids; all owners' overlays are drawn, by `order` then by age, so two
// mods never take the screen from each other. Main thread.
#include "message_bus.h"
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
constexpr int max_screen_overlays = 16;
constexpr float max_overlay_blur = 0.05f; // texture coordinates (the game uses 0.002..0.005)
// What a material that reads the screen sees (the same numbers as BLSE_FX_FRAME_*).
enum FrameCopy { frame_none = 0, frame_full = 1, frame_delay = 2 };

struct ScreenOverlay {
    Owner owner = 0;
    std::string id;
    std::string material;       // "effects/redvision" (no "materials/", no ".vmt")
    float alpha = 1;            // 0..1
    float blur = 0;             // blur radius 0..0.05 in texture coordinates (materials with $blur)
    float expand = 0;           // 0..1: texture coordinates pulled in from the edges (a zoom)
    std::uint32_t rgb = 0xFFFFFF; // colour, 0xRRGGBB
    int frame = frame_full;     // FrameCopy: the frame copy materials that read the screen see
    int order = 0;              // -100..100: lower draws first (under the others)
    bool visible = true;
    std::uint64_t made = 0;     // creation number, for equal orders
    void* handle = nullptr;     // the IMaterial (game side)
    void* handle_module = nullptr; // the MaterialSystem.dll it came from
    bool pure_blur = false;     // VMT is a pure _rt_FullFrameFB $blur material (eligible for jitter-free D3D9 blur)
    bool no_alpha = false;      // its shader draws at full strength whatever the alpha: BLSE blends it (0.8.5)
    bool from_link = false;     // 0.7.2: received from the world process over the split link
};

enum class OverlayResult { ok, invalid, full, unavailable, no_material, no_overlay };
const char* describe(OverlayResult r);
bool valid_overlay_material(const char* name); // 1-127 of [A-Za-z0-9_/.-], no "..", no drive or leading '/'
// The shader ignores the opacity it is given (the game's RedVision, whose look has no strength).
bool ignores_alpha_vmt_text(const std::string& vmt_text);
// Whether the picture under a pure blur is held still: behind menus and in a near stop, never during play.
bool blur_holds_still(bool screen_open, bool cursor_mode, float speed);
// Pure VMT classifier for jitter-free D3D9 Kawase blur (ScreenFeedback + $blur + _rt_FullFrameFB,
// without distortion/refract/tint/additive shader parameters). Exposed for offline tests.
bool is_pure_blur_vmt_text(const std::string& vmt_text);

// Per-owner stack of D3D9 prop highlight requests (pure; tested offline). Last active owner wins.
struct PropHighlightConfig {
    Owner owner = 0;
    float intensity = 0.0f;
    std::uint32_t loot_rgb = 0xFFFFFFu;
    std::uint32_t grab_rgb = 0xFFFFFFu;
    std::string material;
    std::uint32_t flags = 0; // 0 = all, else BLSE_PROP_GLOW_* bitmask
    float pickup_intensity = -1.0f; // < 0 falls back to intensity
    std::uint32_t lock_rgb = 0xE0303Cu;
};
class PropHighlightStack {
public:
    bool set(Owner owner, float intensity, std::uint32_t loot_rgb, std::uint32_t grab_rgb, const char* material,
             std::uint32_t flags = 0, float pickup_intensity = -1.0f, std::uint32_t lock_rgb = 0u);
    void clear(Owner owner);
    const PropHighlightConfig* active() const { return list_.empty() ? nullptr : &list_.back(); }
    bool empty() const { return list_.empty(); }
private:
    std::vector<PropHighlightConfig> list_;
};

// The list (no game code; tested offline).
class ScreenOverlayList {
public:
    // Adds or changes one. The material is looked up by the caller (fills handle) when it changed.
    OverlayResult set(const ScreenOverlay& overlay, bool* material_changed = nullptr);
    bool remove(Owner owner, const char* id, ScreenOverlay* removed = nullptr);
    std::vector<ScreenOverlay> remove_owner(Owner owner);
    std::vector<ScreenOverlay> remove_from_link();
    const ScreenOverlay* find(Owner owner, const char* id) const;
    ScreenOverlay* find(Owner owner, const char* id);
    std::vector<std::string> ids(Owner owner) const;
    // Visible ones in drawing order.
    std::vector<const ScreenOverlay*> drawing_order() const;
    std::vector<ScreenOverlay>& all() { return list_; }
    std::size_t size() const { return list_.size(); }
private:
    std::vector<ScreenOverlay> list_;
    std::uint64_t next_ = 1;
};

// ---- The game (fx_screen.cpp).
// Adds or changes an overlay. material null or "": removes it. Checks the material file
// (materials/<name>.vmt) and finds it; installs the redirect at the first call.
OverlayResult screen_overlay_set(Owner owner, const char* id, const char* material, float alpha, float blur, float expand,
                                 std::uint32_t rgb, int frame, int order);
bool screen_overlay_remove(Owner owner, const char* id);
bool screen_overlay_alpha(Owner owner, const char* id, float alpha); // fades without looking the material up
std::vector<std::string> screen_overlay_ids(Owner owner);
const ScreenOverlay* screen_overlay(Owner owner, const char* id);
void screen_overlays_remove_owner(Owner owner);
bool screen_overlays_available(const char** reason = nullptr);
void screen_overlays_engine_restart(Owner python); // client.dll is new; Python's overlays end
void screen_overlays_tick();                       // installs the redirect again in a new client.dll
void init_screen_overlays_split();                 // 0.7.2: split-mode bridge wiring
void fx_screen_d3d9_release();                     // release cached D3D9 blur/glow render targets (device lost/reset/restart)
// 0.8: owner-tracked D3D9 Gaussian prop silhouette highlight (intensity & pickup_intensity <= 0 or material null/"" clears).
bool fx_prop_highlight_set(Owner owner, float intensity, std::uint32_t loot_rgb, std::uint32_t grab_rgb, const char* material,
                           std::uint32_t flags = 0, float pickup_intensity = -1.0f, std::uint32_t lock_rgb = 0u);
void fx_prop_highlight_remove_owner(Owner owner);

// Split bridge codec (0.7.2, pure; tested in unit_tests).
enum OverlayLinkOp : std::uint8_t { overlay_op_set = 0, overlay_op_alpha = 1, overlay_op_remove = 2, overlay_op_owner_gone = 3 };
struct OverlayLinkMessage {
    std::uint8_t op = overlay_op_set;
    std::string owner;
    std::string id;
    std::string material;
    float alpha = 1;
    float blur = 0;
    float expand = 0;
    std::uint32_t rgb = 0xFFFFFF;
    int frame = frame_full;
    int order = 0;
    bool visible = true;
};
std::string encode_overlay_link(const OverlayLinkMessage& m);
bool decode_overlay_link(const void* data, std::size_t size, OverlayLinkMessage& out);
}
#endif
