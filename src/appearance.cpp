#ifndef NOMINMAX
#define NOMINMAX // std::min / std::max
#endif
#include "appearance.h"
#include "models.h"
#include "game_entities.h"
#include "game_events.h"
#include "game_files.h"
#include "entity_data.h"
#include "menus.h"
#include "patch_registry.h"
#include "save_store.h"
#include "split_link.h"
#include "split_bridge.h"
#include "log.h"
#include "inline_hook.h"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace blse {
namespace {
constexpr char analyzed_profile[] = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr float pi = 3.14159265358979f;

// studiohdr_t (both DLLs read it the same way): bones +0xf0 count, +0xf4 table (0xa0 bytes a bone:
// +0 name offset from the bone, +4 parent, +0x88 flags, the BONE_USED_BY_* bits SetupBones' mask
// selects with); flex controllers +0x160 count, +0x164 table (20 bytes: +4 name offset from the
// entry, +12 min, +16 max).
constexpr std::size_t hdr_bone_count = 0xf0, hdr_bone_table = 0xf4, bone_size = 0xa0, bone_parent = 4, bone_flags = 0x88;
constexpr std::size_t hdr_flex_count = 0x160, hdr_flex_table = 0x164, flex_size = 20, flex_name = 4, flex_min = 12, flex_max = 16;
// vampire.dll: CBaseFlex m_flexWeight, 128 normalized floats.
constexpr std::size_t flex_weights = 0x858;
constexpr char flex_type[] = ".?AVCBaseFlex@@";
// client.dll: the entity list, the model (C_BaseAnimating::GetModelPtr reads +0x6ac at rva 0x8f917),
// the bone-to-world array (BuildTransformations reads +0x6e8 at rva 0x8ff04), its size (+0x734),
// and C_BaseEntity::m_RefEHandle (+0xe4, returned by GetRefEHandle at rva 0x9f060).
constexpr std::uint32_t rva_client_list_pointer = 0x2b8e98, rva_client_list = 0x4a6da8, rva_client_model_read = 0x8f917, rva_client_bones_read = 0x8ff04;
constexpr std::size_t client_entry = 12, client_ref_handle = 0xe4, client_model = 0x6ac, client_bones = 0x6e8, client_bone_count = 0x734;
const unsigned char client_model_code[6] = {0x8B, 0x86, 0xAC, 0x06, 0x00, 0x00}; // mov eax,[esi+6ACh]
const unsigned char client_bones_code[6] = {0x8B, 0x85, 0xE8, 0x06, 0x00, 0x00}; // mov eax,[ebp+6E8h]
constexpr char kept_key[] = "blse.appearance";

unsigned long main_thread_id = 0;
bool server_ready = false;
unsigned char* client_list = nullptr;
SaveStore* store = nullptr;
bool reapply_pending = false;

struct BoneEntry { std::string bone; BoneMod mod; };
struct MaterialSwap { std::string original, replacement; unsigned options = 0; }; // original: the material's path
struct FlexHold { std::string name; float value = 0; unsigned options = 0; };
// A skeleton read from one side's model, with the entity's modifiers resolved to bone indexes.
struct Side {
    const void* hdr = nullptr;
    int count = 0;
    int parent[max_studio_bones];
    int flags[max_studio_bones];
    int mod_of[max_studio_bones]; // index into Look::bones, or -1
};
struct Look {
    std::uint32_t handle = 0;
    const void* entity = nullptr;
    bool player = false;
    bool remote = false; // 0.7.2: window process's copy of a look from the world process
    std::vector<BoneEntry> bones;
    std::vector<FlexHold> flex;
    std::vector<MaterialSwap> materials;
    const void* materials_for = nullptr;               // the client model_t the pointers were found for
    std::vector<std::pair<void*, void*>> resolved;     // IMaterial* the model uses -> its replacement (null hides)
    Side client, server; // resolved again when the model or the modifiers change
    bool hitboxes() const {
        if (remote) return false;
        for (const auto& b : bones) if (b.mod.options & bone_hitboxes) return true;
        return false;
    }
};
std::vector<Look> looks; // main thread
int hitbox_looks = 0;     // looks with a `hitboxes` modifier (the server hook's quick test)
std::vector<int> dirty_indices; // 0.7.2 (world): entity indices to sync to the window at tick end

void mark_dirty(int index) {
    if (split_role() != split_world || index <= 0 || index >= max_entities) return;
    for (int existing : dirty_indices) if (existing == index) return;
    try { dirty_indices.push_back(index); } catch (...) {}
}

void count_hitboxes() {
    hitbox_looks = 0;
    for (const Look& l : looks) if (l.hitboxes()) ++hitbox_looks;
}
void count_materials(); // below, with the material drawing
bool alive(const Look& l) { return !l.remote && entity_from_handle(l.handle) == l.entity; }
int index_of(const Look& l) { return static_cast<int>(l.handle & 0x1fff); }
bool on_main() { return GetCurrentThreadId() == main_thread_id; }

// ---- reading the game's memory (no C++ objects needing unwinding in these)
bool read_skeleton(const unsigned char* hdr, const char* const* keys, int key_count, Side& s) {
    __try {
        const int n = *reinterpret_cast<const int*>(hdr + hdr_bone_count);
        const int table = *reinterpret_cast<const int*>(hdr + hdr_bone_table);
        if (n <= 0 || n > max_studio_bones || table <= 0) return false;
        for (int b = 0; b < n; ++b) {
            const unsigned char* bone = hdr + table + static_cast<std::size_t>(b) * bone_size;
            const int p = *reinterpret_cast<const int*>(bone + bone_parent);
            s.parent[b] = p >= 0 && p < b ? p : -1;
            s.flags[b] = *reinterpret_cast<const int*>(bone + bone_flags);
            const char* name = reinterpret_cast<const char*>(bone + *reinterpret_cast<const int*>(bone));
            s.mod_of[b] = -1;
            for (int k = 0; k < key_count; ++k)
                if (_stricmp(name, keys[k]) == 0) { s.mod_of[b] = k; break; }
        }
        s.count = n;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool read_flex_names(const unsigned char* hdr, std::vector<std::string>& out) {
    __try {
        const int n = *reinterpret_cast<const int*>(hdr + hdr_flex_count);
        const int table = *reinterpret_cast<const int*>(hdr + hdr_flex_table);
        if (n <= 0 || n > max_flex_controllers || table <= 0) return false;
        for (int i = 0; i < n; ++i) {
            const unsigned char* c = hdr + table + static_cast<std::size_t>(i) * flex_size;
            const char* text = reinterpret_cast<const char*>(c + *reinterpret_cast<const int*>(c + flex_name));
            std::size_t len = 0;
            while (len < 128 && text[len]) ++len;
            if (len == 128) return false;
            out.emplace_back(text, len);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// The controller's index and range, or -1.
int find_flex(const unsigned char* hdr, const char* name, float& min, float& max) {
    __try {
        const int n = *reinterpret_cast<const int*>(hdr + hdr_flex_count);
        const int table = *reinterpret_cast<const int*>(hdr + hdr_flex_table);
        if (n <= 0 || n > max_flex_controllers || table <= 0) return -1;
        for (int i = 0; i < n; ++i) {
            const unsigned char* c = hdr + table + static_cast<std::size_t>(i) * flex_size;
            if (_stricmp(reinterpret_cast<const char*>(c + *reinterpret_cast<const int*>(c + flex_name)), name) != 0) continue;
            min = *reinterpret_cast<const float*>(c + flex_min);
            max = *reinterpret_cast<const float*>(c + flex_max);
            return std::isfinite(min) && std::isfinite(max) ? i : -1;
        }
        return -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
bool read_weight(const void* e, int i, float& w) {
    __try { w = *reinterpret_cast<const float*>(static_cast<const unsigned char*>(e) + flex_weights + 4 * i); return std::isfinite(w); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void write_weight(const void* e, int i, float w) {
    __try {
        float* at = reinterpret_cast<float*>(const_cast<unsigned char*>(static_cast<const unsigned char*>(e)) + flex_weights + 4 * i);
        if (*at != w) *at = w; // unchanged values are not sent again
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
const void* read_pointer(const void* base, std::size_t offset) {
    __try { return *reinterpret_cast<const void* const*>(static_cast<const unsigned char*>(base) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
int read_int(const void* base, std::size_t offset) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(base) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool read_bits(const void* computed, int n, bool* rebuilt) {
    __try {
        const std::uint32_t* bits = static_cast<const std::uint32_t*>(computed) + 1; // CBoneBitList: the bits from +4
        for (int b = 0; b < n; ++b) rebuilt[b] = ((bits[b >> 5] >> (b & 31)) & 1) != 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void apply_guarded(int n, const int* parent, const bool* rebuilt, const BoneMod* const* mods, float* bones) {
    __try { apply_bone_mods(n, parent, rebuilt, mods, bones); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}
bool code_matches(const void* at, const unsigned char* code, std::size_t n) {
    __try { return std::memcmp(at, code, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Resolves the modifiers to the bones of `hdr` (again only when the model or the modifiers changed).
bool resolve(Look& l, Side& s, const void* hdr) {
    if (!hdr) return false;
    if (s.hdr == hdr) return s.count > 0;
    std::vector<const char*> keys;
    keys.reserve(l.bones.size());
    for (const auto& b : l.bones) keys.push_back(b.bone.c_str());
    s.hdr = hdr;
    s.count = 0;
    return read_skeleton(static_cast<const unsigned char*>(hdr), keys.data(), static_cast<int>(keys.size()), s);
}
void forget_resolved(Look& l) { l.client.hdr = nullptr; l.server.hdr = nullptr; }

// The entity's look, made if asked; a look whose entity is gone (its memory reused) is dropped.
Look* look_of(const void* e, bool make) {
    for (std::size_t i = 0; i < looks.size();) {
        if (looks[i].remote) { ++i; continue; }
        if (looks[i].entity == e && !alive(looks[i])) {
            const int dead_idx = index_of(looks[i]);
            looks.erase(looks.begin() + static_cast<std::ptrdiff_t>(i));
            mark_dirty(dead_idx);
            count_hitboxes(); // the quick tests of the bone and draw hooks
            count_materials();
            continue;
        }
        if (looks[i].entity == e) return &looks[i];
        ++i;
    }
    if (!make) return nullptr;
    looks.emplace_back();
    Look& l = looks.back();
    l.entity = e;
    l.handle = entity_handle(e);
    l.player = e == entity_by_index(1);
    return &l;
}
void drop_if_empty(const void* e) {
    for (std::size_t i = 0; i < looks.size(); ++i)
        if (!looks[i].remote && looks[i].entity == e && looks[i].bones.empty() && looks[i].flex.empty() && looks[i].materials.empty()) {
            looks.erase(looks.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
}

// ---- kept entries
std::vector<KeptLook> read_kept() {
    std::string text;
    if (!store || !store->get_reserved(kept_key, text)) return {};
    return parse_looks(text);
}
void write_kept(const std::vector<KeptLook>& entries) {
    if (!store) return;
    const std::string text = format_looks(entries);
    store->set_reserved(kept_key, text.empty() ? nullptr : text.data(), text.size());
}
bool writing_paused = false; // while kept entries are applied again (they are already stored)
// The entity's entry of this kind and key is replaced (value non-null) or removed (null; key null:
// every entry of the kind).
void update_kept(const void* e, const char* kind, const char* key, const std::string* value) {
    if (!store || writing_paused || !e) return;
    std::vector<KeptLook> entries = read_kept();
    const bool player = e == entity_by_index(1);
    const std::string map = player ? "*" : current_map();
    const int index = player ? 1 : static_cast<int>(entity_handle(e) & 0x1fff);
    const std::size_t before = entries.size();
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const KeptLook& k) {
                      return k.map == map && k.index == index && k.kind == kind && (!key || _stricmp(k.key.c_str(), key) == 0);
                  }),
                  entries.end());
    if (value && key) {
        KeptLook k;
        k.map = map;
        k.index = index;
        k.classname = entity_classname(e);
        k.name = entity_name(e);
        entity_position(static_cast<std::uint32_t>(index), k.position);
        k.kind = kind;
        k.key = key;
        k.value = *value;
        entries.push_back(k);
    } else if (entries.size() == before) {
        return;
    }
    write_kept(entries);
}
void forget_kept_of(int index) {
    if (!store) return;
    std::vector<KeptLook> entries = read_kept();
    const std::size_t before = entries.size();
    const std::string map = current_map();
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const KeptLook& k) { return k.map == map && k.index == index; }), entries.end());
    if (entries.size() != before) write_kept(entries);
}

bool valid_text(const char* s) {
    if (!s || !*s || std::strlen(s) > 127) return false;
    for (; *s; ++s)
        if (*s == '\t' || *s == '\n' || *s == '\r') return false;
    return true;
}

// The entity's flex model (null if it has none).
const unsigned char* flex_model(const void* e) {
    if (!e || !rtti_derives_from(e, flex_type)) return nullptr;
    return static_cast<const unsigned char*>(model_header(e));
}
float normalized(float value, float min, float max) {
    const float lo = std::min(min, max), hi = std::max(min, max);
    value = std::max(lo, std::min(hi, value));
    const float w = max != min ? (value - min) / (max - min) : 0.0f;
    return std::max(0.0f, std::min(1.0f, w));
}

// Holds of one look written into the entity (after every server frame).
void write_holds(const Look& l) {
    const unsigned char* hdr = flex_model(l.entity);
    if (!hdr) return;
    for (const FlexHold& h : l.flex) {
        float min = 0, max = 1;
        const int i = find_flex(hdr, h.name.c_str(), min, max);
        if (i >= 0) write_weight(l.entity, i, normalized(h.value, min, max));
    }
}

// ---- skins, body groups, colour
constexpr std::size_t render_fx = 0x168, render_mode = 0x16c, render_color_at = 0x1a0, skin_at = 0x670, skin_from = 0x674, body_at = 0x67c;
constexpr std::size_t hdr_skin_families = 0x138, hdr_body_count = 0x140, hdr_body_table = 0x144, body_part_size = 16;
// CBaseAnimating::FadeToSkin(int) rva 0x8d6d0 (thiscall): m_nSkinCrossfade = m_nSkin; m_nSkin = n.
constexpr std::uint32_t rva_fade_to_skin = 0x8d6d0;
const unsigned char fade_to_skin_code[16] = {0x56, 0x8B, 0xF1, 0x85, 0xF6, 0x57, 0x74, 0x11, 0x8B, 0x8E, 0x6C, 0x02, 0x00, 0x00, 0x85, 0xC9};
typedef void(__fastcall* FadeToSkinFn)(const void* self, void* edx, int skin);
FadeToSkinFn fade_to_skin = nullptr;
// Entities a mod gave an alpha below 255 (handle, alpha). The game fades characters only by the
// draw blend (its skin cross-fade lowers it around the model's draw); m_clrRender's alpha alone
// does nothing for them. BLSE lowers the blend around their InternalDrawModel (hook_internal_draw).
struct FadedEntry { std::uint32_t handle = 0; int alpha = 255; bool remote = false; };
std::vector<FadedEntry> faded;
void set_faded(std::uint32_t handle, int alpha) {
    bool changed = false;
    for (auto it = faded.begin(); it != faded.end();) {
        if (!it->remote && it->handle == handle) {
            if (alpha < 255 && it->alpha == alpha) return;
            it = faded.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (alpha < 255) { faded.push_back({handle, alpha, false}); changed = true; }
    if (changed) mark_dirty(static_cast<int>(handle & 0x1fff));
}

int skin_families(const unsigned char* hdr) {
    __try { return *reinterpret_cast<const int*>(hdr + hdr_skin_families); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool write_int(const void* e, std::size_t offset, int v) {
    __try { *reinterpret_cast<int*>(const_cast<unsigned char*>(static_cast<const unsigned char*>(e)) + offset) = v; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool read_bytes(const void* e, std::size_t offset, unsigned char* out, std::size_t n) {
    __try { std::memcpy(out, static_cast<const unsigned char*>(e) + offset, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool write_bytes(const void* e, std::size_t offset, const unsigned char* in, std::size_t n) {
    __try { std::memcpy(const_cast<unsigned char*>(static_cast<const unsigned char*>(e)) + offset, in, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_fade(const void* e, int skin) {
    __try { fade_to_skin(e, nullptr, skin); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
struct BodyPart { const char* name; int count, base; };
// The model's body parts (at most `max`).
int read_body_parts(const unsigned char* hdr, BodyPart* out, int max) {
    __try {
        const int n = *reinterpret_cast<const int*>(hdr + hdr_body_count);
        const int table = *reinterpret_cast<const int*>(hdr + hdr_body_table);
        if (n <= 0 || n > max || table <= 0) return 0;
        for (int i = 0; i < n; ++i) {
            const unsigned char* p = hdr + table + static_cast<std::size_t>(i) * body_part_size;
            const char* name = reinterpret_cast<const char*>(p + *reinterpret_cast<const int*>(p));
            std::size_t len = 0;
            while (len < 64 && name[len]) ++len;
            out[i] = {len < 64 ? name : "", *reinterpret_cast<const int*>(p + 4), *reinterpret_cast<const int*>(p + 8)};
        }
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
int group_value(int body, const BodyPart& p) { return p.count > 1 && p.base > 0 ? (body / p.base) % p.count : 0; }

// The entity of a reference for colour and mode (any entity), on the main thread while a level runs.
const void* any_entity(std::uint32_t ref) {
    if (!server_ready || !on_main() || !world_level_running()) return nullptr;
    return entity_from_ref(ref);
}

bool set_skin_internal(const void* e, int skin, unsigned options) {
    const unsigned char* hdr = static_cast<const unsigned char*>(model_header(e));
    const int families = hdr ? skin_families(hdr) : -1;
    if (skin < 0 || skin > 1023 || skin >= std::max(families, 1)) return false; // no families: only skin 0
    if ((options & look_fade) && fade_to_skin) {
        if (!call_fade(e, skin)) return false;
    } else if ((read_int(e, skin_from) != -1 && !write_int(e, skin_from, -1)) || !write_int(e, skin_at, skin)) {
        // -1: no cross-fade (CBaseAnimating's constructor value; the client fades from any other)
        return false;
    }
    if (options & look_keep) {
        const std::string v = std::to_string(skin);
        update_kept(e, "skin", "skin", &v);
    } else {
        update_kept(e, "skin", nullptr, nullptr);
    }
    return true;
}

bool set_body_internal(const void* e, const char* group, int value, unsigned options) {
    const unsigned char* hdr = static_cast<const unsigned char*>(model_header(e));
    BodyPart parts[64];
    const int n = hdr ? read_body_parts(hdr, parts, 64) : 0;
    int body = read_int(e, body_at);
    for (int i = 0; i < n; ++i) {
        if (_stricmp(parts[i].name, group) != 0) continue;
        if (value < 0 || value >= std::max(parts[i].count, 1) || parts[i].base <= 0) return false;
        body += parts[i].base * (value - group_value(body, parts[i])); // the game's SetBodygroup
        if (!write_int(e, body_at, body)) return false;
        if (options & look_keep) {
            const std::string v = std::to_string(value);
            update_kept(e, "body", parts[i].name, &v);
        } else {
            update_kept(e, "body", parts[i].name, nullptr);
        }
        return true;
    }
    return false;
}

bool set_color_internal(const void* e, int r, int g, int b, int a, unsigned options) {
    unsigned char rgba[4];
    if (!read_bytes(e, render_color_at, rgba, 4)) return false;
    const int in[4] = {r, g, b, a};
    for (int k = 0; k < 4; ++k)
        if (in[k] >= 0) rgba[k] = static_cast<unsigned char>(in[k]);
    if (!write_bytes(e, render_color_at, rgba, 4)) return false;
    set_faded(entity_handle(e), rgba[3]);
    if (options & look_keep) {
        char v[48];
        sprintf_s(v, "%d %d %d %d", rgba[0], rgba[1], rgba[2], rgba[3]);
        const std::string s = v;
        update_kept(e, "color", "color", &s);
    } else {
        update_kept(e, "color", nullptr, nullptr);
    }
    return true;
}

bool set_mode_internal(const void* e, int mode, int fx, unsigned options) {
    if (mode >= 0 && !write_int(e, render_mode, mode)) return false;
    if (fx >= 0 && !write_int(e, render_fx, fx)) return false;
    if (options & look_keep) {
        char v[32];
        sprintf_s(v, "%d %d", read_int(e, render_mode), read_int(e, render_fx));
        const std::string s = v;
        update_kept(e, "mode", "mode", &s);
    } else {
        update_kept(e, "mode", nullptr, nullptr);
    }
    return true;
}

// ---- materials
// MaterialSystem.dll CMaterialSystem (CreateInterface "VMaterialSystem074"): vtable +0x64 rva 0x47f0
// FindMaterial(name, bool* found, bool complain) (thiscall): the cached material; found false for
// the error material it returns when there is none. studiorender loads a model's materials the same
// way, so the pointers are the ones its meshes draw with.
constexpr std::uint32_t rva_find_material = 0x47f0;
constexpr int slot_find_material = 0x64 / 4;
const unsigned char find_material_code[12] = {0x8B, 0x54, 0x24, 0x0C, 0x8B, 0x01, 0x56, 0x57, 0x6A, 0x00, 0x52, 0x8B};
typedef void*(__fastcall* FindMaterialFn)(void* self, void* edx, const char* name, bool* found, bool complain);
// engine.dll CModelRender (vtable rva 0x174c54): slot 2 DrawModel (9 arguments, rva 0xa6640), slot 4
// the material callback (rva 0xa5dc0: jumps to IStudioRender +0x60 through [rva 0xd63ef0]).
constexpr std::uint32_t rva_model_render_vtable = 0x174c54, rva_draw_model = 0xa6640, rva_set_callback = 0xa5dc0, rva_studio_render = 0xd63ef0;
constexpr int slot_draw_model = 2, slot_set_callback = 4;
// CStudioRender (studiorender.dll): +0x1164 the forced material, +0x1168 the callback; its vtable
// +0x5c and +0x60 set one and clear the other.
constexpr std::size_t sr_override = 0x1164, sr_callback = 0x1168;
const unsigned char sr_force_code[20] = {0x8B, 0x44, 0x24, 0x04, 0x89, 0x81, 0x64, 0x11, 0x00, 0x00, 0xC7, 0x81, 0x68, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
const unsigned char sr_callback_code[20] = {0x8B, 0x44, 0x24, 0x04, 0xC7, 0x81, 0x64, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x89, 0x81, 0x68, 0x11, 0x00, 0x00};
// client.dll C_BaseAnimating::InternalDrawModel(int flags, int) rva 0x92970 (thiscall, retn 8):
// sub esp,7Ch; push ebx; push esi. It draws the entity (renderable = entity + 4) with DrawModel.
constexpr std::uint32_t rva_internal_draw = 0x92970;
const unsigned char internal_draw_code[5] = {0x83, 0xEC, 0x7C, 0x53, 0x56};
constexpr std::size_t hdr_texture_count = 0x124, hdr_texture_table = 0x128, texture_size = 20, hdr_folder_count = 0x12c, hdr_folder_table = 0x130;

typedef int(__fastcall* DrawModelFn)(void*, void*, int, void*, int, const void*, const float*, const float*, int, int, int);
typedef void(__fastcall* SetCallbackFn)(void*, void*, void*);
typedef int(__fastcall* InternalDrawFn)(void*, void*, int, int);
void* material_system = nullptr;
DrawModelFn draw_model_original = nullptr;
SetCallbackFn set_material_callback = nullptr;
void* const* studio_render = nullptr;
int studio_render_checked = 0; // 1 its fields are the analyzed ones, -1 not
InlineHook internal_draw_hook;
bool engine_patched = false, client_hooked = false;
const unsigned char* drawing = nullptr;                         // the client entity InternalDrawModel draws
const std::vector<std::pair<void*, void*>>* swaps_now = nullptr; // for the current DrawModel call
int material_looks = 0;

void count_materials() {
    material_looks = 0;
    for (const Look& l : looks) if (!l.materials.empty()) ++material_looks;
}
void* call_find(const char* name, bool& found) {
    found = false;
    __try { return reinterpret_cast<FindMaterialFn>((*static_cast<void***>(material_system))[slot_find_material])(material_system, nullptr, name, &found, false); }
    __except (EXCEPTION_EXECUTE_HANDLER) { found = false; return nullptr; }
}
// The material by path, or null if there is no such material.
void* find_material(const std::string& path) {
    if (!material_system || path.empty()) return nullptr;
    bool found = false;
    void* m = call_find(path.c_str(), found);
    return found ? m : nullptr;
}
// A path as given: without "materials/" and ".vmt", forward slashes.
std::string material_path(const char* text) {
    std::string s = text ? text : "";
    for (char& c : s) if (c == '\\') c = '/';
    if (s.size() > 10 && _strnicmp(s.c_str(), "materials/", 10) == 0) s.erase(0, 10);
    if (s.size() > 4 && _stricmp(s.c_str() + s.size() - 4, ".vmt") == 0) s.erase(s.size() - 4);
    return s;
}
struct Textures { int count = 0, folders = 0; const char* names[256]; const char* dirs[32]; };
bool read_textures(const unsigned char* hdr, Textures& t) {
    __try {
        const int n = *reinterpret_cast<const int*>(hdr + hdr_texture_count), table = *reinterpret_cast<const int*>(hdr + hdr_texture_table);
        const int f = *reinterpret_cast<const int*>(hdr + hdr_folder_count), folders = *reinterpret_cast<const int*>(hdr + hdr_folder_table);
        if (n < 0 || n > 256 || f < 0 || f > 32 || (n && table <= 0) || (f && folders <= 0)) return false;
        for (int i = 0; i < n; ++i) {
            const unsigned char* entry = hdr + table + static_cast<std::size_t>(i) * texture_size;
            t.names[i] = reinterpret_cast<const char*>(entry + *reinterpret_cast<const int*>(entry));
            if (std::strlen(t.names[i]) > 120) return false;
        }
        for (int i = 0; i < f; ++i) {
            t.dirs[i] = reinterpret_cast<const char*>(hdr + reinterpret_cast<const int*>(hdr + folders)[i]);
            if (std::strlen(t.dirs[i]) > 120) return false;
        }
        t.count = n;
        t.folders = f;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool material_exists_on_disk(const std::string& path) {
    if (path.empty() || !game_files_available()) return false;
    unsigned char buf[1];
    unsigned total = 0;
    const std::string vmt = "materials/" + path + ".vmt";
    return read_game_file_start(vmt.c_str(), buf, 1, total) >= 0;
}
bool material_known(const std::string& path) {
    if (material_system) return find_material(path) != nullptr;
    return split_role() == split_world && material_exists_on_disk(path);
}
// The model's materials as paths (the folder each one is found in), in its order.
std::vector<std::string> materials_of(const unsigned char* hdr) {
    std::vector<std::string> out;
    Textures t;
    const bool can_check = material_system != nullptr || (split_role() == split_world && game_files_available());
    if (!hdr || !can_check || !read_textures(hdr, t)) return out;
    for (int i = 0; i < t.count; ++i) {
        for (int f = 0; f < t.folders; ++f) {
            std::string path = material_path((std::string(t.dirs[f]) + t.names[i]).c_str());
            if (!material_known(path)) continue;
            if (std::find_if(out.begin(), out.end(), [&](const std::string& s) { return _stricmp(s.c_str(), path.c_str()) == 0; }) == out.end())
                out.push_back(path);
            break;
        }
    }
    return out;
}
// A material of the model by its path or its name in the model: its path, or "".
std::string model_material(const unsigned char* hdr, const char* original) {
    const std::string wanted = material_path(original);
    if (wanted.empty()) return "";
    for (const std::string& path : materials_of(hdr)) {
        const std::size_t slash = path.rfind('/');
        const char* name = slash == std::string::npos ? path.c_str() : path.c_str() + slash + 1;
        if (_stricmp(path.c_str(), wanted.c_str()) == 0 || _stricmp(name, wanted.c_str()) == 0) return path;
    }
    return "";
}

bool set_material_internal(const void* e, const char* original, const char* replacement, unsigned options) {
    const std::string path = model_material(static_cast<const unsigned char*>(model_header(e)), original);
    if (path.empty()) return false;
    Look* l = look_of(e, replacement != nullptr);
    if (!l) return true;
    const int idx = index_of(*l);
    auto it = std::find_if(l->materials.begin(), l->materials.end(), [&](const MaterialSwap& s) { return _stricmp(s.original.c_str(), path.c_str()) == 0; });
    if (!replacement) {
        if (it != l->materials.end()) {
            const bool kept = (it->options & look_keep) != 0;
            l->materials.erase(it);
            if (kept) update_kept(e, "material", path.c_str(), nullptr);
        }
    } else {
        const std::string to = material_path(replacement);
        if (!to.empty() && !material_known(to)) { drop_if_empty(e); return false; } // loaded now, outside drawing
        if (it == l->materials.end()) l->materials.push_back({path, to, options});
        else { it->replacement = to; it->options = options; }
        if (options & look_keep) update_kept(e, "material", path.c_str(), &to);
        else update_kept(e, "material", path.c_str(), nullptr);
    }
    l->materials_for = nullptr; // found again at the next draw
    mark_dirty(idx);
    count_materials();
    drop_if_empty(e);
    return true;
}

// The look whose client entity is `entity`.
Look* look_of_client(const void* entity) {
    if (!client_list) return nullptr;
    for (Look& l : looks)
        if (!l.materials.empty() && read_pointer(client_list + static_cast<std::size_t>(index_of(l)) * client_entry, 4) == entity) return &l;
    return nullptr;
}
void resolve_materials(Look& l, const void* model) {
    if (l.materials_for == model) return;
    l.materials_for = model;
    l.resolved.clear();
    for (const MaterialSwap& s : l.materials) {
        void* from = find_material(s.original);
        if (!from) continue;
        void* to = s.replacement.empty() ? nullptr : find_material(s.replacement);
        if (to || s.replacement.empty()) l.resolved.emplace_back(from, to);
    }
}
bool studio_render_ready() {
    if (studio_render_checked) return studio_render_checked > 0;
    void* sr = studio_render ? const_cast<void*>(read_pointer(studio_render, 0)) : nullptr;
    if (!sr) return false; // not made yet: checked again later
    void** vt = static_cast<void**>(const_cast<void*>(read_pointer(sr, 0)));
    const void* force = vt ? read_pointer(vt, 0x5c) : nullptr;
    const void* callback = vt ? read_pointer(vt, 0x60) : nullptr;
    studio_render_checked = force && callback && code_matches(force, sr_force_code, sizeof(sr_force_code)) &&
                                    code_matches(callback, sr_callback_code, sizeof(sr_callback_code)) ? 1 : -1;
    if (studio_render_checked < 0) log::write("materials: studiorender.dll differs from the analyzed one; per-entity materials are off");
    return studio_render_checked > 0;
}

void* __cdecl material_callback(void* material) {
    if (swaps_now)
        for (const auto& s : *swaps_now)
            if (s.first == material) return s.second; // null: the mesh is not drawn
    return material;
}
int draw_with(void* self, int flags, void* renderable, int instance, const void* model, const float* origin, const float* angles, int skin, int body, int extra) {
    return draw_model_original(self, nullptr, flags, renderable, instance, model, origin, angles, skin, body, extra);
}
int __fastcall hook_draw_model(void* self, void*, int flags, void* renderable, int instance, const void* model, const float* origin, const float* angles,
                               int skin, int body, int extra) {
    if (material_looks > 0 && drawing && renderable == drawing + 4 && on_main() && studio_render_ready()) {
        Look* l = look_of_client(drawing);
        void* sr = l ? const_cast<void*>(read_pointer(studio_render, 0)) : nullptr;
        // Only the game's normal pass: its effect passes force a material (or set a callback) first.
        if (sr && !read_pointer(sr, sr_override) && !read_pointer(sr, sr_callback)) {
            try { resolve_materials(*l, model); } catch (...) { l->resolved.clear(); }
            if (!l->resolved.empty()) {
                swaps_now = &l->resolved;
                set_material_callback(self, nullptr, reinterpret_cast<void*>(&material_callback));
                const int r = draw_with(self, flags, renderable, instance, model, origin, angles, skin, body, extra);
                set_material_callback(self, nullptr, nullptr); // the override stays 0 as it was
                swaps_now = nullptr;
                return r;
            }
        }
    }
    return draw_with(self, flags, renderable, instance, model, origin, angles, skin, body, extra);
}
// client.dll's IVRenderView (rva 0x4a57e4): +0x18 SetBlend(float), +0x1c GetBlend(); InternalDrawModel
// reads the blend at its start (rva 0x92a00) and draws see-through itself when it is below 1.
constexpr std::uint32_t rva_render_view = 0x4a57e4;
typedef float(__fastcall* GetBlendFn)(void*, void*);
typedef void(__fastcall* SetBlendFn)(void*, void*, float);
unsigned char* draw_client = nullptr;
int faded_alpha(const void* entity) {
    if (!client_list) return -1;
    for (const auto& f : faded)
        if (read_pointer(client_list + static_cast<std::size_t>(f.handle & 0x1fff) * client_entry, 4) == entity) return f.alpha;
    return -1;
}
bool call_get_blend(void* view, float& blend) {
    __try { blend = reinterpret_cast<GetBlendFn>((*static_cast<void***>(view))[0x1c / 4])(view, nullptr); return std::isfinite(blend); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void call_set_blend(void* view, float blend) {
    __try { reinterpret_cast<SetBlendFn>((*static_cast<void***>(view))[0x18 / 4])(view, nullptr, blend); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}
int __fastcall hook_internal_draw(void* self, void* edx, int flags, int extra) {
    const unsigned char* before = drawing;
    drawing = static_cast<const unsigned char*>(self);
    void* view = nullptr;
    float blend = 1.0f;
    if (!faded.empty() && draw_client && on_main()) {
        const int alpha = faded_alpha(self);
        view = alpha >= 0 ? const_cast<void*>(read_pointer(draw_client, rva_render_view)) : nullptr;
        if (view && call_get_blend(view, blend)) call_set_blend(view, blend * static_cast<float>(alpha) / 255.0f);
        else view = nullptr;
    }
    const int r = reinterpret_cast<InternalDrawFn>(internal_draw_hook.original())(self, edx, flags, extra);
    if (view) call_set_blend(view, blend);
    drawing = before;
    return r;
}

// ---- eyes (b0.5.47): irises, glints and eyelids follow a scaled eye bone.
// studiorender.dll draws a model's eyeballs from the eye
// bone's matrix but normalizes its axes, so the iris (projected, not geometry) keeps its size in
// world units when BLSE scales the head or the whole model. Two calls in its model draw are pointed
// at BLSE, which divides by the eye bone's scale s afterwards (s = 1: nothing changes):
//   rva 0x1da9e: the eyeball's state, thiscall(CStudioRender, eyeball, state) rva 0x502c0. state
//     +4 / +0x14: the iris U / V projection rows (xyz, w = 0.5 - dot(xyz, eye origin at +0x34));
//     the eyelid flex values it writes into CStudioRender +0x84[eyeball +0x74 / +0x78] come out s
//     times too large. Eye bone: eyeball +4; bone matrices: [CStudioRender +0x5c], 0x30 bytes each.
//   rva 0x1ccda: the glint's projection, stdcall(state, u, v, out) rva 0x513f0 (ecx = CStudioRender):
//     out rows 0..3 and 4..7 the same way.
constexpr std::uint32_t rva_eyeball_call = 0x1da9e, rva_eyeball = 0x502c0, rva_glint_call = 0x1ccda, rva_glint = 0x513f0;
const unsigned char eyeball_site[19] = {0x8B, 0x90, 0xC4, 0x00, 0x00, 0x00, 0x03, 0xD3, 0x57, 0x03, 0xD0, 0x52, 0x8B, 0xCE, 0xE8, 0x1D, 0x28, 0x03, 0x00};
const unsigned char glint_site[15] = {0x8D, 0x84, 0x1A, 0x88, 0x02, 0x00, 0x00, 0x50, 0x8B, 0xCB, 0xE8, 0x11, 0x47, 0x03, 0x00};
typedef int(__fastcall* EyeballFn)(void* sr, void* edx, const void* eyeball, float* state);
typedef float*(__stdcall* GlintFn)(float* state, const float* u, const float* v, float* out);
EyeballFn eyeball_original = nullptr;
GlintFn glint_original = nullptr;
bool scaled_bones_seen = false; // true once any model scale != 1 has been built on this level

// Fast check for whether eye hooks need to inspect bone matrices at all.
bool eye_fix_needed();

// The eye bone's scale (the mean length of its matrix's axes), or 0 if it cannot be read.
// Caller must be inside an SEH __try block. Avoids std::sqrt on unit-scale bones.
float eye_scale_raw(const void* sr, const void* eyeball) {
    const int bone = *reinterpret_cast<const int*>(static_cast<const unsigned char*>(eyeball) + 4);
    const float* m = *reinterpret_cast<const float* const*>(static_cast<const unsigned char*>(sr) + 0x5c);
    if (!m || bone < 0 || bone >= max_studio_bones) return 0;
    m += bone * 12;
    const float l0 = m[0] * m[0] + m[4] * m[4] + m[8] * m[8];
    const float l1 = m[1] * m[1] + m[5] * m[5] + m[9] * m[9];
    const float l2 = m[2] * m[2] + m[6] * m[6] + m[10] * m[10];
    if (std::fabs(l0 - 1.0f) <= 0.015f && std::fabs(l1 - 1.0f) <= 0.015f && std::fabs(l2 - 1.0f) <= 0.015f)
        return 1.0f;
    const float s = (std::sqrt(l0) + std::sqrt(l1) + std::sqrt(l2)) / 3.0f;
    return std::isfinite(s) ? s : 0;
}
bool scaled_eye(float s) { return s > 0.01f && s < 100.0f && std::fabs(s - 1.0f) > 0.01f; }
// Rows of 4 (xyz, w): xyz / s, w again from the eye origin.
void unscale_rows(float* rows, int count, const float* origin, float s) {
    for (int r = 0; r < count; ++r) {
        float* row = rows + r * 4;
        for (int k = 0; k < 3; ++k) row[k] /= s;
        row[3] = 0.5f - (row[0] * origin[0] + row[1] * origin[1] + row[2] * origin[2]);
    }
}
void fix_eyeball(void* sr, const void* eyeball, float* state) {
    __try {
        const float s = eye_scale_raw(sr, eyeball);
        if (!scaled_eye(s)) return;
        unscale_rows(state + 1, 2, state + 13, s);
        float* lids = reinterpret_cast<float*>(static_cast<unsigned char*>(sr) + 0x84);
        const auto* e = static_cast<const unsigned char*>(eyeball);
        const int upper = *reinterpret_cast<const int*>(e + 0x74), lower = *reinterpret_cast<const int*>(e + 0x78);
        if (upper >= 0 && upper < 1024) lids[upper] /= s;
        if (lower >= 0 && lower < 1024 && lower != upper) lids[lower] /= s;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
int __fastcall hook_eyeball(void* sr, void* edx, const void* eyeball, float* state) {
    const int r = eyeball_original(sr, edx, eyeball, state);
    if (eye_fix_needed() && on_main()) fix_eyeball(sr, eyeball, state);
    return r;
}
void fix_glint(void* sr, float* state, float* out) {
    __try {
        const void* eyeball = *reinterpret_cast<void* const*>(state); // the state's first field (rva 0x502c0)
        const float s = eye_scale_raw(sr, eyeball);
        if (scaled_eye(s)) unscale_rows(out, 2, state + 13, s);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
float* __fastcall hook_glint(void* sr, void*, float* state, const float* u, const float* v, float* out) {
    float* r = glint_original(state, u, v, out);
    if (eye_fix_needed() && out && on_main()) fix_glint(sr, state, out);
    return r;
}
// True if the call can be redirected (or already is): the bytes before it (`site`, the call last).
bool call_site_ok(unsigned char* base, std::uint32_t call_rva, const unsigned char* site, std::size_t size, void* hook) {
    unsigned char* call = base + call_rva;
    const unsigned char e8 = 0xE8;
    if (code_matches(call, &e8, 1)) {
        std::int32_t rel = 0;
        std::memcpy(&rel, call + 1, 4);
        if (call + 5 + rel == hook) return true;
    }
    return code_matches(call - (size - 5), site, size);
}
// Points a rel32 call at `hook` after checking the bytes before it (`site`, the call last).
bool redirect_call(unsigned char* base, std::uint32_t call_rva, const unsigned char* site, std::size_t size, void* hook, void** original,
                   std::uint32_t target_rva) {
    unsigned char* call = base + call_rva;
    std::int32_t rel = 0;
    const unsigned char e8 = 0xE8;
    if (code_matches(call, &e8, 1)) {
        std::memcpy(&rel, call + 1, 4);
        if (call + 5 + rel == hook) { *original = base + target_rva; return true; } // in place
    }
    if (!code_matches(call - (size - 5), site, size)) return false;
    *original = base + target_rva;
    rel = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(hook) - reinterpret_cast<std::intptr_t>(call + 5));
    unsigned char bytes[5] = {0xE8, 0, 0, 0, 0};
    std::memcpy(bytes + 1, &rel, 4);
    if (!write_protected(call, bytes, sizeof(bytes))) return false;
    claim_internal_patch(call, sizeof(bytes), PatchKind::call, "eyes follow scaled bones");
    return true;
}

bool set_bone_internal(const void* e, const char* bone, const BoneMod& mod) {
    Look* l = look_of(e, !mod.identity());
    if (!l) return true; // nothing to remove
    const int idx = index_of(*l);
    const bool had_hitboxes = l->hitboxes();
    auto it = std::find_if(l->bones.begin(), l->bones.end(), [&](const BoneEntry& b) { return _stricmp(b.bone.c_str(), bone) == 0; });
    const bool was_kept = it != l->bones.end() && (it->mod.options & bone_keep);
    if (mod.identity()) {
        if (it != l->bones.end()) l->bones.erase(it);
    } else if (it != l->bones.end()) {
        it->mod = mod;
    } else {
        l->bones.push_back({bone, mod});
    }
    forget_resolved(*l);
    const bool hitboxes_now = l->hitboxes();
    if (mod.options & bone_keep && !mod.identity()) {
        const std::string value = format_bone_mod(mod);
        update_kept(e, "bone", bone, &value);
    } else if (was_kept) {
        update_kept(e, "bone", bone, nullptr);
    }
    mark_dirty(idx);
    count_hitboxes();
    if (had_hitboxes || hitboxes_now) refresh_model_bones(e);
    drop_if_empty(e);
    return true;
}

bool set_flex_internal(const void* e, const char* name, float value, unsigned options) {
    const unsigned char* hdr = flex_model(e);
    float min = 0, max = 1;
    const int i = hdr ? find_flex(hdr, name, min, max) : -1;
    if (i < 0) return false;
    Look* l = look_of(e, true);
    auto it = std::find_if(l->flex.begin(), l->flex.end(), [&](const FlexHold& h) { return _stricmp(h.name.c_str(), name) == 0; });
    const bool was_kept = it != l->flex.end() && (it->options & flex_keep);
    const float lo = std::min(min, max), hi = std::max(min, max);
    value = std::max(lo, std::min(hi, value));
    if (it == l->flex.end()) l->flex.push_back({name, value, options});
    else { it->value = value; it->options = options; }
    write_weight(e, i, normalized(value, min, max));
    if (options & flex_keep) {
        char text[32];
        sprintf_s(text, "%.6g", static_cast<double>(value));
        const std::string v = text;
        update_kept(e, "flex", name, &v);
    } else if (was_kept) {
        update_kept(e, "flex", name, nullptr);
    }
    return true;
}

// Kept entries of this map (and the player's) applied again, once the level runs.
int apply_logs = 0; // diagnostics (b0.5.47): the first kept entries applied after loads are logged
void reapply_kept() {
    std::vector<KeptLook> entries = read_kept();
    if (entries.empty()) return;
    // Entities are found again by class, name and where they were noted (a load gives them new
    // indexes); one lookup per entity, all of its entries follow it.
    std::vector<std::pair<int, int>> moved; // old index -> new index (-1 gone), this map
    std::vector<int> taken;
    bool changed = false;
    std::vector<KeptLook> keep;
    for (KeptLook& k : entries) {
        if (k.map != "*" && k.map != current_map()) { keep.push_back(k); continue; }
        int now = 1;
        if (k.map != "*") {
            auto m = std::find_if(moved.begin(), moved.end(), [&](const std::pair<int, int>& p) { return p.first == k.index; });
            if (m != moved.end()) now = m->second;
            else {
                now = find_restored_entity(k.classname, k.name, k.position, taken);
                moved.emplace_back(k.index, now);
                if (now >= 0) taken.push_back(now);
            }
        }
        if (now < 0) { // gone: dropped
            if (apply_logs < 30) { ++apply_logs; log::writef("appearance: kept %s %s of %s %s not found again (dropped)", k.kind.c_str(), k.key.c_str(), k.classname.c_str(), k.name.c_str()); }
            changed = true;
            continue;
        }
        if (now != k.index) { k.index = now; changed = true; }
        keep.push_back(k);
    }
    if (changed) write_kept(keep);
    writing_paused = true;
    for (const KeptLook& k : keep) {
        if (k.map != "*" && k.map != current_map()) continue;
        const bool any = k.kind == "color" || k.kind == "mode";
        const void* e = any ? any_entity(static_cast<std::uint32_t>(k.index)) : model_entity(static_cast<std::uint32_t>(k.index));
        if (apply_logs < 30) {
            ++apply_logs;
            log::writef("appearance: kept %s %s = %s applied again to %s %s (index %d)%s", k.kind.c_str(), k.key.c_str(), k.value.c_str(), k.classname.c_str(),
                        k.name.c_str(), k.index, e ? "" : ": no such entity now");
        }
        if (!e) continue;
        if (k.kind == "bone") {
            BoneMod mod;
            if (parse_bone_mod(k.value, mod) && mod.valid()) {
                mod.options &= bone_options_available() | bone_keep;
                set_bone_internal(e, k.key.c_str(), mod);
            }
        } else if (k.kind == "flex") {
            const float v = static_cast<float>(std::atof(k.value.c_str()));
            if (std::isfinite(v)) set_flex_internal(e, k.key.c_str(), v, flex_keep);
        } else if (k.kind == "skin") {
            set_skin_internal(e, std::atoi(k.value.c_str()), look_keep); // refused when the model has fewer skins now
        } else if (k.kind == "body") {
            set_body_internal(e, k.key.c_str(), std::atoi(k.value.c_str()), look_keep);
        } else if (k.kind == "color") {
            int c[4];
            if (sscanf_s(k.value.c_str(), "%d %d %d %d", &c[0], &c[1], &c[2], &c[3]) == 4 && std::all_of(c, c + 4, [](int x) { return x >= 0 && x <= 255; }))
                set_color_internal(e, c[0], c[1], c[2], c[3], look_keep);
        } else if (k.kind == "material") {
            set_material_internal(e, k.key.c_str(), k.value.c_str(), look_keep);
        } else if (k.kind == "mode") {
            int m = -1, f = -1;
            if (sscanf_s(k.value.c_str(), "%d %d", &m, &f) == 2 && m >= 0 && m <= 255 && f >= 0 && f <= 255) set_mode_internal(e, m, f, look_keep);
        }
    }
    writing_paused = false;
}

std::string word_list(unsigned options, const std::pair<unsigned, const char*>* words, std::size_t n) {
    std::string s;
    for (std::size_t i = 0; i < n; ++i)
        if (options & words[i].first) { if (!s.empty()) s += ' '; s += words[i].second; }
    return s;
}
unsigned parse_words(const char* text, const std::pair<unsigned, const char*>* words, std::size_t n, bool& ok) {
    ok = true;
    unsigned options = 0;
    std::string word;
    for (const char* c = text ? text : "";; ++c) {
        if (*c && *c != ' ' && *c != ',' && *c != '|' && *c != '+') { word += static_cast<char>(std::tolower(static_cast<unsigned char>(*c))); continue; }
        if (!word.empty()) {
            bool known = false;
            for (std::size_t i = 0; i < n; ++i)
                if (word == words[i].second) { options |= words[i].first; known = true; }
            if (!known) ok = false;
            word.clear();
        }
        if (!*c) break;
    }
    return options;
}
const std::pair<unsigned, const char*> bone_words[] = {{bone_hitboxes, "hitboxes"}, {bone_alone, "alone"}, {bone_keep, "keep"}};
const std::pair<unsigned, const char*> flex_words[] = {{flex_keep, "keep"}};
const std::pair<unsigned, const char*> look_words[] = {{look_keep, "keep"}, {look_fade, "fade"}};
}

// ---------------------------------------------------------------- pure parts
bool BoneMod::identity() const {
    for (int k = 0; k < 3; ++k)
        if (scale[k] != 1.0f || offset[k] != 0.0f || angles[k] != 0.0f) return false;
    return true;
}
bool BoneMod::valid() const {
    for (int k = 0; k < 3; ++k) {
        if (!(scale[k] >= min_bone_scale && scale[k] <= max_bone_scale)) return false;
        if (!(offset[k] >= -max_bone_offset && offset[k] <= max_bone_offset)) return false;
        if (!(angles[k] >= -360.0f && angles[k] <= 360.0f)) return false;
    }
    return true;
}

void bone_mod_matrix(const BoneMod& mod, float (&m)[12]) {
    // R as the game's AngleMatrix (pitch about y, yaw about z, roll about x), columns scaled.
    const float p = mod.angles[0] * pi / 180.0f, y = mod.angles[1] * pi / 180.0f, r = mod.angles[2] * pi / 180.0f;
    const float sp = std::sin(p), cp = std::cos(p), sy = std::sin(y), cy = std::cos(y), sr = std::sin(r), cr = std::cos(r);
    const float rot[3][3] = {{cp * cy, sr * sp * cy - cr * sy, cr * sp * cy + sr * sy},
                             {cp * sy, sr * sp * sy + cr * cy, cr * sp * sy - sr * cy},
                             {-sp, sr * cp, cr * cp}};
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) m[row * 4 + col] = rot[row][col] * mod.scale[col];
        m[row * 4 + 3] = mod.offset[row];
    }
}

void concat_matrix(const float* a, const float* b, float* out) {
    float t[12];
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 4; ++col) {
            float v = a[row * 4 + 0] * b[0 * 4 + col] + a[row * 4 + 1] * b[1 * 4 + col] + a[row * 4 + 2] * b[2 * 4 + col];
            if (col == 3) v += a[row * 4 + 3];
            t[row * 4 + col] = v;
        }
    }
    std::memcpy(out, t, sizeof(t));
}

bool invert_matrix(const float* m, float* out) {
    const double a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    const double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (!std::isfinite(det) || std::fabs(det) < 1e-12) return false;
    const double inv[9] = {(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det,
                           (f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det,
                           (d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det};
    float t[12];
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) t[row * 4 + col] = static_cast<float>(inv[row * 3 + col]);
        t[row * 4 + 3] = static_cast<float>(-(inv[row * 3 + 0] * m[3] + inv[row * 3 + 1] * m[7] + inv[row * 3 + 2] * m[11]));
    }
    std::memcpy(out, t, sizeof(t));
    return true;
}

void apply_bone_mods(int n, const int* parent, const bool* rebuilt, const BoneMod* const* mods, float* bones) {
    if (n <= 0 || n > max_studio_bones) return;
    // orig[b]: bone b as found (the game's, or final from an earlier pass); child[b]: the frame b's
    // children are concatenated with. Main thread only.
    static float orig[max_studio_bones][12], child[max_studio_bones][12];
    static bool touched[max_studio_bones]; // b or a bone above it has a modifier
    for (int b = 0; b < n; ++b) {
        float* cur = bones + b * 12;
        const int p = parent[b] >= 0 && parent[b] < b ? parent[b] : -1;
        const BoneMod* m = mods[b] && !mods[b]->identity() ? mods[b] : nullptr;
        touched[b] = m || (p >= 0 && touched[p]);
        std::memcpy(orig[b], cur, sizeof(orig[b]));
        if (!touched[b]) { std::memcpy(child[b], cur, sizeof(child[b])); continue; }
        float mm[12], t[12], out[12];
        if (m) bone_mod_matrix(*m, mm);
        const bool alone = m && (m->options & bone_alone);
        if (!rebuilt[b]) { // final already (modified when it was built)
            std::memcpy(child[b], cur, sizeof(child[b]));
            float im[12];
            if (alone && invert_matrix(mm, im)) concat_matrix(cur, im, child[b]);
            continue;
        }
        // The game concatenated b's own transform with orig[p] (its parent as it was then): the
        // same transform under the parent's frame for children.
        float inv[12];
        if (p < 0 || !touched[p] || !invert_matrix(orig[p], inv)) {
            std::memcpy(out, orig[b], sizeof(out));
        } else {
            concat_matrix(inv, orig[b], t);
            concat_matrix(child[p], t, out);
        }
        if (m) {
            if (alone) std::memcpy(child[b], out, sizeof(out));
            concat_matrix(out, mm, t);
            std::memcpy(out, t, sizeof(out));
            if (!alone) std::memcpy(child[b], out, sizeof(out));
        } else {
            std::memcpy(child[b], out, sizeof(out));
        }
        std::memcpy(cur, out, sizeof(out));
    }
}

std::string format_bone_mod(const BoneMod& m) {
    char text[256];
    sprintf_s(text, "%.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %u", m.scale[0], m.scale[1], m.scale[2], m.offset[0], m.offset[1], m.offset[2],
              m.angles[0], m.angles[1], m.angles[2], m.options);
    return text;
}
bool parse_bone_mod(const std::string& text, BoneMod& out) {
    BoneMod m;
    if (sscanf_s(text.c_str(), "%f %f %f %f %f %f %f %f %f %u", &m.scale[0], &m.scale[1], &m.scale[2], &m.offset[0], &m.offset[1], &m.offset[2],
                 &m.angles[0], &m.angles[1], &m.angles[2], &m.options) != 10)
        return false;
    m.options &= bone_hitboxes | bone_keep | bone_alone;
    out = m;
    return true;
}

std::string format_looks(const std::vector<KeptLook>& entries) {
    std::string out;
    for (const auto& k : entries) {
        char where[96];
        sprintf_s(where, "%.2f %.2f %.2f", static_cast<double>(k.position[0]), static_cast<double>(k.position[1]), static_cast<double>(k.position[2]));
        out += k.map + '\t' + std::to_string(k.index) + '\t' + k.classname + '\t' + k.name + '\t' + where + '\t' + k.kind + '\t' + k.key + '\t' + k.value + '\n';
    }
    return out;
}
std::vector<KeptLook> parse_looks(const std::string& text) {
    std::vector<KeptLook> out;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        std::string f[8];
        std::size_t from = 0;
        int n = 0;
        for (; n < 8; ++n) {
            const std::size_t tab = line.find('\t', from);
            f[n] = line.substr(from, tab == std::string::npos ? std::string::npos : tab - from);
            if (tab == std::string::npos) { ++n; break; }
            from = tab + 1;
        }
        if (n != 8 || f[0].empty() || f[5].empty() || f[6].empty()) continue;
        KeptLook k;
        k.map = f[0];
        k.index = std::atoi(f[1].c_str());
        k.classname = f[2];
        k.name = f[3];
        if (sscanf_s(f[4].c_str(), "%f %f %f", &k.position[0], &k.position[1], &k.position[2]) != 3) continue;
        k.kind = f[5];
        k.key = f[6];
        k.value = f[7];
        if (k.index <= 0 || k.index >= max_entities) continue;
        out.push_back(k);
    }
    return out;
}

unsigned parse_bone_options(const char* text, bool& ok) { return parse_words(text, bone_words, 3, ok); }
std::string bone_options_text(unsigned options) { return word_list(options, bone_words, 3); }
unsigned parse_flex_options(const char* text, bool& ok) { return parse_words(text, flex_words, 1, ok); }
unsigned parse_look_options(const char* text, bool& ok) { return parse_words(text, look_words, 2, ok); }

// ---------------------------------------------------------------- split bridge (0.7.2)
void encode_look(LinkWriter& w, const LinkLook& look) {
    w.u16(look.index);
    w.u16(static_cast<std::uint16_t>(look.bones.size()));
    for (const auto& b : look.bones) {
        w.str(b.name);
        w.vec3(b.mod.scale);
        w.vec3(b.mod.offset);
        w.vec3(b.mod.angles);
        w.u8((b.mod.options & bone_alone) ? 1u : 0u);
    }
    w.u16(static_cast<std::uint16_t>(look.materials.size()));
    for (const auto& m : look.materials) {
        w.str(m.first);
        w.str(m.second);
    }
    w.i16(look.alpha);
}

bool decode_look(LinkReader& r, LinkLook& out) {
    out = LinkLook();
    out.index = r.u16();
    const std::uint16_t nbones = r.u16();
    if (!r.ok() || out.index == 0 || out.index >= max_entities || nbones > max_studio_bones) return false;
    try {
        out.bones.reserve(nbones);
        for (std::uint16_t i = 0; i < nbones; ++i) {
            LinkLookBone b;
            b.name = r.str();
            r.vec3(b.mod.scale);
            r.vec3(b.mod.offset);
            r.vec3(b.mod.angles);
            const std::uint8_t alone = r.u8();
            if (!r.ok() || b.name.empty() || !b.mod.valid()) return false;
            b.mod.options = alone ? bone_alone : 0u;
            out.bones.push_back(std::move(b));
        }
        const std::uint16_t nmats = r.u16();
        if (!r.ok() || nmats > 256) return false;
        out.materials.reserve(nmats);
        for (std::uint16_t i = 0; i < nmats; ++i) {
            std::string orig = r.str();
            std::string repl = r.str();
            if (!r.ok() || orig.empty()) return false;
            out.materials.emplace_back(std::move(orig), std::move(repl));
        }
        out.alpha = r.i16();
        if (!r.ok() || out.alpha < -1 || out.alpha > 254) return false;
    } catch (...) {
        return false;
    }
    return true;
}

namespace {
LinkLook build_link_look(int index) {
    LinkLook out;
    out.index = static_cast<std::uint16_t>(index);
    for (const Look& l : looks) {
        if (l.remote || index_of(l) != index) continue;
        for (const BoneEntry& b : l.bones) out.bones.push_back({b.bone, b.mod});
        for (const MaterialSwap& m : l.materials) out.materials.emplace_back(m.original, m.replacement);
        break;
    }
    for (const FadedEntry& f : faded) {
        if (!f.remote && static_cast<int>(f.handle & 0x1fff) == index) {
            out.alpha = static_cast<std::int16_t>(f.alpha);
            break;
        }
    }
    return out;
}

void send_look_for(int index) {
    if (split_role() != split_world || !split_linked() || index <= 0 || index >= max_entities) return;
    const LinkLook msg = build_link_look(index);
    LinkWriter w;
    encode_look(w, msg);
    split_bridge_send("look", w);
}

void flush_dirty_looks() {
    if (dirty_indices.empty()) return;
    std::vector<int> batch;
    batch.swap(dirty_indices);
    if (split_role() != split_world || !split_linked()) return;
    for (int idx : batch) send_look_for(idx);
}

void send_look_snapshot() {
    if (split_role() != split_world || !split_linked()) return;
    std::vector<int> indices;
    auto add = [&](int idx) {
        if (idx <= 0 || idx >= max_entities) return;
        for (int existing : indices) if (existing == idx) return;
        indices.push_back(idx);
    };
    for (const Look& l : looks)
        if (!l.remote && (!l.bones.empty() || !l.materials.empty())) add(index_of(l));
    for (const FadedEntry& f : faded)
        if (!f.remote && f.alpha < 255) add(static_cast<int>(f.handle & 0x1fff));
    for (int idx : indices) send_look_for(idx);
}

void apply_remote_look(const LinkLook& msg) {
    for (auto it = looks.begin(); it != looks.end();) {
        if (it->remote && index_of(*it) == msg.index) it = looks.erase(it);
        else ++it;
    }
    for (auto it = faded.begin(); it != faded.end();) {
        if (it->remote && static_cast<int>(it->handle & 0x1fff) == msg.index) it = faded.erase(it);
        else ++it;
    }
    if (!msg.bones.empty() || !msg.materials.empty()) {
        looks.emplace_back();
        Look& l = looks.back();
        l.remote = true;
        l.entity = nullptr;
        l.handle = msg.index;
        for (const auto& b : msg.bones) l.bones.push_back({b.name, b.mod});
        for (const auto& m : msg.materials) l.materials.push_back({m.first, m.second, 0});
    }
    if (msg.alpha >= 0) faded.push_back({msg.index, msg.alpha, true});
    count_materials();
}

void on_link_look(LinkReader& r) {
    if (split_role() != split_screen) return;
    LinkLook msg;
    if (!decode_look(r, msg)) return;
    apply_remote_look(msg);
}

void drop_remote_looks() {
    looks.erase(std::remove_if(looks.begin(), looks.end(), [](const Look& l) { return l.remote; }), looks.end());
    faded.erase(std::remove_if(faded.begin(), faded.end(), [](const FadedEntry& f) { return f.remote; }), faded.end());
    count_materials();
}

void register_appearance_bridge() {
    static bool registered = false;
    if (registered) return;
    registered = true;
    split_bridge_on("look", on_link_look);
    split_bridge_snapshot(send_look_snapshot);
    split_bridge_on_drop(drop_remote_looks);
}
}

// ---------------------------------------------------------------- the game
bool init_appearance(void* vampire, const char* profile, unsigned long main_thread) {
    register_appearance_bridge();
    main_thread_id = main_thread;
    looks.clear();
    dirty_indices.clear();
    material_looks = 0;
    hitbox_looks = 0;
    faded.clear();
    server_ready = vampire && profile && std::strcmp(profile, analyzed_profile) == 0 && models_available();
    void* fade = server_ready ? static_cast<unsigned char*>(vampire) + rva_fade_to_skin : nullptr;
    fade_to_skin = fade && code_matches(fade, fade_to_skin_code, sizeof(fade_to_skin_code)) && mentions_string(fade, 0x60, "CBaseAnimating::FadeToSkin", static_cast<HMODULE>(vampire))
                       ? reinterpret_cast<FadeToSkinFn>(fade) : nullptr;
    return server_ready;
}

bool install_appearance_drawing(void* client_dll, const char** reason) {
    register_appearance_bridge();
    if (reason) *reason = "";
    client_list = nullptr;
    if (!main_thread_id) main_thread_id = GetCurrentThreadId();
    if (!client_dll) { if (reason) *reason = "client.dll is not loaded"; return false; }
    auto* base = static_cast<unsigned char*>(client_dll);
    const void* list = read_pointer(base, rva_client_list_pointer);
    if (list != base + rva_client_list || !code_matches(base + rva_client_model_read, client_model_code, sizeof(client_model_code)) ||
        !code_matches(base + rva_client_bones_read, client_bones_code, sizeof(client_bones_code))) {
        if (reason) *reason = "client.dll's entities differ from the analyzed ones";
        return false;
    }
    client_list = base + rva_client_list;
    return true;
}

void set_appearance_store(SaveStore* s) { store = s; }

unsigned bone_options_available() {
    if (!server_ready) return 0;
    unsigned o = bone_alone;
    if (scale_parts_available() & scale_hitboxes) o |= bone_hitboxes;
    if (store) o |= bone_keep;
    return o;
}
unsigned flex_options_available() { return server_ready && store ? flex_keep : 0; }

bool bone_transform(std::uint32_t ref, const char* bone, BoneMod& out) {
    out = BoneMod();
    if (!server_ready || !bone || bone_index(ref, bone) < 0) return false;
    const void* e = model_entity(ref);
    if (const Look* l = e ? look_of(e, false) : nullptr)
        for (const auto& b : l->bones)
            if (_stricmp(b.bone.c_str(), bone) == 0) out = b.mod;
    return e != nullptr;
}

bool set_bone_transform(std::uint32_t ref, const char* bone, const BoneMod& mod) {
    if (!server_ready || !mod.valid() || !valid_text(bone) || (mod.options & ~bone_options_available())) return false;
    const void* e = model_entity(ref);
    if (!e || bone_index(ref, bone) < 0) return false;
    // The model's own spelling of the name (kept entries and lookups compare without case anyway).
    return set_bone_internal(e, bone, mod);
}

bool reset_bones(std::uint32_t ref, const char* bone) {
    if (!server_ready) return false;
    const void* e = model_entity(ref);
    if (!e) return false;
    Look* l = look_of(e, false);
    if (!l) return true;
    if (bone) return set_bone_internal(e, bone, BoneMod());
    const bool had_hitboxes = l->hitboxes();
    const int idx = index_of(*l);
    l->bones.clear();
    forget_resolved(*l);
    update_kept(e, "bone", nullptr, nullptr);
    mark_dirty(idx);
    count_hitboxes();
    if (had_hitboxes) refresh_model_bones(e);
    drop_if_empty(e);
    return true;
}

bool modified_bones(std::uint32_t ref, std::vector<std::string>& out) {
    out.clear();
    const void* e = server_ready ? model_entity(ref) : nullptr;
    if (!e) return false;
    if (const Look* l = look_of(e, false))
        for (const auto& b : l->bones) out.push_back(b.bone);
    return true;
}

bool flex_names(std::uint32_t ref, std::vector<std::string>& out) {
    out.clear();
    const unsigned char* hdr = server_ready ? flex_model(model_entity(ref)) : nullptr;
    if (!hdr || !read_flex_names(hdr, out)) { out.clear(); return false; }
    return true;
}

bool flex_value(std::uint32_t ref, const char* name, float& value, float* min_out, float* max_out, bool* held) {
    if (!server_ready || !name) return false;
    const void* e = model_entity(ref);
    const unsigned char* hdr = flex_model(e);
    float min = 0, max = 1, w = 0;
    const int i = hdr ? find_flex(hdr, name, min, max) : -1;
    if (i < 0 || !read_weight(e, i, w)) return false;
    value = min + (max - min) * w;
    if (min_out) *min_out = min;
    if (max_out) *max_out = max;
    if (held) {
        *held = false;
        if (const Look* l = look_of(e, false))
            for (const auto& h : l->flex)
                if (_stricmp(h.name.c_str(), name) == 0) { *held = true; value = h.value; }
    }
    return true;
}

bool set_flex(std::uint32_t ref, const char* name, float value, unsigned options) {
    if (!server_ready || !valid_text(name) || !std::isfinite(value) || (options & ~flex_options_available())) return false;
    const void* e = model_entity(ref);
    return e && set_flex_internal(e, name, value, options);
}

bool release_flex(std::uint32_t ref, const char* name) {
    if (!server_ready) return false;
    const void* e = model_entity(ref);
    if (!e) return false;
    Look* l = look_of(e, false);
    if (!l) return true;
    const std::size_t before = l->flex.size();
    l->flex.erase(std::remove_if(l->flex.begin(), l->flex.end(), [&](const FlexHold& h) { return !name || _stricmp(h.name.c_str(), name) == 0; }),
                  l->flex.end());
    if (l->flex.size() != before) update_kept(e, "flex", name, nullptr);
    drop_if_empty(e);
    return true;
}

unsigned look_options_available() {
    if (!server_ready) return 0;
    return (store ? look_keep : 0u) | (fade_to_skin ? look_fade : 0u);
}

bool entity_skin(std::uint32_t ref, int& skin, int* count) {
    const void* e = server_ready ? model_entity(ref) : nullptr;
    const unsigned char* hdr = e ? static_cast<const unsigned char*>(model_header(e)) : nullptr;
    if (!hdr) return false;
    skin = read_int(e, skin_at);
    if (count) *count = std::max(skin_families(hdr), 1);
    return true;
}

bool set_entity_skin(std::uint32_t ref, int skin, unsigned options) {
    if (options & ~look_options_available()) return false;
    const void* e = server_ready ? model_entity(ref) : nullptr;
    return e && set_skin_internal(e, skin, options);
}

bool body_groups(std::uint32_t ref, std::vector<BodyGroup>& out) {
    out.clear();
    const void* e = server_ready ? model_entity(ref) : nullptr;
    const unsigned char* hdr = e ? static_cast<const unsigned char*>(model_header(e)) : nullptr;
    if (!hdr) return false;
    BodyPart parts[64];
    const int n = read_body_parts(hdr, parts, 64);
    const int body = read_int(e, body_at);
    for (int i = 0; i < n; ++i) out.push_back({parts[i].name, std::max(parts[i].count, 1), group_value(body, parts[i])});
    return true;
}

bool set_body_group(std::uint32_t ref, const char* group, int value, unsigned options) {
    if (!valid_text(group) || (options & ~look_options_available()) || (options & look_fade)) return false;
    const void* e = server_ready ? model_entity(ref) : nullptr;
    return e && set_body_internal(e, group, value, options);
}

bool render_color(std::uint32_t ref, int (&rgba)[4], int* mode, int* fx) {
    const void* e = any_entity(ref);
    unsigned char c[4];
    if (!e || !read_bytes(e, render_color_at, c, 4)) return false;
    for (int k = 0; k < 4; ++k) rgba[k] = c[k];
    if (mode) *mode = read_int(e, render_mode);
    if (fx) *fx = read_int(e, render_fx);
    return true;
}

bool set_render_color(std::uint32_t ref, int r, int g, int b, int a, unsigned options) {
    for (int v : {r, g, b, a})
        if (v < -1 || v > 255) return false;
    if ((options & ~look_options_available()) || (options & look_fade)) return false;
    const void* e = any_entity(ref);
    return e && set_color_internal(e, r, g, b, a, options);
}

bool set_render_mode(std::uint32_t ref, int mode, int fx, unsigned options) {
    if (mode < -1 || mode > 255 || fx < -1 || fx > 255 || (options & ~look_options_available()) || (options & look_fade)) return false;
    const void* e = any_entity(ref);
    return e && set_mode_internal(e, mode, fx, options);
}

bool materials_available() {
    if (split_role() == split_world) return server_ready && game_files_available();
    return server_ready && engine_patched && client_hooked && material_system && studio_render_checked >= 0;
}

bool set_entity_material(std::uint32_t ref, const char* original, const char* replacement, unsigned options) {
    if (!materials_available() || !valid_text(original) || (replacement && *replacement && !valid_text(replacement)) ||
        (options & ~look_options_available()) || (options & look_fade))
        return false;
    const void* e = model_entity(ref);
    return e && set_material_internal(e, original, replacement, options);
}

bool remove_entity_material(std::uint32_t ref, const char* original) {
    if (!materials_available()) return false;
    const void* e = model_entity(ref);
    if (!e) return false;
    if (original) return set_material_internal(e, original, nullptr, 0);
    if (Look* l = look_of(e, false)) {
        const int idx = index_of(*l);
        l->materials.clear();
        l->resolved.clear();
        update_kept(e, "material", nullptr, nullptr);
        mark_dirty(idx);
        count_materials();
        drop_if_empty(e);
    }
    return true;
}

bool entity_materials(std::uint32_t ref, std::vector<std::pair<std::string, std::string>>& out) {
    out.clear();
    const void* e = server_ready ? model_entity(ref) : nullptr;
    if (!e) return false;
    if (const Look* l = look_of(e, false))
        for (const auto& s : l->materials) out.emplace_back(s.original, s.replacement);
    return true;
}

bool model_materials(std::uint32_t ref, std::vector<std::string>& out) {
    out.clear();
    const bool can_check = material_system != nullptr || (split_role() == split_world && game_files_available());
    const void* e = server_ready && can_check ? model_entity(ref) : nullptr;
    if (!e) return false;
    out = materials_of(static_cast<const unsigned char*>(model_header(e)));
    return true;
}

bool install_eye_drawing(const char** reason) {
    if (reason) *reason = "";
    auto* base = reinterpret_cast<unsigned char*>(GetModuleHandleW(L"StudioRender.dll"));
    if (!base) { if (reason) *reason = "StudioRender.dll is not loaded"; return false; }
    // Both sites are checked before either is changed (all or nothing). Each original is
    // set before its call is redirected (a hook never runs without it).
    if (!call_site_ok(base, rva_eyeball_call, eyeball_site, sizeof(eyeball_site), reinterpret_cast<void*>(&hook_eyeball)) ||
        !call_site_ok(base, rva_glint_call, glint_site, sizeof(glint_site), reinterpret_cast<void*>(&hook_glint))) {
        if (reason) *reason = "studiorender.dll's eye drawing differs from the analyzed one";
        return false;
    }
    if (!redirect_call(base, rva_eyeball_call, eyeball_site, sizeof(eyeball_site), reinterpret_cast<void*>(&hook_eyeball),
                       reinterpret_cast<void**>(&eyeball_original), rva_eyeball) ||
        !redirect_call(base, rva_glint_call, glint_site, sizeof(glint_site), reinterpret_cast<void*>(&hook_glint),
                       reinterpret_cast<void**>(&glint_original), rva_glint)) {
        if (reason) *reason = "studiorender.dll's eye drawing differs from the analyzed one";
        return false;
    }
    return true;
}

const void* appearance_original_draw_model() { return reinterpret_cast<const void*>(draw_model_original); }

bool install_material_drawing(void* engine_dll, void* client_dll, const char** reason) {
    if (reason) *reason = "";
    client_hooked = false;
    drawing = nullptr;
    draw_client = nullptr;
    const auto fail = [&](const char* why) { if (reason) *reason = why; return false; };
    if (!engine_dll || !client_dll) return fail("engine.dll or client.dll is not loaded");
    // The material system.
    material_system = nullptr;
    HMODULE ms = GetModuleHandleW(L"MaterialSystem.dll");
    typedef void*(__cdecl* CreateInterfaceFn)(const char*, int*);
    auto create = ms ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(ms, "CreateInterface")) : nullptr;
    void* system = create ? create("VMaterialSystem074", nullptr) : nullptr;
    const void* find = system ? read_pointer(read_pointer(system, 0), slot_find_material * 4) : nullptr;
    if (!find || find != reinterpret_cast<unsigned char*>(ms) + rva_find_material || !code_matches(find, find_material_code, sizeof(find_material_code)))
        return fail("the material system differs from the analyzed one");
    // engine.dll: DrawModel's slot (once; engine.dll stays loaded across engine restarts).
    auto* engine = static_cast<unsigned char*>(engine_dll);
    void** vtable = reinterpret_cast<void**>(engine + rva_model_render_vtable);
    const void* now = read_pointer(vtable, slot_draw_model * 4);
    if (now != reinterpret_cast<void*>(&hook_draw_model)) {
        unsigned char setter[11] = {0x8B, 0x0D, 0, 0, 0, 0, 0x8B, 0x01, 0xFF, 0x60, 0x60}; // mov ecx,[studio render]; mov eax,[ecx]; jmp [eax+60h]
        const std::uint32_t global = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(engine + rva_studio_render));
        std::memcpy(setter + 2, &global, 4);
        const unsigned char draw_start[3] = {0x83, 0xEC, 0x24}; // sub esp,24h
        if (now != engine + rva_draw_model || !code_matches(now, draw_start, sizeof(draw_start)) ||
            read_pointer(vtable, slot_set_callback * 4) != engine + rva_set_callback || !code_matches(engine + rva_set_callback, setter, sizeof(setter)))
            return fail("engine.dll's model drawing differs from the analyzed one (or another mod changed it)");
        draw_model_original = reinterpret_cast<DrawModelFn>(engine + rva_draw_model);
        set_material_callback = reinterpret_cast<SetCallbackFn>(engine + rva_set_callback);
        studio_render = reinterpret_cast<void* const*>(engine + rva_studio_render);
        void* replacement = reinterpret_cast<void*>(&hook_draw_model);
        if (!write_protected(&vtable[slot_draw_model], &replacement, sizeof(replacement))) return fail("could not change engine.dll's model drawing");
        claim_internal_patch(&vtable[slot_draw_model], sizeof(void*), PatchKind::pointer, "per-entity materials", &now);
    }
    engine_patched = true;
    // client.dll: which entity is drawn (again after every engine restart).
    const HookResult r = internal_draw_hook.install(static_cast<unsigned char*>(client_dll) + rva_internal_draw, internal_draw_code, sizeof(internal_draw_code),
                                                    reinterpret_cast<void*>(&hook_internal_draw), internal_owner, "BLSE: per-entity materials");
    if (r != HookResult::installed && r != HookResult::already_installed) return fail("client.dll's model drawing differs from the analyzed one");
    client_hooked = true;
    draw_client = static_cast<unsigned char*>(client_dll);
    material_system = system;
    return true;
}

void appearance_tick() {
    if (!server_ready || !on_main() || !world_level_running()) return;
    if (reapply_pending) {
        reapply_pending = false;
        reapply_kept();
    }
    for (std::size_t i = 0; i < looks.size();) {
        Look& l = looks[i];
        if (l.remote) { ++i; continue; }
        if (!alive(l)) { // gone (removed, or a load is replacing the level): the look ends; kept entries
                         // end in appearance_entity_removed, which a load does not call
            const int dead_idx = index_of(l);
            looks.erase(looks.begin() + static_cast<std::ptrdiff_t>(i));
            mark_dirty(dead_idx);
            count_hitboxes();
            count_materials();
            continue;
        }
        if (!l.flex.empty()) write_holds(l);
        ++i;
    }
    flush_dirty_looks();
}

void appearance_entity_removed(std::uint32_t handle) {
    if (!server_ready || !on_main() || !world_level_running()) return;
    const int index = static_cast<int>(handle & 0x1fff);
    if (index <= 1) return; // the player's stay
    for (std::size_t i = 0; i < looks.size(); ++i)
        if (!looks[i].remote && looks[i].handle == handle) {
            looks.erase(looks.begin() + static_cast<std::ptrdiff_t>(i));
            mark_dirty(index);
            count_hitboxes();
            count_materials();
            break;
        }
    set_faded(handle, 255);
    forget_kept_of(index); // its entries would match another entity of its kind after a load
}

void appearance_level_changed() {
    if (split_role() == split_world) {
        for (const Look& l : looks)
            if (!l.remote && (!l.bones.empty() || !l.materials.empty())) mark_dirty(index_of(l));
        for (const FadedEntry& f : faded)
            if (!f.remote) mark_dirty(static_cast<int>(f.handle & 0x1fff));
    }
    looks.clear();
    material_looks = 0;
    faded.clear();
    hitbox_looks = 0;
    scaled_bones_seen = false;
    reapply_pending = store != nullptr;
    if (split_role() == split_world) flush_dirty_looks();
    else dirty_indices.clear();
}

void appearance_before_save() {
    if (!store || !on_main() || !world_level_running()) return;
    std::vector<KeptLook> entries = read_kept();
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

namespace {
struct ClientBoneEntry { Owner owner; ClientBoneCallback fn; void* user; bool dead; };
std::vector<ClientBoneEntry> bone_callbacks;
int bone_callbacks_running = 0;

bool eye_fix_needed() {
    return scaled_bones_seen || !looks.empty() || !bone_callbacks.empty();
}

void sweep_bone_callbacks() {
    if (bone_callbacks_running) return;
    bone_callbacks.erase(std::remove_if(bone_callbacks.begin(), bone_callbacks.end(),
                                        [](const ClientBoneEntry& e) { return e.dead; }),
                         bone_callbacks.end());
}
std::uint32_t read_uint32(const void* base, std::size_t offset) {
    __try { return *reinterpret_cast<const std::uint32_t*>(static_cast<const unsigned char*>(base) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0xFFFFFFFFu; }
}
void dispatch_client_bones(void* self, const void* computed) {
    float* bones = static_cast<float*>(const_cast<void*>(read_pointer(self, client_bones)));
    const std::int32_t count = read_int(self, client_bone_count);
    if (!bones || count <= 0 || count > max_studio_bones) return;
    ClientBones cb;
    cb.client_entity = self;
    cb.studio_hdr = read_pointer(self, client_model);
    cb.bones = bones;
    cb.bone_count = count;
    cb.computed_bits = computed ? static_cast<const std::uint32_t*>(computed) + 1 : nullptr;
    const std::uint32_t handle = read_uint32(self, client_ref_handle);
    if (handle != 0xFFFFFFFFu && client_list) {
        const std::uint32_t idx = handle & 0x1fffu;
        if (idx < static_cast<std::uint32_t>(max_entities) &&
            read_pointer(client_list + static_cast<std::size_t>(idx) * client_entry, 4) == self) {
            cb.entity_index = static_cast<std::int32_t>(idx);
            cb.entity_handle = handle;
        }
    }
    run_client_bone_callbacks(cb);
}
}

bool add_client_bone_callback(Owner owner, ClientBoneCallback fn, void* user) {
    if (!fn) return false;
    bone_callbacks.push_back({owner, fn, user, false});
    return true;
}
bool remove_client_bone_callback(Owner owner, ClientBoneCallback fn, void* user) {
    for (auto& e : bone_callbacks)
        if (!e.dead && e.owner == owner && e.fn == fn && e.user == user) { e.dead = true; sweep_bone_callbacks(); return true; }
    return false;
}
void client_bone_remove_owner(Owner owner) {
    for (auto& e : bone_callbacks) if (e.owner == owner) e.dead = true;
    sweep_bone_callbacks();
}
std::size_t client_bone_callback_count() {
    return static_cast<std::size_t>(std::count_if(bone_callbacks.begin(), bone_callbacks.end(),
                                                  [](const ClientBoneEntry& e) { return !e.dead; }));
}
void run_client_bone_callbacks(const ClientBones& bones) {
    if (bone_callbacks.empty()) return;
    ++bone_callbacks_running;
    const std::size_t count = bone_callbacks.size(); // additions wait for the next call
    for (std::size_t i = 0; i < count; ++i) {
        const ClientBoneEntry e = bone_callbacks[i]; // copy: a callback may add callbacks
        if (e.dead) continue;
        try { e.fn(e.user, bones); } catch (...) {}
    }
    --bone_callbacks_running;
    sweep_bone_callbacks();
}

bool appearance_has_client_bones() { return !looks.empty() || !bone_callbacks.empty(); }
void appearance_note_scaled_bones() { scaled_bones_seen = true; }

void appearance_client_bones(void* self, const void* computed) {
    if (!self || (looks.empty() && bone_callbacks.empty()) || !on_main()) return;
    if (!looks.empty() && client_list && computed) {
        Look* l = nullptr;
        for (Look& x : looks) {
            if (x.bones.empty()) continue;
            if (read_pointer(client_list + static_cast<std::size_t>(index_of(x)) * client_entry, 4) == self) { l = &x; break; }
        }
        if (l) {
            float* bones = static_cast<float*>(const_cast<void*>(read_pointer(self, client_bones)));
            if (bones && resolve(*l, l->client, read_pointer(self, client_model))) {
                const int n = l->client.count;
                if (n <= read_int(self, client_bone_count)) {
                    bool rebuilt[max_studio_bones];
                    if (read_bits(computed, n, rebuilt)) {
                        const BoneMod* mods[max_studio_bones];
                        for (int b = 0; b < n; ++b) mods[b] = l->client.mod_of[b] >= 0 ? &l->bones[static_cast<std::size_t>(l->client.mod_of[b])].mod : nullptr;
                        apply_guarded(n, l->client.parent, rebuilt, mods, bones);
                    }
                }
            }
        }
    }
    if (!bone_callbacks.empty()) dispatch_client_bones(self, computed);
}

bool appearance_has_server_bones() { return hitbox_looks > 0; }

void appearance_server_bones(void* self, float* bone_to_world, int mask) {
    if (!bone_to_world) return;
    Look* l = nullptr;
    for (Look& x : looks)
        if (x.entity == self && alive(x)) { l = &x; break; }
    if (!l || !l->hitboxes() || !resolve(*l, l->server, model_header(self))) return;
    const int n = l->server.count;
    bool rebuilt[max_studio_bones];
    const BoneMod* mods[max_studio_bones];
    for (int b = 0; b < n; ++b) {
        rebuilt[b] = (l->server.flags[b] & mask) != 0; // CBoneBitList::Set (rva 0xc7f30): the bones the game builds
        const int k = l->server.mod_of[b];
        mods[b] = k >= 0 && (l->bones[static_cast<std::size_t>(k)].mod.options & bone_hitboxes) ? &l->bones[static_cast<std::size_t>(k)].mod : nullptr;
    }
    apply_guarded(n, l->server.parent, rebuilt, mods, bone_to_world);
}

#ifdef BLSE_OFFLINE_TESTS
void appearance_test_set_dirty_and_flush(int index, const LinkLook& look) {
    for (auto it = looks.begin(); it != looks.end();) {
        if (!it->remote && index_of(*it) == index) it = looks.erase(it);
        else ++it;
    }
    for (auto it = faded.begin(); it != faded.end();) {
        if (!it->remote && static_cast<int>(it->handle & 0x1fff) == index) it = faded.erase(it);
        else ++it;
    }
    if (!look.bones.empty() || !look.materials.empty()) {
        looks.emplace_back();
        Look& l = looks.back();
        l.remote = false;
        l.handle = static_cast<std::uint32_t>(index);
        for (const auto& b : look.bones) l.bones.push_back({b.name, b.mod});
        for (const auto& m : look.materials) l.materials.push_back({m.first, m.second, 0});
    }
    if (look.alpha >= 0) faded.push_back({static_cast<std::uint32_t>(index), look.alpha, false});
    mark_dirty(index);
    flush_dirty_looks();
}
void appearance_test_apply_remote_look(const LinkLook& look) { apply_remote_look(look); }
void appearance_test_drop_remote() { drop_remote_looks(); }
std::size_t appearance_test_remote_look_count() {
    std::size_t n = 0;
    for (const Look& l : looks) if (l.remote) ++n;
    return n;
}
bool appearance_test_resolve_and_apply_remote(int index, const void* studio_hdr, const bool* rebuilt, float* bones) {
    for (Look& l : looks) {
        if (!l.remote || index_of(l) != index) continue;
        if (!resolve(l, l.client, studio_hdr)) return false;
        const int n = l.client.count;
        const BoneMod* mods[max_studio_bones];
        for (int b = 0; b < n; ++b) mods[b] = l.client.mod_of[b] >= 0 ? &l.bones[static_cast<std::size_t>(l.client.mod_of[b])].mod : nullptr;
        apply_bone_mods(n, l.client.parent, rebuilt, mods, bones);
        return true;
    }
    return false;
}
#endif
}
