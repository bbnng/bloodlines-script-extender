#include "models.h"
#include "game_entities.h"
#include "game_events.h"
#include "menus.h"
#include "patch_registry.h"
#include "save_store.h"
#include "log.h"
#include "entity_data.h"
#include "appearance.h"
#include "outfits.h"
#include "split_link.h"
#include "split_bridge.h"
#include <windows.h>
#include <cctype>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace blse {
namespace {
constexpr char analyzed_profile[] = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uint32_t rva_get_model_ptr = 0x952d0, rva_get_bone_position = 0x926e0;
// push esi; mov esi,ecx; test esi,esi; push edi; jz +11h; mov ecx,[esi+26Ch]; test ecx,ecx
const unsigned char model_ptr_code[16] = {0x56, 0x8B, 0xF1, 0x85, 0xF6, 0x57, 0x74, 0x11, 0x8B, 0x8E, 0x6C, 0x02, 0x00, 0x00, 0x85, 0xC9};
// sub esp,30h; push esi; mov esi,ecx; test esi,esi; jz +11h; mov ecx,[esi+26Ch]
const unsigned char bone_position_code[16] = {0x83, 0xEC, 0x30, 0x56, 0x8B, 0xF1, 0x85, 0xF6, 0x74, 0x11, 0x8B, 0x8E, 0x6C, 0x02, 0x00, 0x00};
constexpr std::size_t scale_offset = 0x684, bones_count = 0xf0, bones_table = 0xf4, bone_size = 0xa0;
constexpr int max_bones = 256;
constexpr char animating_type[] = ".?AVCBaseAnimating@@";

typedef const void*(__fastcall* GetModelPtrFn)(const void* self, void* edx, int which);
typedef void(__fastcall* GetBonePositionFn)(const void* self, void* edx, int bone, float* origin, float* angles);
GetModelPtrFn get_model_ptr = nullptr;
GetBonePositionFn get_bone_position = nullptr;
unsigned long model_thread = 0;

bool code_matches(const void* code, const unsigned char* expected, std::size_t size) {
    __try { return std::memcmp(code, expected, size) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
const void* call_model_ptr(const void* entity) {
    __try { return get_model_ptr(entity, nullptr, -1); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool call_bone_position(const void* entity, int bone, float* origin, float* angles) {
    __try { get_bone_position(entity, nullptr, bone, origin, angles); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool read_float(const void* base, std::size_t offset, float& out) {
    __try { out = *reinterpret_cast<const float*>(static_cast<const unsigned char*>(base) + offset); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool write_float(const void* base, std::size_t offset, float value) {
    __try { *reinterpret_cast<float*>(const_cast<unsigned char*>(static_cast<const unsigned char*>(base)) + offset) = value; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool read_names(const unsigned char* hdr, std::vector<std::string>& out) {
    __try {
        const int count = *reinterpret_cast<const int*>(hdr + bones_count);
        const int table = *reinterpret_cast<const int*>(hdr + bones_table);
        if (count <= 0 || count > max_bones || table <= 0) return false;
        for (int i = 0; i < count; ++i) {
            const unsigned char* bone = hdr + table + static_cast<std::size_t>(i) * bone_size;
            const int name = *reinterpret_cast<const int*>(bone);
            const char* text = reinterpret_cast<const char*>(bone + name);
            std::size_t n = 0;
            while (n < 128 && text[n]) ++n;
            if (n == 128) return false;
            out.emplace_back(text, n);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- drawing the scale (client.dll)
// C_BaseAnimating::SetupBones (rva 0x919c0) builds the skeleton with BuildTransformations (vtable
// +0x1ec) from the entity-to-world matrix it has just made; the call at rva 0x91c5e is pointed at
// hook_build, which passes a copy of that matrix with its rotation part scaled by the entity's
// received m_flModelScale (+0x568): every bone, and so the whole model, is drawn larger or smaller
// around the entity's origin. The game's client never reads the value itself.
constexpr std::uint32_t rva_build_call = 0x91c5e;
constexpr std::size_t client_scale_offset = 0x568, slot_build_offset = 0x1ec;
// lea ecx,[esp+100h]; push eax; push ecx; mov ecx,esi; call dword ptr [edx+1ECh]
const unsigned char build_call_code[17] = {0x8D, 0x8C, 0x24, 0x00, 0x01, 0x00, 0x00, 0x50, 0x51, 0x8B, 0xCE, 0xFF, 0x92, 0xEC, 0x01, 0x00, 0x00};
constexpr std::size_t build_call_at = 11; // the call within build_call_code
typedef void(__fastcall* BuildFn)(void* self, void* edx, void* pos, void* q, const float* matrix, void* computed);

float client_scale(const void* entity) {
    __try {
        const float s = *reinterpret_cast<const float*>(static_cast<const unsigned char*>(entity) + client_scale_offset);
        return std::isfinite(s) && s >= min_model_scale && s <= max_model_scale ? s : 0.0f;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0.0f;
    }
}

void __fastcall hook_build(void* self, void*, void* pos, void* q, const float* matrix, void* computed) {
    const BuildFn original = reinterpret_cast<BuildFn>((*static_cast<void***>(self))[slot_build_offset / 4]);
    const float s = matrix ? client_scale(self) : 0.0f;
    // 0 = never set (the game's default); values near 1 are 1 (the value is sent in 8 bits).
    if (s <= 0.0f || std::fabs(s - 1.0f) < 0.02f) {
        original(self, nullptr, pos, q, matrix, computed);
    } else {
        appearance_note_scaled_bones();
        float scaled[12];
        std::memcpy(scaled, matrix, sizeof(scaled));
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 3; ++col) scaled[row * 4 + col] *= s;
        original(self, nullptr, pos, q, scaled, computed);
    }
    if (appearance_has_client_bones()) appearance_client_bones(self, computed); // b0.5.47: the bone modifiers
}

// ---- scaling more than the picture (b0.5.38 options; the picture alone stays the default)
// view: the eye height. Characters: m_vecViewOffset (+0x184, a vector; sent to the client), set
//   by the game at spawn and kept: BLSE scales the game's value and sets it again when the game
//   changes it. The player: the game's movement code sets it from the eye heights stored in the
//   CGameMovement object (64 standing, 28 ducked: floats 23..28), on the server (global at rva
//   0x938628) and in the client's copy that predicts the player's movement (rva 0x2ea5e8); BLSE
//   scales both copies, so crouching and standing keep the scaled heights.
// collision: the entity's box, CCollisionProperty at +0x270 (mins +0x274, maxs +0x280), set with
//   UTIL_SetSize (rva 0x1cf3c0, cdecl). The game sets some boxes again (the player's every frame,
//   72 or 36 high): BLSE scales the game's box after each server frame when it changed. The
//   player's own movement uses the hulls in CGameMovement (floats 5..16: standing and ducked mins
//   and maxs), scaled in both copies like the eye heights.
// hitboxes: CBaseAnimating::SetupBones (rva 0x92b50; every caller goes through the jump at rva
//   0xefed, which BLSE points at hook_server_bones) fills the bone-to-world matrices that hit
//   tests, attachments and bone positions use; BLSE scales them around the entity's origin
//   (GetAbsOrigin, vtable +0x364).
constexpr std::uint32_t rva_server_movement = 0x938628, rva_server_movement_vtable = 0x462874;
constexpr std::uint32_t rva_client_movement = 0x2ea5e8, rva_client_movement_vtable = 0x234bcc;
constexpr std::uint32_t rva_set_size = 0x1cf3c0, rva_bones_jump = 0xefed, rva_server_setup_bones = 0x92b50;
const unsigned char set_size_code[16] = {0x83, 0xEC, 0x24, 0x53, 0x8B, 0x5C, 0x24, 0x30, 0x55, 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x40, 0x8B};
constexpr std::size_t view_offset = 0x184, box_mins = 0x274, box_maxs = 0x280, slot_abs_origin = 0x364 / 4;
constexpr int hull_first = 5, hull_last = 16, eyes_first = 23, eyes_last = 28;
typedef void(__cdecl* SetSizeFn)(const void* entity, const float* mins, const float* maxs);
typedef void(__fastcall* ServerBonesFn)(void* self, void* edx, float* bone_to_world, int mask);
typedef const float*(__fastcall* AbsOriginFn)(const void* self, void* edx);
// CBaseAnimating::FlushBoneCache (rva 0x955c0, thiscall): sets the bones up again (through vtable
// slot 257, SetupBones) into the entity's bone cache, so hits test the new size from now on.
constexpr std::uint32_t rva_flush_bones = 0x955c0;
const unsigned char flush_bones_code[5] = {0xB8, 0xA0, 0x41, 0x00, 0x00}; // mov eax,41A0h (stack probe)
typedef void(__fastcall* FlushBonesFn)(const void* self, void* edx);
FlushBonesFn flush_bones = nullptr;
SetSizeFn set_size = nullptr;
ServerBonesFn server_bones = nullptr;
unsigned char* server_base = nullptr;
unsigned char* client_base = nullptr;

struct Scaled {
    std::uint32_t handle = 0;
    const void* entity = nullptr;
    float scale = 1.0f;
    unsigned parts = 0;
    bool player = false;
    bool view_known = false, box_known = false;
    float view_base[3] = {}, view_written[3] = {};
    float box_base[6] = {}, box_written[6] = {};
    float game_scale = 0.0f; // the picture's scale before BLSE first changed it (what saves hold)
};
std::vector<Scaled> scaled; // main thread

// The game's own movement values (saved before the first change), per copy.
struct Movement { unsigned char* base = nullptr; std::uint32_t rva = 0, vtable_rva = 0; float original[29] = {}; bool saved = false; };
Movement movements[2];

bool read_floats(const void* at, float* out, int n) {
    __try { std::memcpy(out, at, sizeof(float) * n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool write_floats(const void* at, const float* values, int n) {
    __try { std::memcpy(const_cast<void*>(at), values, sizeof(float) * n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_set_size(const void* entity, const float* mins, const float* maxs) {
    __try { set_size(entity, mins, maxs); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
const void* at(const void* entity, std::size_t offset) { return static_cast<const unsigned char*>(entity) + offset; }

// Sets one movement copy to the game's values times the scales (1 = the game's own).
void apply_movement_copy(Movement& m, float hull, float eyes) {
    if (!m.base) return;
    float* object = reinterpret_cast<float*>(m.base + m.rva);
    void* vtable = nullptr;
    if (!read_floats(object, reinterpret_cast<float*>(&vtable), 1) || vtable != m.base + m.vtable_rva) return; // not constructed (or not ours)
    if (!m.saved) {
        if (hull == 1.0f && eyes == 1.0f) return;
        if (!read_floats(object, m.original, 29)) return;
        m.saved = true;
    }
    float values[29];
    std::memcpy(values, m.original, sizeof(values));
    for (int i = hull_first; i <= hull_last; ++i) values[i] *= hull;
    for (int i = eyes_first; i <= eyes_last; ++i) values[i] *= eyes;
    write_floats(object + hull_first, values + hull_first, eyes_last - hull_first + 1);
}

float applied_hull = 1.0f, applied_eyes = 1.0f;
float last_sent_hull = 1.0f, last_sent_eyes = 1.0f;

void send_movement_pair(float hull, float eyes) {
    if (split_role() != split_world || !split_linked()) return;
    LinkWriter w;
    w.f32(hull);
    w.f32(eyes);
    split_bridge_send("move", w);
}

void send_movement_snapshot() {
    if (split_role() != split_world || !split_linked()) return;
    if (applied_hull != 1.0f || applied_eyes != 1.0f) send_movement_pair(applied_hull, applied_eyes);
}

void on_link_move(LinkReader& r) {
    if (split_role() != split_screen) return;
    const float hull = r.f32();
    const float eyes = r.f32();
    if (!r.ok() || !std::isfinite(hull) || !std::isfinite(eyes)) return;
    if (hull < min_model_scale || hull > max_model_scale || eyes < min_model_scale || eyes > max_model_scale) return;
    apply_movement_copy(movements[1], hull, eyes);
}

void drop_remote_movement() {
    apply_movement_copy(movements[1], 1.0f, 1.0f);
}

void register_models_bridge() {
    static bool registered = false;
    if (registered) return;
    registered = true;
    split_bridge_on("move", on_link_move);
    split_bridge_snapshot(send_movement_snapshot);
    split_bridge_on_drop(drop_remote_movement);
}

// Sets the movement copies to the game's values times the scales (1 = the game's own).
void apply_movement(float hull, float eyes) {
    for (Movement& m : movements) apply_movement_copy(m, hull, eyes);
    applied_hull = hull;
    applied_eyes = eyes;
    if (split_role() == split_world && (hull != last_sent_hull || eyes != last_sent_eyes)) {
        last_sent_hull = hull;
        last_sent_eyes = eyes;
        send_movement_pair(hull, eyes);
    }
}

bool same(const float* a, const float* b, int n) {
    for (int i = 0; i < n; ++i)
        if (a[i] != b[i]) return false;
    return true;
}

// Keeps a record's parts applied: called after it changes and after every server frame.
void apply(Scaled& r) {
    const float s = r.scale;
    if (r.parts & scale_view) {
        float v[3];
        if (r.player) {
            // The movement code sets the eye height from the scaled movement values; the current one
            // is changed once, by the ratio, when the scale changes (see set_model_scale).
        } else if (read_floats(at(r.entity, view_offset), v, 3) && (!r.view_known || !same(v, r.view_written, 3))) {
            std::memcpy(r.view_base, v, sizeof(v));
            r.view_known = true;
            for (int k = 0; k < 3; ++k) r.view_written[k] = v[k] * s;
            write_floats(at(r.entity, view_offset), r.view_written, 3);
        }
    }
    if ((r.parts & scale_collision) && set_size) {
        float box[6];
        if (read_floats(at(r.entity, box_mins), box, 3) && read_floats(at(r.entity, box_maxs), box + 3, 3) &&
            (!r.box_known || !same(box, r.box_written, 6))) {
            static int box_logs = 0; // diagnostics (b0.5.40): the game set a scaled entity's box itself
            if (r.box_known && box_logs < 30) {
                ++box_logs;
                log::writef("model scale: entity %u's box was changed by the game: maxs %.1f %.1f %.1f (BLSE had %.1f %.1f %.1f, from %.1f %.1f %.1f)",
                            r.handle & 0x1fff, box[3], box[4], box[5], r.box_written[3], r.box_written[4], r.box_written[5], r.box_base[3],
                            r.box_base[4], r.box_base[5]);
            }
            std::memcpy(r.box_base, box, sizeof(box));
            r.box_known = true;
            for (int k = 0; k < 6; ++k) r.box_written[k] = box[k] * s;
            if (r.box_written[0] > r.box_written[3] || r.box_written[1] > r.box_written[4] || r.box_written[2] > r.box_written[5]) return;
            call_set_size(r.entity, r.box_written, r.box_written + 3);
        }
    }
}

void call_flush_bones(const void* entity) {
    if (!flush_bones) return;
    __try { flush_bones(entity, nullptr); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// Puts back what a record changed for `parts`.
void undo(Scaled& r, unsigned parts) {
    if ((parts & scale_view) && !r.player && r.view_known) {
        float v[3];
        if (read_floats(at(r.entity, view_offset), v, 3) && same(v, r.view_written, 3)) write_floats(at(r.entity, view_offset), r.view_base, 3);
        r.view_known = false;
    }
    if ((parts & scale_collision) && r.box_known && set_size) {
        float box[6];
        if (read_floats(at(r.entity, box_mins), box, 3) && read_floats(at(r.entity, box_maxs), box + 3, 3)) {
            if (same(box, r.box_written, 6)) call_set_size(r.entity, r.box_base, r.box_base + 3);
            else log::writef("model scale: entity %u's box was not put back (maxs %.1f %.1f %.1f, BLSE had %.1f %.1f %.1f)", r.handle & 0x1fff,
                             box[3], box[4], box[5], r.box_written[3], r.box_written[4], r.box_written[5]);
        }
        r.box_known = false;
    }
}

// The record's entity still exists (its handle still names it).
bool record_alive(const Scaled& r) { return entity_from_handle(r.handle) == r.entity; }

const Scaled* player_record() {
    for (const Scaled& r : scaled)
        if (r.player) return &r;
    return nullptr;
}
void apply_player_movement() {
    const Scaled* p = player_record();
    apply_movement(p && (p->parts & scale_collision) ? p->scale : 1.0f, p && (p->parts & scale_view) ? p->scale : 1.0f);
}

void scale_bone_matrices(void* self, float* bones, float s) {
    __try {
        const float* o = reinterpret_cast<AbsOriginFn>((*static_cast<void***>(self))[slot_abs_origin])(self, nullptr);
        const unsigned char* hdr = static_cast<const unsigned char*>(get_model_ptr(self, nullptr, -1));
        if (!o || !hdr) return;
        const int count = *reinterpret_cast<const int*>(hdr + bones_count);
        if (count <= 0 || count > max_bones) return;
        for (int b = 0; b < count; ++b) {
            float* m = bones + b * 12;
            for (int row = 0; row < 3; ++row) {
                for (int col = 0; col < 3; ++col) m[row * 4 + col] *= s;
                m[row * 4 + 3] = o[row] + (m[row * 4 + 3] - o[row]) * s;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
void scale_bones(void* self, float* bones) {
    float s = 0;
    for (std::size_t i = 0; i < scaled.size(); ++i)
        if (scaled[i].entity == self && (scaled[i].parts & scale_hitboxes) && record_alive(scaled[i])) { s = scaled[i].scale; break; }
    if (s == 0 || s == 1.0f || !bones) return;
    scale_bone_matrices(self, bones, s);
}

void __fastcall hook_server_bones(void* self, void*, float* bone_to_world, int mask) {
    server_bones(self, nullptr, bone_to_world, mask);
    if (scaled.empty() && !appearance_has_server_bones()) return;
    if (GetCurrentThreadId() != model_thread) return;
    // b0.5.47: the bone modifiers (with `hitboxes`) first, then the whole skeleton's scale.
    if (appearance_has_server_bones()) appearance_server_bones(self, bone_to_world, mask);
    if (!scaled.empty()) scale_bones(self, bone_to_world);
}

// Points the jump to SetupBones at hook_server_bones (once per vampire.dll load).
bool install_server_bones(unsigned char* base) {
    // 0.6.3: the function the jump leads to is checked too (mov eax,2678h; call _alloca_probe;
    // push esi; mov esi,ecx; test esi,esi; push edi), not only the jump: hook_server_bones calls it.
    static const unsigned char setup_bones_code[16] = {0xB8, 0x78, 0x26, 0x00, 0x00, 0xE8, 0x96, 0xE7,
                                                       0x39, 0x00, 0x56, 0x8B, 0xF1, 0x85, 0xF6, 0x57};
    if (!code_matches(base + rva_server_setup_bones, setup_bones_code, sizeof(setup_bones_code))) return false;
    unsigned char* jump = base + rva_bones_jump;
    unsigned char expected[5] = {0xE9, 0, 0, 0, 0};
    std::int32_t rel = static_cast<std::int32_t>(rva_server_setup_bones - (rva_bones_jump + 5));
    std::memcpy(expected + 1, &rel, 4);
    server_bones = reinterpret_cast<ServerBonesFn>(base + rva_server_setup_bones);
    if (!code_matches(jump, expected, 5)) {
        std::int32_t now = 0;
        const unsigned char e9 = 0xE9;
        if (code_matches(jump, &e9, 1) && read_floats(jump + 1, reinterpret_cast<float*>(&now), 1) &&
            jump + 5 + now == reinterpret_cast<unsigned char*>(&hook_server_bones))
            return true;
        return false;
    }
    rel = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(&hook_server_bones) - reinterpret_cast<std::intptr_t>(jump + 5));
    unsigned char bytes[5] = {0xE9, 0, 0, 0, 0};
    std::memcpy(bytes + 1, &rel, 4);
    if (!write_protected(jump, bytes, 5)) return false;
    claim_internal_patch(jump, 5, PatchKind::call, "model scale hit boxes");
    return true;
}

// ---- kept scales (b0.5.39): G.blse_data["blse.scaled"], saved with the game and kept in memory
// across level changes. Entries name the map, the entity's class, name and position (noted when
// the game saves; a loaded save gives entities new indexes, b0.5.40) and its own box and eye
// height; NPCs scaled without `keep` are remembered too, only to get their own box back.
SaveStore* kept_store = nullptr;
constexpr char kept_key[] = "blse.scaled";
bool reapply_pending = false;

std::vector<KeptScale> read_kept() {
    std::string text;
    if (!kept_store || !kept_store->get_reserved(kept_key, text)) return {};
    return parse_kept(text);
}
void write_kept(const std::vector<KeptScale>& entries) {
    if (!kept_store) return;
    const std::string text = format_kept(entries);
    kept_store->set_reserved(kept_key, text.empty() ? nullptr : text.data(), text.size());
}
// The entry of entity `e` (index `index`) is replaced by the given one, or removed (parts without
// scale_keep). `r`: the entity's record, for its own box and eye height.
void update_kept(const void* e, int index, bool player, float scale, unsigned parts, const Scaled* r) {
    if (!kept_store) return;
    std::vector<KeptScale> entries = read_kept();
    const std::string map = player ? "*" : current_map();
    const std::size_t before = entries.size();
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [&](const KeptScale& k) { return k.map == map && k.index == index; }),
                  entries.end());
    // Kept (applied again), or only remembered so that a load or a return to the level puts the
    // entity's own box and eye height back: the game brings a scaled NPC's box back from a save
    // although BLSE takes it out while saving.
    const bool remembered = !player && scale != 1.0f && (parts & (scale_collision | scale_view)) && r && (r->box_known || r->view_known);
    if ((parts & scale_keep) || remembered) {
        KeptScale k;
        k.map = map;
        k.index = index;
        k.classname = entity_classname(e);
        k.name = entity_name(e);
        entity_position(static_cast<std::uint32_t>(index), k.position);
        k.scale = scale;
        k.parts = parts;
        if (r && r->box_known) { k.has_box = true; std::memcpy(k.box, r->box_base, sizeof(k.box)); }
        if (r && r->view_known) { k.has_view = true; std::memcpy(k.view, r->view_base, sizeof(k.view)); }
        entries.push_back(k);
    } else if (entries.size() == before) {
        return; // nothing changes
    }
    write_kept(entries);
}
int index_of(const void* e) {
    for (int i = 1; i < max_entities; ++i)
        if (entity_by_index(i) == e) return i;
    return -1;
}

// ---- saves
// The eye height and the box are saved with the entity; the parts are not (they end with the
// level). So while the game writes a level's state, they are taken out and put back after:
// CSaveRestore::SaveGameState (engine.dll rva 0x96470, vtable rva 0x174b3c slot 13), which both a
// saved game (SaveGameSlot) and a level transition (Host_Changelevel, before the server's
// LevelShutdown) call through the vtable. The picture's scale stays in the save, as documented.
constexpr std::uint32_t rva_save_restore_vtable = 0x174b3c, rva_save_state = 0x96470;
constexpr int slot_save_state = 13;
// sub esp,220h; push ebx; push ebp; push esi; mov ebp,ecx
const unsigned char save_state_code[11] = {0x81, 0xEC, 0x20, 0x02, 0x00, 0x00, 0x53, 0x55, 0x56, 0x8B, 0xE9};
typedef int(__fastcall* SaveStateFn)(void* self, void* edx);
SaveStateFn original_save_state = nullptr;
bool saves_clean = false; // the guard is installed

// The player's current eye height times `factor` (the movement code keeps it from then on).
void scale_player_eyes(const Scaled& r, float factor) {
    float v[3];
    if (read_floats(at(r.entity, view_offset), v, 3)) {
        v[2] *= factor;
        write_floats(at(r.entity, view_offset), v, 3);
    }
}

// Just before the game saves: kept entries of this level note where their entities are now.
void refresh_kept_positions() {
    if (!kept_store || GetCurrentThreadId() != model_thread || !world_level_running()) return;
    std::vector<KeptScale> entries = read_kept();
    bool changed = false;
    for (auto& k : entries) {
        if (k.map != current_map()) continue;
        const void* e = entity_by_index(k.index);
        float o[3];
        if (!e || entity_classname(e) != k.classname || entity_name(e) != k.name || !entity_position(static_cast<std::uint32_t>(k.index), o)) continue;
        std::memcpy(k.position, o, sizeof(o));
        changed = true;
    }
    if (changed) write_kept(entries);
}

int __fastcall hook_save_state(void* self, void*) {
    try { entity_data_before_save(); refresh_kept_positions(); appearance_before_save(); outfits_before_save(); } catch (...) {} // b0.5.40: positions to find entities again
    const bool ours = GetCurrentThreadId() == model_thread && !scaled.empty();
    if (ours) {
        for (Scaled& r : scaled) {
            if (!record_alive(r)) continue;
            undo(r, r.parts);
            if (r.player && (r.parts & scale_view) && r.scale > 0) scale_player_eyes(r, 1.0f / r.scale);
            write_float(r.entity, scale_offset, r.game_scale); // b0.5.39: saves hold the size from before
        }
    }
    const int result = original_save_state(self, nullptr);
    outfits_after_save(); // the outfit's model back on the player
    if (ours) {
        for (Scaled& r : scaled) {
            if (!record_alive(r)) continue;
            write_float(r.entity, scale_offset, r.scale);
            if (r.player && (r.parts & scale_view)) scale_player_eyes(r, r.scale);
            apply(r);
        }
    }
    return result;
}

bool install_save_guard(HMODULE engine) {
    if (!engine) return false;
    auto* base = reinterpret_cast<unsigned char*>(engine);
    void** entry = reinterpret_cast<void**>(base + rva_save_restore_vtable) + slot_save_state;
    void* now = nullptr;
    if (!read_floats(entry, reinterpret_cast<float*>(&now), 1)) return false;
    if (now == reinterpret_cast<void*>(&hook_save_state)) return true; // already in place
    if (now != base + rva_save_state || !code_matches(now, save_state_code, sizeof(save_state_code))) return false;
    original_save_state = reinterpret_cast<SaveStateFn>(now);
    void* replacement = reinterpret_cast<void*>(&hook_save_state);
    if (!write_protected(entry, &replacement, sizeof(replacement))) return false;
    claim_internal_patch(entry, sizeof(replacement), PatchKind::pointer, "model scale parts kept out of saves", &now);
    return true;
}

// The entity if it is a CBaseAnimating and its model can be read now.
const void* animating(std::uint32_t ref) {
    if (!models_available() || GetCurrentThreadId() != model_thread || !world_level_running()) return nullptr;
    const void* e = entity_from_ref(ref);
    return e && rtti_derives_from(e, animating_type) ? e : nullptr;
}
}

bool init_models(void* vampire, const char* profile, unsigned long main_thread) {
    register_models_bridge();
    get_model_ptr = nullptr;
    get_bone_position = nullptr;
    model_thread = main_thread;
    if (!vampire || !profile || std::strcmp(profile, analyzed_profile)) return false;
    auto* base = static_cast<unsigned char*>(vampire);
    const HMODULE module = static_cast<HMODULE>(vampire);
    void* model = base + rva_get_model_ptr;
    void* bone = base + rva_get_bone_position;
    if (!code_matches(model, model_ptr_code, sizeof(model_ptr_code)) || !mentions_string(model, 0x40, "CBaseAnimating::GetModelPtr", module) ||
        !code_matches(bone, bone_position_code, sizeof(bone_position_code)) || !mentions_string(bone, 0x40, "CBaseAnimating::GetBonePosition02", module))
        return false;
    get_model_ptr = reinterpret_cast<GetModelPtrFn>(model);
    get_bone_position = reinterpret_cast<GetBonePositionFn>(bone);
    // The options (b0.5.38): each part works only where its code matched.
    scaled.clear();
    applied_hull = applied_eyes = last_sent_hull = last_sent_eyes = 1.0f;
    server_base = base;
    movements[0] = Movement();
    movements[0].base = base;
    movements[0].rva = rva_server_movement;
    movements[0].vtable_rva = rva_server_movement_vtable;
    set_size = code_matches(base + rva_set_size, set_size_code, sizeof(set_size_code)) ? reinterpret_cast<SetSizeFn>(base + rva_set_size) : nullptr;
    if (!install_server_bones(base)) server_bones = nullptr;
    void* flush = base + rva_flush_bones;
    flush_bones = code_matches(flush, flush_bones_code, sizeof(flush_bones_code)) && mentions_string(flush, 0x40, "CBaseAnimating::FlushBoneCache", module)
                      ? reinterpret_cast<FlushBonesFn>(flush) : nullptr;
    saves_clean = install_save_guard(GetModuleHandleW(L"engine.dll"));
    return true;
}

unsigned scale_parts_available() {
    unsigned parts = 0;
    if (models_available() && saves_clean) parts |= scale_view;
    if (models_available() && server_bones) parts |= scale_hitboxes;
    if (models_available() && set_size && saves_clean) parts |= scale_collision;
    if (models_available() && kept_store) parts |= scale_keep;
    return parts;
}

bool models_available() { return get_model_ptr && get_bone_position; }

bool install_model_scale_drawing(void* client_dll, const char** reason) {
    register_models_bridge();
    if (reason) *reason = "";
    if (!client_dll) { if (reason) *reason = "client.dll is not loaded"; return false; }
    auto* site = static_cast<unsigned char*>(client_dll) + rva_build_call - build_call_at;
    unsigned char* call = site + build_call_at;
    // Called again at every engine start: nothing to do while the patch is in place.
    std::int32_t rel = 0;
    const unsigned char call_opcode = 0xE8;
    if (code_matches(call, &call_opcode, 1)) {
        std::memcpy(&rel, call + 1, 4);
        if (call + 5 + rel == reinterpret_cast<unsigned char*>(&hook_build)) {
            if (client_base != client_dll) { client_base = static_cast<unsigned char*>(client_dll); movements[1] = Movement(); movements[1].base = client_base; movements[1].rva = rva_client_movement; movements[1].vtable_rva = rva_client_movement_vtable; }
            return true;
        }
    }
    if (!code_matches(site, build_call_code, sizeof(build_call_code))) {
        if (reason) *reason = "the client's bone setup differs (another build or mod)";
        return false;
    }
    unsigned char bytes[6] = {0xE8, 0, 0, 0, 0, 0x90};
    rel = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(&hook_build) - reinterpret_cast<std::intptr_t>(call + 5));
    std::memcpy(bytes + 1, &rel, 4);
    if (!write_protected(call, bytes, sizeof(bytes))) { if (reason) *reason = "could not change the client's code"; return false; }
    claim_internal_patch(call, sizeof(bytes), PatchKind::call, "model scale drawing");
    client_base = static_cast<unsigned char*>(client_dll);
    movements[1] = Movement();
    movements[1].base = client_base;
    movements[1].rva = rva_client_movement;
    movements[1].vtable_rva = rva_client_movement_vtable;
    return true;
}

const void* model_entity(std::uint32_t ref) { return animating(ref); }
const void* model_header(const void* entity) { return entity && models_available() ? call_model_ptr(entity) : nullptr; }
void refresh_model_bones(const void* entity) { if (entity) call_flush_bones(entity); }

const void* entity_from_ref(std::uint32_t ref) {
    return ref < static_cast<std::uint32_t>(max_entities) ? entity_by_index(static_cast<int>(ref)) : entity_from_handle(ref);
}

bool read_bone_names(const void* studio_header, std::vector<std::string>& out) {
    out.clear();
    if (!studio_header) return false;
    if (!read_names(static_cast<const unsigned char*>(studio_header), out)) { out.clear(); return false; }
    return true;
}

bool bone_names(std::uint32_t ref, std::vector<std::string>& out) {
    out.clear();
    const void* e = animating(ref);
    return e && read_bone_names(call_model_ptr(e), out);
}

int bone_index(std::uint32_t ref, const char* name) {
    if (!name || !*name) return -1;
    std::vector<std::string> names;
    if (!bone_names(ref, names)) return -1;
    for (std::size_t i = 0; i < names.size(); ++i)
        if (_stricmp(names[i].c_str(), name) == 0) return static_cast<int>(i);
    return -1;
}

bool bone_position(std::uint32_t ref, const char* bone, float (&origin)[3], float (&angles)[3]) {
    const int index = bone_index(ref, bone);
    const void* e = index >= 0 ? animating(ref) : nullptr;
    if (!e) return false;
    float o[3] = {0, 0, 0}, a[3] = {0, 0, 0};
    if (!call_bone_position(e, index, o, a)) return false;
    for (int k = 0; k < 3; ++k) {
        if (!std::isfinite(o[k]) || !std::isfinite(a[k])) return false;
        origin[k] = o[k];
        angles[k] = a[k];
    }
    return true;
}

bool entity_box(std::uint32_t ref, float (&mins)[3], float (&maxs)[3]) {
    if (GetCurrentThreadId() != model_thread || !world_level_running()) return false;
    const void* e = entity_from_ref(ref);
    return e && read_floats(at(e, box_mins), mins, 3) && read_floats(at(e, box_maxs), maxs, 3);
}

bool model_scale(std::uint32_t ref, float& scale, unsigned* parts) {
    const void* e = animating(ref);
    float value = 0;
    if (!e || !read_float(e, scale_offset, value) || !std::isfinite(value)) return false;
    scale = value;
    if (parts) {
        *parts = 0;
        for (const Scaled& r : scaled)
            if (r.entity == e && record_alive(r)) *parts = r.parts;
    }
    return true;
}

bool set_model_scale(std::uint32_t ref, float scale, unsigned parts) {
    if (!std::isfinite(scale) || scale < min_model_scale || scale > max_model_scale) return false;
    if (parts & ~scale_parts_available()) return false;
    const void* e = animating(ref);
    float game_scale = 0.0f;
    if (!e || !read_float(e, scale_offset, game_scale) || !write_float(e, scale_offset, scale)) return false;
    // A record for a gone entity whose memory now holds this one is dropped (not undone: its
    // values were the gone entity's).
    for (std::size_t i = 0; i < scaled.size();) {
        if (scaled[i].entity == e && !record_alive(scaled[i])) {
            const bool player = scaled[i].player;
            scaled.erase(scaled.begin() + static_cast<std::ptrdiff_t>(i));
            if (player) apply_player_movement();
        } else {
            ++i;
        }
    }
    Scaled* r = nullptr;
    for (Scaled& x : scaled)
        if (x.entity == e) r = &x;
    const bool player = e == entity_by_index(1);
    const int index = ref < static_cast<std::uint32_t>(max_entities) ? static_cast<int>(ref) : index_of(e);
    if (!r) { // every scaled entity has one (b0.5.39): saves hold its size from before
        scaled.emplace_back();
        r = &scaled.back();
        r->entity = e;
        r->handle = entity_handle(e);
        r->player = player;
        r->game_scale = std::isfinite(game_scale) ? game_scale : 0.0f;
    }
    const float old_view = (r->parts & scale_view) ? r->scale : 1.0f;
    const float old_bones = (r->parts & scale_hitboxes) ? r->scale : 1.0f;
    undo(*r, r->parts & ~parts);                  // parts turned off
    if (r->scale != scale) undo(*r, r->parts & parts); // a new scale: from the game's values again
    r->scale = scale;
    r->parts = parts;
    if (player) {
        apply_player_movement();
        const float new_view = (parts & scale_view) ? scale : 1.0f;
        float v[3];
        if (new_view != old_view && read_floats(at(e, view_offset), v, 3)) { // the current eye height, by the ratio
            v[2] = v[2] / old_view * new_view;
            write_floats(at(e, view_offset), v, 3);
        }
    }
    const bool bones_changed = old_bones != ((parts & scale_hitboxes) ? scale : 1.0f);
    apply(*r);
    if (bones_changed) call_flush_bones(e); // hits (and bone_position) use the new size right away
    if (index > 0) update_kept(e, index, player, scale, parts, r); // kept, or no longer kept (b0.5.39)
    return true;
}

void models_tick() {
    if (GetCurrentThreadId() != model_thread || !world_level_running()) return;
    if (reapply_pending) {
        // Kept scales of this map's entities and the player's, once the level runs (b0.5.39).
        reapply_pending = false;
        // set_model_scale writes each applied entry again; the ones that could not be applied go.
        std::vector<std::pair<std::string, int>> failed;
        std::vector<int> taken;
        std::vector<KeptScale> entries;
        bool moved = false;
        for (KeptScale& k : read_kept()) {
            if (k.map != "*" && k.map != current_map()) { entries.push_back(k); continue; }
            // The player is index 1; other entities are found by class, name and where they were saved.
            const int index = k.map == "*" ? 1 : find_restored_entity(k.classname, k.name, k.position, taken);
            if (index < 0) { moved = true; continue; } // gone: dropped
            taken.push_back(index);
            if (index != k.index) { k.index = index; moved = true; }
            entries.push_back(k);
        }
        if (moved) write_kept(entries);
        for (const KeptScale& k : entries) {
            if (k.map != "*" && k.map != current_map()) continue;
            bool gone = false;
            for (const auto& f : failed) if (f.first == k.map && f.second == k.index) gone = true;
            if (gone) continue;
            const void* e = entity_by_index(k.index);
            float box[6] = {};
            const bool have_box = e && read_floats(at(e, box_mins), box, 3) && read_floats(at(e, box_maxs), box + 3, 3);
            static int reapply_logs = 0;
            if (reapply_logs < 30) {
                ++reapply_logs;
                log::writef("model scale: %s scale %g of %s %s (index %d); its box maxs %.1f %.1f %.1f", (k.parts & scale_keep) ? "kept" : "ended",
                            k.scale, k.classname.c_str(), k.name.c_str(), k.index, box[3], box[4], box[5]);
            }
            if (e && k.has_box && have_box && set_size && k.scale != 1.0f) {
                float scaled_box[6];
                for (int n = 0; n < 6; ++n) scaled_box[n] = k.box[n] * k.scale;
                bool already = true;
                for (int n = 0; n < 6; ++n) if (std::fabs(box[n] - scaled_box[n]) > 0.5f) already = false;
                if (already) {
                    log::writef("model scale: %s %s already had the scaled box: its own put back first", k.classname.c_str(), k.name.c_str());
                    call_set_size(e, k.box, k.box + 3);
                }
            }
            if (e && k.has_view && k.map != "*" && k.scale != 1.0f) {
                float v[3];
                if (read_floats(at(e, view_offset), v, 3) && std::fabs(v[2] - k.view[2] * k.scale) < 0.5f && std::fabs(v[2] - k.view[2]) > 0.5f)
                    write_floats(at(e, view_offset), k.view, 3);
            }
            if (!(k.parts & scale_keep)) { // only remembered: its own values are back, the entry is done
                failed.emplace_back(k.map, k.index);
                continue;
            }
            if (!set_model_scale(static_cast<std::uint32_t>(k.index), k.scale, k.parts & scale_parts_available()))
                failed.emplace_back(k.map, k.index);
        }
        if (!failed.empty()) {
            std::vector<KeptScale> now = read_kept();
            now.erase(std::remove_if(now.begin(), now.end(), [&](const KeptScale& k) {
                for (const auto& f : failed) if (f.first == k.map && f.second == k.index) return true;
                return false;
            }), now.end());
            write_kept(now);
        }
    }
    if (scaled.empty()) return;
    for (std::size_t i = 0; i < scaled.size();) {
        Scaled& r = scaled[i];
        if (!record_alive(r)) { // gone; its kept entry ends in models_entity_removed (b0.5.47: not during a load)
            const bool player = r.player;
            scaled.erase(scaled.begin() + static_cast<std::ptrdiff_t>(i));
            if (player) apply_player_movement();
            continue;
        }
        apply(r);
        ++i;
    }
}

void models_entity_removed(std::uint32_t handle) {
    if (!kept_store || GetCurrentThreadId() != model_thread || !world_level_running()) return;
    const int index = static_cast<int>(handle & 0x1fff);
    if (index <= 1) return;
    // Its kept entry would match another entity of its kind after a load.
    std::vector<KeptScale> entries = read_kept();
    const std::size_t before = entries.size();
    const std::string map = current_map();
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const KeptScale& k) { return k.map == map && k.index == index; }),
                  entries.end());
    if (entries.size() != before) write_kept(entries);
}

void models_level_changed() {
    scaled.clear();
    apply_movement(1.0f, 1.0f); // the game's own movement values (for a player BLSE had scaled)
    reapply_pending = kept_store != nullptr;
}

#ifdef BLSE_OFFLINE_TESTS
void models_test_reset_move_state() {
    register_models_bridge();
    applied_hull = applied_eyes = last_sent_hull = last_sent_eyes = 1.0f;
}
void models_test_send_move(float hull, float eyes) { apply_movement(hull, eyes); }
#endif

void set_models_store(SaveStore* store) { kept_store = store; }

std::string format_kept(const std::vector<KeptScale>& entries) {
    std::string out;
    char number[32];
    for (const auto& k : entries) {
        char where[96];
        sprintf_s(where, "%.2f %.2f %.2f\t", static_cast<double>(k.position[0]), static_cast<double>(k.position[1]), static_cast<double>(k.position[2]));
        out += k.map + '\t' + std::to_string(k.index) + '\t' + k.classname + '\t' + k.name + '\t' + where;
        sprintf_s(number, "%.9g", static_cast<double>(k.scale));
        out += number;
        out += '\t' + std::to_string(k.parts);
        char base[256];
        if (k.has_box) sprintf_s(base, "\t%.3f %.3f %.3f %.3f %.3f %.3f", k.box[0], k.box[1], k.box[2], k.box[3], k.box[4], k.box[5]);
        else strcpy_s(base, "\t-");
        out += base;
        if (k.has_view) sprintf_s(base, "\t%.3f %.3f %.3f", k.view[0], k.view[1], k.view[2]);
        else strcpy_s(base, "\t-");
        out += base;
        out += '\n';
    }
    return out;
}

std::vector<KeptScale> parse_kept(const std::string& text) {
    std::vector<KeptScale> out;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        std::string f[9];
        std::size_t from = 0;
        int n = 0;
        for (; n < 9; ++n) {
            const std::size_t tab = line.find('\t', from);
            f[n] = line.substr(from, tab == std::string::npos ? std::string::npos : tab - from);
            if (tab == std::string::npos) { ++n; break; }
            from = tab + 1;
        }
        if ((n != 7 && n != 9) || f[0].empty()) continue;
        KeptScale k;
        k.map = f[0];
        k.index = std::atoi(f[1].c_str());
        k.classname = f[2];
        k.name = f[3];
        if (sscanf_s(f[4].c_str(), "%f %f %f", &k.position[0], &k.position[1], &k.position[2]) != 3) continue;
        k.scale = static_cast<float>(std::atof(f[5].c_str()));
        k.parts = static_cast<unsigned>(std::strtoul(f[6].c_str(), nullptr, 10));
        if (n == 9) {
            k.has_box = sscanf_s(f[7].c_str(), "%f %f %f %f %f %f", &k.box[0], &k.box[1], &k.box[2], &k.box[3], &k.box[4], &k.box[5]) == 6;
            k.has_view = sscanf_s(f[8].c_str(), "%f %f %f", &k.view[0], &k.view[1], &k.view[2]) == 3;
        }
        if (k.index <= 0 || k.index >= max_entities || !(k.scale >= min_model_scale && k.scale <= max_model_scale)) continue;
        out.push_back(k);
    }
    return out;
}

unsigned parse_scale_parts(const char* text, bool& ok) {
    ok = true;
    unsigned parts = 0;
    std::string word;
    for (const char* c = text ? text : "";; ++c) {
        if (*c && *c != ' ' && *c != ',' && *c != '|' && *c != '+') { word += static_cast<char>(std::tolower(static_cast<unsigned char>(*c))); continue; }
        if (!word.empty()) {
            if (word == "view" || word == "eyes") parts |= scale_view;
            else if (word == "hitboxes") parts |= scale_hitboxes;
            else if (word == "collision") parts |= scale_collision;
            else if (word == "all") parts |= scale_body_parts;
            else if (word == "keep") parts |= scale_keep;
            else if (word != "model") ok = false;
            word.clear();
        }
        if (!*c) break;
    }
    return parts;
}

std::string scale_parts_text(unsigned parts) {
    std::string s;
    if (parts & scale_view) s += "view";
    if (parts & scale_hitboxes) s += s.empty() ? "hitboxes" : " hitboxes";
    if (parts & scale_collision) s += s.empty() ? "collision" : " collision";
    if (parts & scale_keep) s += s.empty() ? "keep" : " keep";
    return s;
}
}
