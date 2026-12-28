// 3D scenes in the HUD overlay: see scene_view.h. The definitions (SceneStore) are plain data; the
// engine side below finds and checks every game function it uses, makes client.dll's
// CGUIClientRenderable objects and draws them inside the scene's rectangle.
#include "scene_view.h"
#include "camera_sound.h"
#include "entity_data.h"
#include "game_events.h"
#include "game_files.h"
#include "hud_overlay.h"
#include "log.h"
#include "model_anims.h"
#include "appearance.h"
#include "patch_registry.h"
#include "python_module.h"
#include "split_bridge.h"
#include "split_link.h"
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
namespace blse {

// ======================================================================== helpers
const char* describe(SceneResult r) {
    static_assert(engine_model_slots == 1024 && scene_model_table_limit == 768 && max_scene_new_models == 384, "the model_limit text names them");
    switch (r) {
    case SceneResult::ok: return "ok";
    case SceneResult::invalid: return "invalid arguments";
    case SceneResult::no_scene: return "no scene with that id";
    case SceneResult::no_object: return "no object with that id in the scene";
    case SceneResult::full: return "too many scenes (16), objects in the scene (16) or HUD elements (64)";
    case SceneResult::unavailable: return "3D scenes are unavailable on this game build (see blse.log)";
    case SceneResult::missing_model: return "the model file was not found";
    case SceneResult::not_studio: return "the file is not a studio model";
    case SceneResult::no_sequence: return "the model has no such sequence";
    case SceneResult::model_limit:
        return "not loaded: the engine's model table is nearly full (BLSE adds no new model once the engine knows 768 of 1024, "
               "nor more than 384 in one session)";
    }
    return "unknown result";
}

bool scene_model_path(const char* path, std::string& out) {
    out.clear();
    std::string key;
    if (!normalize_model_path(path, key) || key.size() > 127) return false;
    if (key.find(".bsp") != std::string::npos || key.find(".spr") != std::string::npos || key.find(".vmt") != std::string::npos) return false;
    out = key;
    return true;
}

bool valid_scene_id(const char* id) {
    if (!id || !*id) return false;
    std::size_t n = 0;
    for (; id[n]; ++n) if (n >= 63 || static_cast<unsigned char>(id[n]) < 32) return false;
    return true;
}

bool parse_scene_loop(const char* text, SceneLoop& out) {
    if (!text || !*text || !_stricmp(text, "model") || !_stricmp(text, "auto")) { out = SceneLoop::model; return true; }
    if (!_stricmp(text, "loop")) { out = SceneLoop::loop; return true; }
    if (!_stricmp(text, "hold") || !_stricmp(text, "once")) { out = SceneLoop::hold; return true; }
    return false;
}

const char* scene_loop_name(SceneLoop loop) { return loop == SceneLoop::loop ? "loop" : loop == SceneLoop::hold ? "hold" : "model"; }

float advance_cycle(float cycle, float rate, double seconds, float duration, bool loops, bool& finished) {
    if (!(duration > 0.0f) || !std::isfinite(cycle) || !std::isfinite(rate) || !(seconds > 0.0) || rate == 0.0f) return cycle;
    double c = cycle + static_cast<double>(rate) * seconds / duration;
    if (loops) {
        c -= std::floor(c);
        if (c >= 1.0) c = 0.0;
        finished = false;
    } else if (c >= 1.0) {
        c = 1.0;
        finished = true;
    } else if (c <= 0.0) {
        c = 0.0;
        finished = rate < 0.0f;
    }
    return static_cast<float>(c);
}

bool set_body_group_value(int body, int base, int count, int value, int& out) {
    if (base < 1 || count < 1 || value < 0 || value >= count || body < 0) return false;
    const long long current = (static_cast<long long>(body) / base) % count;
    const long long result = static_cast<long long>(body) - current * base + static_cast<long long>(value) * base;
    if (result < 0 || result > 0x7FFFFFFF) return false;
    out = static_cast<int>(result);
    return true;
}

void frame_bounds(const float mins[3], const float maxs[3], float fov, float aspect, float out_position[3], float out_angles[3], float& out_radius) {
    float center[3], radius = 0;
    for (int i = 0; i < 3; ++i) {
        center[i] = (mins[i] + maxs[i]) * 0.5f;
        const float half = (maxs[i] - mins[i]) * 0.5f;
        radius += half * half;
    }
    radius = std::sqrt(radius);
    if (!(radius > 0.5f)) radius = 0.5f;
    if (!(fov >= min_scene_fov && fov <= max_scene_fov)) fov = 40.0f;
    // The field of view is horizontal (PerspectiveX); the vertical one is narrower in a wide
    // rectangle: tan(half vertical) = tan(half horizontal) / aspect. The narrower one decides.
    float half_tan = std::tan(fov * 0.5f * 3.14159265f / 180.0f);
    if (std::isfinite(aspect) && aspect > 1.0f && aspect < 1.0e4f) half_tan /= aspect;
    const float distance = radius / half_tan * 1.15f;
    out_position[0] = center[0] + distance;
    out_position[1] = center[1];
    out_position[2] = center[2];
    out_angles[0] = 0;
    out_angles[1] = 180;
    out_angles[2] = 0;
    out_radius = radius;
}

void scene_object_box(const float mins[3], const float maxs[3], const float origin[3], const float angles[3], float scale, float out_mins[3],
                      float out_maxs[3]) {
    // Source's AngleMatrix: columns forward, left, up; world = M * (local * scale) + origin.
    const float d = 3.14159265f / 180.0f;
    const float sp = std::sin(angles[0] * d), cp = std::cos(angles[0] * d), sy = std::sin(angles[1] * d), cy = std::cos(angles[1] * d),
                sr = std::sin(angles[2] * d), cr = std::cos(angles[2] * d);
    const float m[3][3] = {{cp * cy, sr * sp * cy - cr * sy, cr * sp * cy + sr * sy},
                           {cp * sy, sr * sp * sy + cr * cy, cr * sp * sy - sr * cy},
                           {-sp, sr * cp, cr * cp}};
    for (int i = 0; i < 3; ++i) {
        // Each world axis: the centre's position plus the extent the turned box reaches.
        float center = origin[i], extent = 0;
        for (int j = 0; j < 3; ++j) {
            center += m[i][j] * (mins[j] + maxs[j]) * 0.5f * scale;
            extent += std::fabs(m[i][j]) * (maxs[j] - mins[j]) * 0.5f * scale;
        }
        out_mins[i] = center - extent;
        out_maxs[i] = center + extent;
    }
}

// ---- light from the world: the pure parts
bool parse_scene_turn(const char* text, SceneWorldTurn& out) {
    if (!text || !*text || !_stricmp(text, "view")) { out = SceneWorldTurn::view; return true; }
    if (!_stricmp(text, "world")) { out = SceneWorldTurn::world; return true; }
    return false;
}

const char* scene_turn_name(SceneWorldTurn turn) { return turn == SceneWorldTurn::world ? "world" : "view"; }

bool valid_world_light(float mix, float scale, float rate) {
    return std::isfinite(mix) && mix >= 0.0f && mix <= 1.0f && std::isfinite(scale) && scale >= 0.0f && scale <= max_world_scale &&
           std::isfinite(rate) && rate >= min_world_rate && rate <= max_world_rate;
}

void turn_about_z(const float in[3], float yaw, float out[3]) {
    const float d = yaw * 3.14159265f / 180.0f, c = std::cos(d), s = std::sin(d);
    const float x = in[0], y = in[1], z = in[2];
    out[0] = c * x - s * y;
    out[1] = s * x + c * y;
    out[2] = z;
}

void turn_cube(const float in[6][3], float yaw, float out[6][3]) {
    static const float axes[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    float result[6][3];
    for (int side = 0; side < 6; ++side) {
        float n[3];
        turn_about_z(axes[side], -yaw, n); // the old direction that turns onto this side
        for (int c = 0; c < 3; ++c) {
            float v = 0;
            for (int i = 0; i < 3; ++i) v += n[i] * n[i] * in[i * 2 + (n[i] >= 0 ? 0 : 1)][c];
            result[side][c] = v;
        }
    }
    std::memcpy(out, result, sizeof(result)); // in and out may be the same cube
}

void add_turned_cube(float out[6][3], const float in[6][3], float yaw, float k) {
    float turned[6][3];
    turn_cube(in, yaw, turned);
    for (int side = 0; side < 6; ++side)
        for (int c = 0; c < 3; ++c) out[side][c] += turned[side][c] * k;
}

void follow_cube(float shown[6][3], const float target[6][3], double seconds, float follow) {
    if (!(seconds > 0.0)) return;
    const float k = follow > 0.0f ? static_cast<float>(1.0 - std::exp(-seconds / follow)) : 1.0f;
    for (int side = 0; side < 6; ++side)
        for (int c = 0; c < 3; ++c) shown[side][c] += (target[side][c] - shown[side][c]) * k;
}

namespace {
float luminance(const float* rgb) { return 0.3f * rgb[0] + 0.59f * rgb[1] + 0.11f * rgb[2]; }
int light_type(const float* d) { int t = 0; std::memcpy(&t, &d[10], 4); return t; }
void set_light_type(float* d, int t) { std::memcpy(&d[10], &t, 4); }
constexpr int light_cone = 0, light_point = 1, light_spot = 2, light_sky = 3;
constexpr float sky_distance = 4096.0f; // a sky light becomes a point light this far away
}

float world_brightness(const float cube[6][3], const float (*lights)[22], int count) {
    float total = 0;
    for (int side = 0; side < 6; ++side) total += luminance(cube[side]);
    total /= 6.0f;
    for (int i = 0; lights && i < count; ++i) {
        const float* d = lights[i];
        const int type = light_type(d);
        if (type == light_sky) { total += luminance(d + 3); continue; }
        if (type != light_cone && type != light_point && type != light_spot) continue;
        const float distance = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        float a = d[16] + d[17] * distance + d[18] * distance * distance;
        if (!(a >= 1.0f)) a = 1.0f; // no attenuation set, or closer than the falloff starts: full
        total += luminance(d + 3) / a;
    }
    return std::isfinite(total) && total > 0 ? total : 0.0f;
}

bool world_light_in_scene(const float in[22], const float anchor[3], float yaw, float strength, float out[22]) {
    for (int i = 0; i < 9; ++i) if (!std::isfinite(in[i])) return false;
    for (int i = 12; i < 19; ++i) if (!std::isfinite(in[i])) return false;
    const int type = light_type(in);
    if (type != light_cone && type != light_point && type != light_spot && type != light_sky) return false;
    std::memcpy(out, in, 22 * sizeof(float));
    float offset[3], direction[3];
    turn_about_z(in, yaw, offset);
    turn_about_z(in + 6, yaw, direction);
    for (int i = 0; i < 3; ++i) {
        out[3 + i] = in[3 + i] * strength;
        out[6 + i] = direction[i];
    }
    if (type == light_sky) {
        // The sky light shines along its direction (+24); the engine would trace towards the sky
        // (minus that direction) from the evaluated origin in the world's map. The cache found
        // the sky at the sampled point, so the scene gets a light from that side without falloff.
        for (int i = 0; i < 3; ++i) out[i] = anchor[i] - direction[i] * sky_distance;
        set_light_type(out, light_point);
        out[12] = out[13] = out[14] = 0;
        out[15] = sky_distance * 2.0f;
        out[16] = 1.0f; out[17] = 0.0f; out[18] = 0.0f;
        return true;
    }
    for (int i = 0; i < 3; ++i) out[i] = anchor[i] + offset[i];
    if (!(in[15] > 0.0f)) out[15] = std::sqrt(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]) + 512.0f; // 0: no radius check
    return true;
}

namespace {
int hex_digit(char c) {
    return (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
}
bool read_bytes(const void* at, void* out, std::size_t n) {
    __try { std::memcpy(out, at, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool in_range(std::uintptr_t p, std::size_t n, std::uintptr_t lo, std::uintptr_t hi) { return p >= lo && p < hi && n <= hi - p; }
}

bool code_matches(const void* code, const char* pattern) {
    if (!code || !pattern) return false;
    unsigned char bytes[512], mask[512];
    std::size_t n = 0;
    for (const char* p = pattern; *p;) {
        if (*p == ' ') { ++p; continue; }
        if (n >= sizeof(bytes) || !p[1]) return false;
        if (p[0] == '?' && p[1] == '?') { bytes[n] = 0; mask[n] = 0; }
        else {
            const int hi = hex_digit(p[0]), lo = hex_digit(p[1]);
            if (hi < 0 || lo < 0) return false;
            bytes[n] = static_cast<unsigned char>(hi * 16 + lo);
            mask[n] = 1;
        }
        ++n;
        p += 2;
    }
    if (!n) return false;
    unsigned char actual[512];
    if (!read_bytes(code, actual, n)) return false;
    for (std::size_t i = 0; i < n; ++i) if (mask[i] && actual[i] != bytes[i]) return false;
    return true;
}

bool rtti_class_is(const void* vtable, const char* type_name, std::uint32_t offset, std::uintptr_t lo, std::uintptr_t hi) {
    if (!vtable || !type_name) return false;
    const std::uintptr_t vt = reinterpret_cast<std::uintptr_t>(vtable);
    if (vt < sizeof(void*) || !in_range(vt - sizeof(void*), sizeof(void*), lo, hi)) return false;
    std::uintptr_t col = 0;
    if (!read_bytes(reinterpret_cast<const void*>(vt - sizeof(void*)), &col, sizeof(col)) || !in_range(col, 20, lo, hi)) return false;
    std::uint32_t fields[4] = {};
    if (!read_bytes(reinterpret_cast<const void*>(col), fields, sizeof(fields))) return false;
    if (fields[0] != 0 || fields[1] != offset) return false; // signature 0 (x86), the subobject's offset
    const std::uintptr_t td = fields[3];
    const std::size_t length = std::strlen(type_name) + 1;
    if (!in_range(td + 8, length, lo, hi)) return false;
    char name[128];
    if (length > sizeof(name) || !read_bytes(reinterpret_cast<const void*>(td + 8), name, length)) return false;
    return std::memcmp(name, type_name, length) == 0;
}

bool scope_name_is(const void* fn, std::size_t at, const char* name, std::uintptr_t lo, std::uintptr_t hi) {
    if (!fn || !name) return false;
    unsigned char insn[6];
    if (!read_bytes(static_cast<const unsigned char*>(fn) + at, insn, sizeof(insn)) || insn[0] != 0xC7 || insn[1] != 0x01) return false;
    std::uint32_t text = 0;
    std::memcpy(&text, insn + 2, 4);
    const std::size_t length = std::strlen(name) + 1;
    char actual[96];
    if (length > sizeof(actual) || !in_range(text, length, lo, hi) || !read_bytes(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(text)), actual, length))
        return false;
    return std::memcmp(actual, name, length) == 0;
}

// ======================================================================== the definitions
namespace {
bool finite3(const float* v) { return v && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }
bool coordinate3(const float* v) {
    if (!finite3(v)) return false;
    for (int i = 0; i < 3; ++i) if (std::fabs(v[i]) > max_scene_coordinate) return false;
    return true;
}
bool sequence_text_ok(const char* s) {
    if (!s || !*s) return false;
    std::size_t n = 0;
    for (; s[n]; ++n) if (n >= 63 || static_cast<unsigned char>(s[n]) < 32) return false;
    return true;
}
bool all_digits(const char* s) {
    if (!s || !*s) return false;
    for (const char* p = s; *p; ++p) if (*p < '0' || *p > '9') return false;
    return true;
}
}

bool studio_table_fits(std::int32_t count, std::int32_t table, std::int32_t entry_size, std::int32_t length) {
    if (count == 0) return true;
    if (count < 0 || entry_size <= 0 || table <= 0 || length <= 0 || table >= length) return false;
    return static_cast<long long>(table) + static_cast<long long>(count) * entry_size <= length;
}

bool valid_scene_vector(const float* v) { return coordinate3(v); }

bool valid_scene_projection(float fov, float ortho, float znear, float zfar) {
    return std::isfinite(fov) && fov >= min_scene_fov && fov <= max_scene_fov && std::isfinite(ortho) && ortho >= 0 && ortho <= max_scene_coordinate &&
           std::isfinite(znear) && std::isfinite(zfar) && znear >= 0.01f && zfar > znear && zfar <= 2 * max_scene_coordinate;
}

Scene* SceneStore::find(Owner owner, const char* id) {
    if (!id) return nullptr;
    for (auto& s : scenes_) if (s.owner == owner && s.id == id) return &s;
    return nullptr;
}
const Scene* SceneStore::find(Owner owner, const char* id) const {
    if (!id) return nullptr;
    for (const auto& s : scenes_) if (s.owner == owner && s.id == id) return &s;
    return nullptr;
}

Scene* SceneStore::add(Owner owner, const char* id) {
    if (!valid_scene_id(id)) return nullptr;
    if (Scene* s = find(owner, id)) return s;
    if (scenes_.size() >= static_cast<std::size_t>(max_scenes)) return nullptr;
    Scene s;
    s.owner = owner;
    s.id = id;
    scenes_.push_back(std::move(s));
    return &scenes_.back();
}

void SceneStore::bury(SceneObject& o) {
    if (o.native) graveyard_.push_back(o.native);
    o.native = nullptr;
}

bool SceneStore::remove(Owner owner, const char* id) {
    for (auto it = scenes_.begin(); it != scenes_.end(); ++it) {
        if (it->owner != owner || !id || it->id != id) continue;
        for (auto& o : it->objects) bury(o);
        scenes_.erase(it);
        return true;
    }
    return false;
}

void SceneStore::remove_owner(Owner owner) {
    for (auto it = scenes_.begin(); it != scenes_.end();) {
        if (it->owner != owner) { ++it; continue; }
        for (auto& o : it->objects) bury(o);
        it = scenes_.erase(it);
    }
}

void SceneStore::sync(const HudOverlay& hud) {
    for (auto it = scenes_.begin(); it != scenes_.end();) {
        const HudElement* e = hud.find(it->owner, it->id.c_str());
        if (e && e->kind == HudKind::scene) { ++it; continue; }
        for (auto& o : it->objects) bury(o);
        it = scenes_.erase(it);
    }
}

SceneObject* SceneStore::object(Owner owner, const char* id, const char* object_id) {
    Scene* s = find(owner, id);
    if (!s || !object_id) return nullptr;
    for (auto& o : s->objects) if (o.id == object_id) return &o;
    return nullptr;
}

SceneResult SceneStore::set_object(Owner owner, const char* id, const char* object_id, const char* model, const float* origin,
                                   const float* angles, float scale) {
    Scene* s = find(owner, id);
    if (!s) return SceneResult::no_scene;
    if (!valid_scene_id(object_id) || (origin && !coordinate3(origin)) || (angles && !coordinate3(angles)) || !std::isfinite(scale) ||
        scale < min_scene_scale || scale > max_scene_scale)
        return SceneResult::invalid;
    std::string path;
    if (model && !scene_model_path(model, path)) return SceneResult::invalid;
    SceneObject* o = object(owner, id, object_id);
    if (!o) {
        if (!model) return SceneResult::no_object; // a new object needs its model
        if (s->objects.size() >= static_cast<std::size_t>(max_scene_objects)) return SceneResult::full;
        SceneObject fresh;
        fresh.id = object_id;
        s->objects.push_back(std::move(fresh));
        o = &s->objects.back();
    }
    if (model && o->model != path) {
        bury(*o); // another model: the engine object is made again
        o->model = path;
        o->sequence = 0;
        o->sequence_name.clear();
        o->cycle = 0;
        o->finished = false;
        o->skin = o->body = 0;
    }
    if (origin) for (int i = 0; i < 3; ++i) o->origin[i] = origin[i];
    if (angles) for (int i = 0; i < 3; ++i) o->angles[i] = angles[i];
    o->scale = scale;
    return SceneResult::ok;
}

SceneResult SceneStore::remove_object(Owner owner, const char* id, const char* object_id) {
    Scene* s = find(owner, id);
    if (!s) return SceneResult::no_scene;
    for (auto it = s->objects.begin(); it != s->objects.end(); ++it) {
        if (!object_id || it->id != object_id) continue;
        bury(*it);
        s->objects.erase(it);
        return SceneResult::ok;
    }
    return SceneResult::no_object;
}

SceneResult SceneStore::animate(Owner owner, const char* id, const char* object_id, const char* sequence, float rate, float cycle, SceneLoop loop) {
    if (!find(owner, id)) return SceneResult::no_scene;
    SceneObject* o = object(owner, id, object_id);
    if (!o) return SceneResult::no_object;
    if (!std::isfinite(rate) || rate < -max_scene_rate || rate > max_scene_rate || !std::isfinite(cycle) || cycle > 1.0f ||
        (sequence && !sequence_text_ok(sequence)))
        return SceneResult::invalid;
    if (sequence) {
        if (all_digits(sequence)) {
            const long n = std::strtol(sequence, nullptr, 10);
            if (n < 0 || n > 4095) return SceneResult::invalid;
            o->sequence = static_cast<int>(n);
            o->sequence_name.clear();
        } else {
            o->sequence_name = sequence;
            o->sequence = -1; // looked up by the engine side
        }
        o->finished = false;
        if (cycle < 0) o->cycle = rate < 0 ? 1.0f : 0.0f; // a new sequence starts at its beginning (or end, backwards)
    }
    o->rate = rate;
    o->loop = loop;
    if (cycle >= 0) { o->cycle = cycle; o->finished = false; }
    if (sequence || cycle >= 0) ++o->anim_rev;
    return SceneResult::ok;
}

SceneResult SceneStore::set_cycle(Owner owner, const char* id, const char* object_id, float cycle) {
    if (!find(owner, id)) return SceneResult::no_scene;
    SceneObject* o = object(owner, id, object_id);
    if (!o) return SceneResult::no_object;
    if (!std::isfinite(cycle) || cycle < 0.0f || cycle > 1.0f) return SceneResult::invalid;
    o->cycle = cycle;
    o->finished = false;
    ++o->anim_rev;
    return SceneResult::ok;
}

SceneResult SceneStore::set_skin(Owner owner, const char* id, const char* object_id, int skin, int body) {
    if (!find(owner, id)) return SceneResult::no_scene;
    SceneObject* o = object(owner, id, object_id);
    if (!o) return SceneResult::no_object;
    if (skin < -1 || skin > 255 || body < -1) return SceneResult::invalid;
    if (skin >= 0) o->skin = skin;
    if (body >= 0) o->body = body;
    return SceneResult::ok;
}

SceneResult SceneStore::set_camera(Owner owner, const char* id, const float* position, const float* angles) {
    Scene* s = find(owner, id);
    if (!s) return SceneResult::no_scene;
    if (!position) { s->camera_set = false; return SceneResult::ok; } // framed automatically again
    if (!coordinate3(position) || (angles && !coordinate3(angles))) return SceneResult::invalid;
    for (int i = 0; i < 3; ++i) { s->camera[i] = position[i]; s->camera_angles[i] = angles ? angles[i] : 0.0f; }
    s->camera_set = true;
    return SceneResult::ok;
}

SceneResult SceneStore::set_projection(Owner owner, const char* id, float fov, float ortho, float znear, float zfar) {
    Scene* s = find(owner, id);
    if (!s) return SceneResult::no_scene;
    if (!valid_scene_projection(fov, ortho, znear, zfar)) return SceneResult::invalid;
    s->fov = fov; s->ortho = ortho; s->znear = znear; s->zfar = zfar;
    return SceneResult::ok;
}

SceneResult SceneStore::set_light(Owner owner, const char* id, int n, const float* position, std::uint32_t color, float range, float intensity) {
    Scene* s = find(owner, id);
    if (!s) return SceneResult::no_scene;
    if (n < 0 || n >= max_scene_lights) return SceneResult::invalid;
    // Checked before anything changes: a refused light keeps the automatic one (audit5).
    if (position && (!coordinate3(position) || !std::isfinite(range) || range < 0 || range > max_scene_range || !std::isfinite(intensity) ||
                     intensity < 0 || intensity > max_scene_intensity))
        return SceneResult::invalid;
    if (!s->lights_set) { // the first light set by the mod replaces the automatic one
        for (auto& l : s->lights) l = SceneLight();
        s->lights_set = true;
    }
    if (!position) { s->lights[n] = SceneLight(); return SceneResult::ok; }
    SceneLight& l = s->lights[n];
    l.on = true;
    for (int i = 0; i < 3; ++i) l.position[i] = position[i];
    l.color = color; l.range = range; l.intensity = intensity;
    return SceneResult::ok;
}

SceneResult SceneStore::set_ambient(Owner owner, const char* id, std::uint32_t color) {
    Scene* s = find(owner, id);
    if (!s) return SceneResult::no_scene;
    s->ambient = color;
    return SceneResult::ok;
}

SceneResult SceneStore::set_clear(Owner owner, const char* id, bool on, std::uint32_t color) {
    Scene* s = find(owner, id);
    if (!s) return SceneResult::no_scene;
    s->clear = on;
    s->clear_color = color;
    return SceneResult::ok;
}

SceneResult SceneStore::set_tint(Owner owner, const char* id, std::uint32_t color) {
    Scene* s = find(owner, id);
    if (!s) return SceneResult::no_scene;
    s->tint = color;
    return SceneResult::ok;
}

SceneResult SceneStore::set_visible(Owner owner, const char* id, const char* object_id, bool visible) {
    Scene* s = find(owner, id);
    if (!s) return SceneResult::no_scene;
    if (!object_id) { s->visible = visible; return SceneResult::ok; }
    SceneObject* o = object(owner, id, object_id);
    if (!o) return SceneResult::no_object;
    o->visible = visible;
    return SceneResult::ok;
}

SceneResult SceneStore::set_world_light(Owner owner, const char* id, SceneWorldSource source, std::uint32_t entity, const float* point, float mix,
                                        float scale, float rate, SceneWorldTurn turn) {
    Scene* s = find(owner, id);
    if (!s) return SceneResult::no_scene;
    if (source == SceneWorldSource::off) { s->world = SceneWorldLight(); return SceneResult::ok; }
    if (source != SceneWorldSource::player && source != SceneWorldSource::entity && source != SceneWorldSource::point) return SceneResult::invalid;
    if (!valid_world_light(mix, scale, rate) || (turn != SceneWorldTurn::view && turn != SceneWorldTurn::world)) return SceneResult::invalid;
    if (source == SceneWorldSource::point && !coordinate3(point)) return SceneResult::invalid;
    if (source == SceneWorldSource::entity && entity == 0) return SceneResult::invalid;
    SceneWorldLight& w = s->world;
    const bool same = w.source == source && (source != SceneWorldSource::entity || w.entity == entity) &&
                      (source != SceneWorldSource::point || (w.point[0] == point[0] && w.point[1] == point[1] && w.point[2] == point[2]));
    if (!same) w = SceneWorldLight(); // another spot: sampled anew at the next draw
    w.source = source;
    w.entity = source == SceneWorldSource::entity ? entity : 0;
    if (source == SceneWorldSource::point) for (int i = 0; i < 3; ++i) w.point[i] = point[i];
    w.mix = mix; w.scale = scale; w.rate = rate; w.turn = turn;
    return SceneResult::ok;
}

SceneStore& scene_store() {
    static SceneStore store;
    return store;
}

// ======================================================================== the model table budget
std::string SceneModelBudget::key(const std::string& path) {
    std::string k = path;
    for (char& c : k) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return k;
}

bool SceneModelBudget::has(const std::string& path) const { return names_.count(key(path)) != 0; }

bool SceneModelBudget::allow(const std::string& path, int known, bool in_table) const {
    if (in_table || has(path)) return true; // no new slot
    if (added_ >= static_cast<std::size_t>(max_scene_new_models)) return false;
    return known < 0 || known < scene_model_table_limit;
}

void SceneModelBudget::loaded(const std::string& path, bool in_table) {
    if (names_.insert(key(path)).second && !in_table) ++added_;
}

void SceneModelBudget::reset() {
    names_.clear();
    added_ = 0;
    refused_ = 0;
}

SceneModelBudget& scene_model_budget() {
    static SceneModelBudget budget;
    return budget;
}

// ======================================================================== the engine side
struct SceneNative {
    unsigned char* object = nullptr; // CGUIClientRenderable (renderable_size bytes) + BLSE's tail
    void* model = nullptr;           // model_t*
    std::string path;
    HMODULE client = nullptr;        // the client.dll it was made with
    bool limited = false;            // its load was refused (model table limits): not tried again
};

namespace {
// ---- client.dll (Unofficial Patch 12.0 build; the same RVAs in the original 1.2 client: the
// patch edits the file in place). Each function's bytes are compared, relocated addresses masked.
constexpr std::size_t renderable_size = 0x1B0;
constexpr std::uint32_t rva_ctor = 0x189AF0, rva_dtor = 0x189C50, rva_primary_vt = 0x24EF0C, rva_secondary_vt = 0x24EEB4;
constexpr std::uint32_t rva_draw = 0x189D80, rva_bounds = 0x18AE80, rva_world_bounds = 0x18AEF0, rva_setup_bones = 0x18A020;
constexpr std::uint32_t rva_build = 0x18AA60, rva_blend = 0x18A1F0, rva_prepare = 0x18A130;
constexpr std::uint32_t rva_seqdesc = 0x8D9D0, rva_duration = 0x8C2D0, rva_seq_flags = 0x7A030;
constexpr int slot_r_setup_bones = 15, slot_r_draw = 9, slot_r_bounds = 18, slot_r_world_bounds = 19; // IClientRenderable (+4)
constexpr int slot_p_prepare = 9, slot_p_blend = 10, slot_p_build = 11, primary_slots = 14;          // CGUIClientRenderable (+0)
// Fields (object offsets; the code below reads them as checked by the patterns).
constexpr std::size_t f_sequence = 0x0C, f_instance = 0x10, f_origin = 0x14, f_angles = 0x20, f_model = 0x2C, f_cycle = 0x30,
                      f_body = 0x34, f_skin = 0x38, f_header = 0x68, f_model2 = 0x70;
const char* const p_ctor = "56 57 8B D1 33 C0 33 C9 C7 42 04 ?? ?? ?? ?? 89 42 44 89 42 48 89 42 50 89 42 4C 89 42 54 89 42";
const char* const p_dtor = "53 55 56 8B F1 57 8B 46 08 C7 06 ?? ?? ?? ?? 50 C7 46 04 ?? ?? ?? ?? E8 2A 76 04 00 83 C4 04 8B";
// DrawModel: model +0x28 and instance +0x0c of the IClientRenderable (+4), skin/body +0x34/+0x30,
// origin +0x10, angles +0x1c; retn 8 (flags, bounds).
const char* const p_draw =
    "56 8B F1 8B 46 28 85 C0 75 06 33 C0 5E C2 08 00 8B 0D ?? ?? ?? ?? 8B 01 FF 50 14 8B 0D ?? ?? ?? ?? 8B 46 28 50 8B 11 FF 12 8B 88 "
    "E4 00 00 00 F6 C5 04 74 27 66 81 7E 0C FF FF 75 3B 8B 0D ?? ?? ?? ?? 8D 46 FC F7 D8 8B 11 6A 01 1B C0 6A 00 23 C6 50 FF 52 38 66 89 "
    "46 0C EB 1C 66 8B 46 0C 66 3D FF FF 74 12 8B 0D ?? ?? ?? ?? 50 8B 11 FF 52 3C 66 C7 46 0C FF FF 8B 0D ?? ?? ?? ?? 57 8B 01 FF 50 10 "
    "8B 0D ?? ?? ?? ?? 6A 01 8B 11 FF 52 14 8B 0D ?? ?? ?? ?? 6A 01 8B 01 FF 50 74 8B 7C 24 10 8D 46 FC 57 8B 7E 30 57 8B 7E 34 57 8D 7E "
    "1C 8B 0D ?? ?? ?? ?? 57 F7 D8 8D 7E 10 8B 11 1B C0 57 8B 7E 28 23 C6 66 8B 76 0C 57 56 50 8B 44 24 2C 50 FF 52 08 8B 0D ?? ?? ?? ?? "
    "6A 00 8B F0 8B 11 FF 52 14 8B 0D ?? ?? ?? ?? 8B 01 FF 50 14 8B 0D ?? ?? ?? ?? 8B 11 FF 52 18 8B C6 5F 5E C2 08 00";
const char* const p_bounds = "53 8B 5C 24 0C 56 57 8B 7C 24 10 B8 00 00 80 BF 8B F1 89 07 89 47 04 89 47 08 B8 00 00 80 3F 89";
const char* const p_world_bounds = "83 EC 34 53 55 56 8B F1 57 8B 06 FF 50 08 8B 16 8B CE 89 44 24 10 FF 52 04 8B 7C 24 4C 8B 5C 24";
const char* const p_setup_bones = "B8 78 26 00 00 E8 D6 6E 04 00 56 8B F1 57 8B 46 FC 8D 7E FC 8B CF FF 50 24 84 C0 75 0B 5F 5E 81";
const char* const p_build = "81 EC BC 05 00 00 53 55 56 57 8B E9 B9 5E 01 00 00 33 C0 8D 7C 24 54 F3 AB 8B 45 50 8B 4D 68 89";
// Blending: sequence +0x0c, header +0x68, model +0x2c, cycle +0x30.
const char* const p_blend =
    "81 EC A8 00 00 00 53 55 56 8B F1 57 8B 46 0C 8B 4E 68 50 51 E8 C7 37 F0 FF 83 C4 08 33 FF 85 C0 75 03 89 7E 0C 8B CE E8 B4 05 00 00 "
    "8B 46 2C D9 5C 24 14 3B C7 75 06 89 7C 24 10 EB 0F 8B 0D ?? ?? ?? ?? 50 8B 11 FF 12 89 44 24 10 8B 6C 24 14 8D 9E 88 00 00 00 8B 44 "
    "24 10 57 50 E8 DF 36 F0 FF 83 C4 08 85 C0 74 1D 8B 4B 60 8B 13 55 51 52 57 8B CE E8 F8 05 00 00 D9 5C BC 58 47 83 C3 04 83 FF 18 7C "
    "D1 8B 44 24 10 68 FC FF 00 00 50 8D 4C 24 30 E8 A8 3F F0 FF D9 44 24 14 DC 0D ?? ?? ?? ?? 8B 46 0C 51 8B 8E 48 01 00 00 8D 54 24 5C "
    "D9 1C 24 51 8B 4E 30 52 50 51 8B CE E8 DF 06 00";
// Preparing the bones: model +0x70 -> header +0x68.
const char* const p_prepare = "56 8B F1 57 33 FF 8B 46 70 89 7E 68 3B C7 75 05 5F 32 C0 5E C3 8B 0D ?? ?? ?? ?? 50 8B 11 FF 12";
const char* const p_seqdesc = "53 55 56 57 8B 7C 24 14 33 ED 3B FD 0F 84 94 00 00 00 8B 5C 24 18 3B DD 0F 8C 88 00 00 00 3B 9F";
const char* const p_duration = "8B 54 24 0C 83 EC 20 8D 44 24 10 8D 4C 24 00 56 8B 74 24 2C 50 8B 44 24 2C 51 52 56 50 E8 6E FD";
const char* const p_seq_flags = "8B 44 24 08 8B 4C 24 04 50 51 E8 91 39 01 00 83 C4 08 85 C0 74 04 8B 40 08 C3 33 C0 C3";
const char* const renderable_class = ".?AVCGUIClientRenderable@@";

// ---- engine.dll: found through CreateInterface and the classes' RTTI; slot code checked.
const char* const p_get_studiomodel = "8B 44 24 04 85 C0 74 18 83 B8 88 00 00 00 03 75 0F 8B 0D ?? ?? ?? ?? 8B";
// SetupLighting: the custom lighting flag +0x28 and its state at +0x2c (the ambient cube's 6 colours
// first), 0x2d dwords cleared, 88-byte LightDesc_t.
const char* const p_setup_lighting = "83 EC 24 53 8D 59 2C 57 C6 41 28 01 33 C0 B9 2D 00 00 00 8B FB F3 AB B9";
const char* const p_lighting_off = "C6 41 28 00 C3";
const char* const p_destroy_instance = "8B 15 ?? ?? ?? ?? 8B 02 53 8B 5C 24 08 56 57 8B 3D ?? ?? ?? ?? 8B F1 8D";
const char* const p_set_blend = "8B 44 24 04 A3 ?? ?? ?? ?? C2 04 00";
const char* const p_color_modulation = "8B 44 24 04 8B 08 8B 50 04 8B 40 08 89 0D ?? ?? ?? ?? 89 15 ?? ?? ?? ??";
const char* const p_load_model = "8B 15 ?? ?? ?? ?? 8B 02 56 8B 35 ?? ?? ?? ?? 8D 0C 40 8D 0C 8E C7 01 ??";
constexpr int slot_m_studiomodel = 0, slot_m_lighting = 6, slot_m_lighting_off = 7, slot_m_destroy = 15;
constexpr int slot_v_blend = 6, slot_v_modulation = 8, slot_c_load_model = 36;
constexpr std::size_t lighting_state = 0x2C; // CModelRender: ambient cube (6 x RGB) first
// The model table (see scene_view.h). CEngineClient::LoadModel +0x2D: `mov ecx, [the loader's
// pointer]; mov edx, [ecx]; push 8; push eax; call [edx+0x14]` (CModelLoader slot 5). Slot 5 calls
// FindModel at +8; FindModel's name search runs over [this+0xC2004] slots of 0x184 bytes from this+4
// (+0x8c), its free-slot search over 0x400 slots (+0xd1), and it counts a new name there (+0xf9).
const char* const p_load_model_call = "8B 0D ?? ?? ?? ?? 8B 11 6A 08 50 FF 52 14";
constexpr std::size_t at_load_model_call = 0x2D;
const char* const p_loader_load = "8B 44 24 04 56 50 8B F1 E8 ?? ?? ?? ?? 85 C0 75 04 5E C2 08 00";
constexpr int slot_l_load = 5;
const char* const p_find_model = "53 55 8B 6C 24 0C 56 33 DB 3B EB 57 8B F1 74 06 80 7D 00 00 75 0D";
const char* const p_find_name = "8B 86 04 20 0C 00 85 C0 89 5C 24 14 7E 29 8D 7E 04";
const char* const p_find_free = "33 DB 8D 56 04 80 3A 00 89 54 24 14 74 1A 43 81 C2 84 01 00 00 81 FB 00 04 00 00";
const char* const p_find_count = "40 3D 00 04 00 00 89 86 04 20 0C 00 7E 16";
constexpr std::size_t loader_count = 0xC2004, loader_table = 4, loader_entry = 0x184;
// Light from the world (docs/research/scene-lighting.md 1.2). CModelRender slot 20 GetLightsOnModel
// (0x200A8230; scope name `mov [edx], offset name` at +0x29) calls LightcacheGet(origin, state,
// lights, minlight) (cdecl, 0x200ABF70) at +0x105. LightcacheGet starts with its cvar checks and
// calls the per-frame part (0x200AC400) at +0x1DF, which reads the world's brush data pointer at
// +0x56 (`mov eax, [world]`) without a null check: BLSE reads that pointer first.
constexpr int slot_m_lights_on_model = 20;
const char* const p_lights_on_model = "81 EC 1C 01 00 00 53 8B 9C 24 30 01 00 00 56 8B 35 ?? ?? ?? ?? 57 8B 3D ?? ?? ?? ?? 8B 07 8D 14 40 8D 14 96 BE ?? ?? ?? ?? C7 02";
constexpr std::size_t at_lights_scope = 0x29, at_lightcache_call = 0xF1;
const char* const p_lightcache_call = "6A 00 8D 94 24 24 01 00 00 52 8D 44 24 74 50 8D 4C 24 30 51 E8";
const char* const p_lightcache =
    "8B 0D ?? ?? ?? ?? 8B 01 83 EC 0C FF 50 04 84 C0 74 04 33 C0 EB 09 8B 0D ?? ?? ?? ?? 8B 41 2C 39 05 ?? ?? ?? ?? 75 69 8B 0D ?? ?? ?? ?? 8B 11 "
    "FF 52 04 84 C0 74 04 33 C0 EB 08 A1 ?? ?? ?? ?? 8B";
constexpr std::size_t at_lightcache_frame = 0x1DF;
const char* const p_lightcache_frame =
    "8B 0D ?? ?? ?? ?? 83 EC 24 55 8B 6C 24 2C 8B 45 44 3B C1 56 57 0F 84 DE 01 00 00 8A 45 20 53 8D 9D FC 00 00 00 8D 75 48 B9 2D 00 00 00 8B "
    "FB F3 A5 8B 8D D8 00 00 00 C1 E1 02 8B D1 C1 E9 02 8B F5 8D 7C 24 10 F3 A5 8B CA 83 E1 03 F3 A4 8B 7C 24 48 88 44 24 30 A1 ?? ?? ?? ?? 8B 88 "
    "44 01 00 00";
constexpr std::size_t at_world_brush = 0x57;
constexpr std::size_t lighting_state_size = 0xB4, state_light_count = 0x90, state_lights = 0x94; // LightingState_t
// The state's second 6-colour block (+0x48) is the "total" light: the cache adds every light's
// directional part to it. R_StudioSetupLighting (0x200A62F0) hands both blocks to studiorender's
// SetAmbientLightColors(cube, total) (IStudioRender slot 10), which on shader hardware draws
// cube + gamma(total) * overbright - total, then divides by mat_overbright (StudioRender.dll
// 0x2C004700 / 0x2C051D70; the gamma table is pow(x, 1/gamma) / overbright, 0x2C00FB20). A zero
// total (SetupLighting clears it; scenes' own lights do not add to it) leaves the cube linear, about
// half as bright as a model in the world. Light from the
// world therefore also writes the sampled total there. Checked: CModelRender::DrawModel (slot 2)
// calls the lighting step at +0x305; that passes CModelRender+0x2C when the custom flag (+0x28) is
// set and calls R_StudioSetupLighting at +0x21D; R_StudioSetupLighting copies the custom state's
// cube and the block at +0x48 (the loop `lea edi, [esp+5Ch]` .. `lea eax, [edi+esi]`).
constexpr std::size_t state_total = 0x48;
constexpr int slot_m_draw_model = 2;
constexpr std::size_t at_draw_lighting_call = 0x2F0, at_custom_state = 0x1F3;
const char* const p_draw_lighting_call = "50 8B 44 24 50 57 51 8B 4C 24 54 52 50 51 8D 54 24 34 52 8B CB E8";
const char* const p_custom_state = "8B 44 24 10 8A 48 28 84 C9 74 05 83 C0 2C EB 02 33 C0 8B 4C 24 70 8B 54 24 74 57 51 52 50 8B 84 24 98 00 00 00 50 8D 4E 08 51 E8";
const char* const p_studio_setup_lighting =
    "81 EC 0C 01 00 00 53 55 56 57 68 ?? ?? ?? ?? 6A 06 6A 0C 8D 44 24 68 50 E8 ?? ?? ?? ?? 8B AC 24 28 01 00 00 33 FF 3B EF 74 70 8D 54 24 14 8B "
    "F5 2B F2 8B CD 8D 44 24 18 BA 06 00 00 00 8D 49 00 8B 39 89 78 FC 8B 3C 06 89 38 8B 79 08 89 78 04 83 C1 0C 83 C0 0C 4A 75 E7 8D 7C 24 5C BB "
    "06 00 00 00 8D 04 37 50 8B CF E8 ?? ?? ?? ?? 83 C7 0C 4B 75 EF 8B 8D 90 00 00 00 89 8C 24 A4 00 00 00";
constexpr std::size_t light_desc_size = 88;

// ---- MaterialSystem.dll ("VMaterialSystem074"): forwarders to the shader API; the shader API
// slot each one jumps to is part of the pattern.
constexpr int slot_ms_clear = 56, slot_ms_mode = 70, slot_ms_identity = 81, slot_ms_ortho = 82, slot_ms_perspective = 83, slot_ms_rotate = 86,
              slot_ms_translate = 87, slot_ms_clear_color = 125;
// Slot 32 BindLocalCubemap(texture): NULL binds the texture manager's default cubemap; the bound one is
// kept at +0xF8. Models drawn with custom lighting (scenes) skip the engine's per-model bind
// (R_StudioSetupLighting binds the lightcache entry's cubemap only on the world path), so without
// this a scene model reflects whatever cubemap the last world model bound: its look changed with
// where the player stood (an item preview in an inventory). Scenes bind the default and restore.
constexpr int slot_ms_bind_cubemap = 32;
constexpr std::size_t ms_local_cubemap = 0xF8;
const char* const p_ms_bind_cubemap =
    "56 57 8B 7C 24 0C 85 FF 8B F1 74 ?? 39 BE F8 00 00 00 74 ?? 8B 0D ?? ?? ?? ?? 8B 01 FF 90 38 01 00 00 89 BE F8 00 00 00";
const char* const p_ms_clear =
    "8B 01 83 EC 08 8D 54 24 00 52 8D 54 24 08 52 FF 90 8C 00 00 00 8B 54 24 00 8B 0D ?? ?? ?? ?? 8B 01 52 8B 54 24 08 52 8B 54 24 1C 52 "
    "8B 54 24 1C 52 8B 54 24 1C 52 FF 90 F0 01 00 00 83 C4 08 C2 0C 00";
const char* const p_ms_mode = "8B 0D ?? ?? ?? ?? 8B 01 FF 60 38";
const char* const p_ms_identity = "8B 0D ?? ?? ?? ?? 8B 01 FF 60 54";
const char* const p_ms_ortho =
    "8B 54 24 30 52 8B 54 24 30 52 8B 54 24 30 52 8B 54 24 30 52 8B 54 24 30 8B 0D ?? ?? ?? ?? 52 8B 54 24 30 8B 01 52 8B 54 24 30 52 8B "
    "54 24 30 52 8B 54 24 30 52 8B 54 24 30 52 8B 54 24 30 52 8B 54 24 30 52 FF 50 5C C2 30 00";
const char* const p_ms_perspective =
    "8B 54 24 20 8B 0D ?? ?? ?? ?? 52 8B 54 24 20 8B 01 52 8B 54 24 20 52 8B 54 24 20 52 8B 54 24 20 52 8B 54 24 20 52 8B 54 24 20 52 8B "
    "54 24 20 52 FF 50 60 C2 20 00";
const char* const p_ms_rotate =
    "8B 54 24 10 8B 0D ?? ?? ?? ?? 8B 01 89 54 24 10 8B 54 24 0C 89 54 24 0C 8B 54 24 08 89 54 24 08 8B 54 24 04 89 54 24 04 FF 60 6C";
const char* const p_ms_translate =
    "8B 54 24 0C 8B 0D ?? ?? ?? ?? 8B 01 89 54 24 0C 8B 54 24 08 89 54 24 08 8B 54 24 04 89 54 24 04 FF 60 70";
const char* const p_ms_clear_color =
    "8B 54 24 10 8B 0D ?? ?? ?? ?? 8B 01 89 54 24 10 8B 54 24 0C 89 54 24 0C 8B 54 24 08 89 54 24 08 8B 54 24 04 89 54 24 04 FF A0 F8 01 "
    "00 00";

// ---- vguimatsurface.dll (the overlay's analyzed file): CMatSystemSurface slot 2 QueryInterface
// gives "MatSystemSurface001" = this + 4; there slot 3 Begin3DPaint(l, t, r, b) adds the current
// panel's offsets [+4]+[+0xc] and [+8]+[+0x10] (BLSE takes them off), slot 4 End3DPaint().
constexpr int slot_s_query = 2, slot_s_begin = 3, slot_s_end = 4;
const char* const p_begin3d =
    "53 55 56 8B F1 8B 0D ?? ?? ?? ?? 8B 01 57 6A 0A C6 86 60 01 00 00 01 FF 90 18 01 00 00 8B 0D ?? ?? ?? ?? 8B 11 FF 92 1C 01 00 00 8B "
    "0D ?? ?? ?? ?? 8B 01 6A 00 FF 90 18 01 00 00 8B 0D ?? ?? ?? ?? 8B 11 FF 92 1C 01 00 00 8B 0D ?? ?? ?? ?? 8B 01 6A 01 FF 90 18 01 00 "
    "00 8B 0D ?? ?? ?? ?? 8B 11 FF 92 1C 01 00 00 8B 44 24 18 8B 54 24 20 8B 5C 24 1C 8B 6E 08 8B 0D ?? ?? ?? ?? 8B 39 2B D0 52 8B 54 24 "
    "18 2B DA 53 8B 5E 10 03 DD 03 D8 8B 46 0C 53 03 46 04 03 C2 50 FF 97 64 01 00 00 5F 5E 5D 5B C2 10 00";
const char* const p_end3d =
    "53 56 8B F1 8B 0D ?? ?? ?? ?? 8B 01 57 6A 0A C6 86 60 01 00 00 00 FF 90 18 01 00 00 8B 0D ?? ?? ?? ?? 8B 11 FF 92 20 01 00 00 8B 0D "
    "?? ?? ?? ?? 8B 01 6A 00 FF 90 18 01 00 00 8B 0D ?? ?? ?? ?? 8B 11 FF 92 20 01 00 00 8B 0D ?? ?? ?? ?? 8B 01 6A 01 FF 90 18 01 00 00";

// Calling conventions: thiscall functions are called as fastcall with a dummy edx.
typedef void (__fastcall* CtorFn)(void*, void*);
typedef void (__fastcall* BuildFn)(void*, void*, void*, void*, float*);
typedef void (__fastcall* BoundsFn)(void*, void*, float*, float*);
typedef int (__fastcall* DrawFn)(void*, void*, int, float*);
typedef const unsigned char* (__cdecl* SeqDescFn)(const void*, int);
typedef double (__cdecl* DurationFn)(const void*, int, const float*);
typedef int (__cdecl* SeqFlagsFn)(const void*, int);
typedef const void* (__fastcall* StudiomodelFn)(void*, void*, const void*);
typedef void (__fastcall* LightingFn)(void*, void*, int, const float*, const float*);
typedef void (__fastcall* VoidFn)(void*, void*);
typedef void (__fastcall* BindCubemapFn)(void*, void*, void*);
typedef void (__fastcall* DestroyFn)(void*, void*, unsigned);
typedef void (__fastcall* FloatFn)(void*, void*, float);
typedef void (__fastcall* VecFn)(void*, void*, const float*);
typedef void* (__fastcall* LoadModelFn)(void*, void*, const char*);
typedef void (__fastcall* IntFn)(void*, void*, int);
typedef void (__fastcall* ClearFn)(void*, void*, bool, bool, bool);
typedef void (__fastcall* OrthoFn)(void*, void*, double, double, double, double, double, double);
typedef void (__fastcall* PerspectiveFn)(void*, void*, double, double, double, double);
typedef void (__fastcall* RotateFn)(void*, void*, float, float, float, float);
typedef void (__fastcall* TranslateFn)(void*, void*, float, float, float);
typedef void (__fastcall* Color4Fn)(void*, void*, unsigned char, unsigned char, unsigned char, unsigned char);
typedef void* (__fastcall* QueryFn)(void*, void*, const char*);
typedef void (__fastcall* Rect4Fn)(void*, void*, int, int, int, int);
typedef int (__cdecl* LightcacheFn)(const float*, void*, void*, float);

struct Engine {
    bool checked = false, ok = false;
    const char* reason = "not checked yet";
    HMODULE client = nullptr, engine = nullptr, materials = nullptr;
    unsigned char* client_base = nullptr;
    void* model_render = nullptr;
    void* render_view = nullptr;
    void* engine_client = nullptr;
    void* material_system = nullptr;
    const unsigned char* model_loader = nullptr; // CModelLoader (its table read for the limits); null if not recognized
    bool ambient = false; // the lighting state's layout was recognized (ambient colour)
    bool bind_cubemap = false; // BindLocalCubemap recognized: scenes reflect the neutral default cubemap
    // light from the world: null when not found or checked (scenes work without it)
    LightcacheFn lightcache = nullptr;
    const void* const* world_brush = nullptr; // the global LightcacheGet reads (null: no map)
    const char* world_reason = "3D scenes are not checked yet";
    bool world_total = false; // the custom lighting path reads the total block (+0x48): checked
    const char* world_total_reason = ""; // why not (logged)
    void* primary_copy[primary_slots + 1] = {}; // [0] the RTTI locator, then the slots (slot 11 wrapped)
    BuildFn original_build = nullptr;
    // the surface's 3D interface, checked per surface pointer
    void* surface = nullptr;
    void* surface3d = nullptr;
    bool surface_ok = false;
};
Engine eng;
void (*log_fn)(const char*) = nullptr;
unsigned long main_thread = 0;
bool draw_faulted = false;
std::size_t natives_alive = 0;

void say(const char* text) {
    log::writef("scenes: %s", text);
}

std::uintptr_t image_end(HMODULE m) {
    if (!m) return 0;
    const auto* base = reinterpret_cast<const unsigned char*>(m);
    IMAGE_DOS_HEADER dos = {};
    if (!read_bytes(base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) return 0;
    IMAGE_NT_HEADERS32 nt = {};
    if (!read_bytes(base + dos.e_lfanew, &nt, sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE) return 0;
    return reinterpret_cast<std::uintptr_t>(base) + nt.OptionalHeader.SizeOfImage;
}

void* create_interface(HMODULE module, const char* name) {
    typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);
    auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(module, "CreateInterface"));
    if (!create) return nullptr;
    __try { return create(name, nullptr); } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

void** vtable_of(const void* object) {
    void** vt = nullptr;
    if (!object || !read_bytes(object, &vt, sizeof(vt))) return nullptr;
    return vt;
}
void* slot_of(const void* object, int slot) {
    void** vt = vtable_of(object);
    void* fn = nullptr;
    if (!vt || !read_bytes(vt + slot, &fn, sizeof(fn))) return nullptr;
    return fn;
}
bool slot_in_image(const void* object, int slot, HMODULE m, const char* pattern) {
    const std::uintptr_t lo = reinterpret_cast<std::uintptr_t>(m), hi = image_end(m);
    const std::uintptr_t fn = reinterpret_cast<std::uintptr_t>(slot_of(object, slot));
    return fn >= lo && fn < hi && code_matches(reinterpret_cast<void*>(fn), pattern);
}
bool imm_is(const unsigned char* at, const void* value) {
    std::uint32_t v = 0;
    return read_bytes(at, &v, 4) && v == static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(value));
}

void __fastcall scaled_build(void* self, void* edx, void* positions, void* rotations, float* parent);

// FindModel replaced by a mod. The
// Unofficial Patch's Vampire.exe (GOG, e195b0a6: its copy at +0x86a0) and JillCrungus' Model Loader
// Fix (model-loader-fix.vtm, open source) both write a jump at FindModel and NOP
// the next 0x5F bytes; both copies search all 1024 slots instead of the first `count` and keep the
// engine's table (1024 slots of 0x184 bytes from this+4, the count at +0xC2004, the last slot when
// full). That shape (jump + 0x5F NOPs, the jump into a loaded module) is taken as such a fix: the
// table is read as the engine's. Engine Fixes' model-name cache hooks the start of UP's copy, so the
// copy's own code is not compared. `holder` gets the module the copy is in (for the log).
constexpr std::size_t find_model_nops = 0x5F;
bool replaced_find_model(const unsigned char* f, HMODULE& holder) {
    holder = nullptr;
    unsigned char head[5 + find_model_nops];
    if (!read_bytes(f, head, sizeof(head)) || head[0] != 0xE9) return false;
    for (std::size_t i = 5; i < sizeof(head); ++i)
        if (head[i] != 0x90) return false;
    std::int32_t rel = 0;
    std::memcpy(&rel, head + 1, 4);
    const std::uintptr_t target = reinterpret_cast<std::uintptr_t>(f) + 5 + static_cast<std::uintptr_t>(rel);
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(target), &m) || !m)
        return false;
    holder = m;
    return true;
}
HMODULE find_model_holder = nullptr; // set by find_model_loader when FindModel is a mod's copy

// CModelLoader, found through CEngineClient::LoadModel (see p_load_model_call); null unless every
// check passes (FindModel the engine's own, or a mod's copy as above). Not needed to draw: without it only BLSE's own limit applies.
const unsigned char* find_model_loader(HMODULE engine, const void* load_model_fn) {
    find_model_holder = nullptr;
    const std::uintptr_t lo = reinterpret_cast<std::uintptr_t>(engine), hi = image_end(engine);
    const auto* fn = static_cast<const unsigned char*>(load_model_fn);
    if (!fn || !code_matches(fn + at_load_model_call, p_load_model_call)) return nullptr;
    std::uint32_t global = 0, loader = 0;
    if (!read_bytes(fn + at_load_model_call + 2, &global, 4) || !in_range(global, 4, lo, hi)) return nullptr;
    if (!read_bytes(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(global)), &loader, 4) || !in_range(loader, loader_count + 4, lo, hi))
        return nullptr; // a static object of engine.dll
    const void* object = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(loader));
    if (!rtti_class_is(vtable_of(object), ".?AVCModelLoader@@", 0, lo, hi) || !slot_in_image(object, slot_l_load, engine, p_loader_load))
        return nullptr;
    const auto* load = static_cast<const unsigned char*>(slot_of(object, slot_l_load));
    std::int32_t rel = 0;
    if (!read_bytes(load + 9, &rel, 4)) return nullptr;
    const std::uintptr_t find = reinterpret_cast<std::uintptr_t>(load) + 13 + static_cast<std::uintptr_t>(rel);
    const auto* f = reinterpret_cast<const unsigned char*>(find);
    if (!in_range(find, 0x110, lo, hi)) return nullptr;
    if (code_matches(f, p_find_model) && code_matches(f + 0x8C, p_find_name) && code_matches(f + 0xD1, p_find_free) && code_matches(f + 0xF9, p_find_count))
        return static_cast<const unsigned char*>(object);
    return replaced_find_model(f, find_model_holder) ? static_cast<const unsigned char*>(object) : nullptr;
}

// A relative call (E8 rel32) at `at`: its target, if inside [lo, hi).
const unsigned char* call_target(const unsigned char* at, std::uintptr_t lo, std::uintptr_t hi) {
    unsigned char insn[5];
    if (!read_bytes(at, insn, sizeof(insn)) || insn[0] != 0xE8) return nullptr;
    std::int32_t rel = 0;
    std::memcpy(&rel, insn + 1, 4);
    const std::uintptr_t target = reinterpret_cast<std::uintptr_t>(at) + 5 + static_cast<std::uintptr_t>(rel);
    return in_range(target, 0x100, lo, hi) ? reinterpret_cast<const unsigned char*>(target) : nullptr;
}

// Light from the world: LightcacheGet and the world pointer it reads, through CModelRender slot 20
// (see p_lights_on_model). Null when found and checked, else why not (eng.lightcache stays null).
const char* find_lightcache(HMODULE engine, void* model_render) {
    const std::uintptr_t lo = reinterpret_cast<std::uintptr_t>(engine), hi = image_end(engine);
    if (!slot_in_image(model_render, slot_m_lights_on_model, engine, p_lights_on_model)) return "engine.dll: CModelRender::GetLightsOnModel differs";
    const auto* lights_on_model = static_cast<const unsigned char*>(slot_of(model_render, slot_m_lights_on_model));
    std::uint32_t text = 0;
    char scope[32] = {};
    const char* const scope_name = "CModelRender::GetLightsOnModel";
    if (!read_bytes(lights_on_model + at_lights_scope + 2, &text, 4) || !in_range(text, sizeof(scope), lo, hi) ||
        !read_bytes(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(text)), scope, std::strlen(scope_name) + 1) ||
        std::strcmp(scope, scope_name) != 0)
        return "engine.dll: CModelRender::GetLightsOnModel is not where it was (scope name)";
    if (!code_matches(lights_on_model + at_lightcache_call, p_lightcache_call)) return "engine.dll: GetLightsOnModel's lighting query differs";
    const unsigned char* lightcache = call_target(lights_on_model + at_lightcache_call + 20, lo, hi);
    if (!lightcache || !code_matches(lightcache, p_lightcache)) return "engine.dll: the lighting cache query (LightcacheGet) differs";
    const unsigned char* frame = call_target(lightcache + at_lightcache_frame, lo, hi);
    if (!frame || !code_matches(frame, p_lightcache_frame)) return "engine.dll: the lighting cache's per-frame part differs";
    std::uint32_t world = 0;
    if (!read_bytes(frame + at_world_brush, &world, 4) || !in_range(world, 4, lo, hi)) return "engine.dll: the world pointer is not in engine.dll";
    eng.lightcache = reinterpret_cast<LightcacheFn>(const_cast<unsigned char*>(lightcache));
    eng.world_brush = reinterpret_cast<const void* const*>(static_cast<std::uintptr_t>(world));
    return nullptr;
}

// The pattern, also where a hook recorded in the patch registry (another plugin's, made through
// BLSE, e.g. Engine Fixes) replaced its first bytes: compared as the code was before the hook.
bool code_matches_or_hooked(const unsigned char* at, const char* pattern) {
    if (code_matches(at, pattern)) return true;
    unsigned char copy[512];
    const std::size_t n = (std::strlen(pattern) + 1) / 3;
    if (!n || n > sizeof(copy) || !read_bytes(at, copy, n)) return false;
    if (!patch_registry().restore_original(reinterpret_cast<std::uintptr_t>(at), copy, n)) return false;
    return code_matches(copy, pattern);
}

// Whether the custom lighting path hands the state's total block to studiorender (see state_total).
// Null when it does, else which step differs (logged).
const char* find_lighting_total(HMODULE engine, void* model_render) {
    const std::uintptr_t lo = reinterpret_cast<std::uintptr_t>(engine), hi = image_end(engine);
    const auto* draw = static_cast<const unsigned char*>(slot_of(model_render, slot_m_draw_model));
    // BLSE's own per-entity materials (appearance.cpp) may have replaced the DrawModel slot.
    if (draw && !in_range(reinterpret_cast<std::uintptr_t>(draw), at_draw_lighting_call + 0x20, lo, hi))
        if (const void* original = appearance_original_draw_model()) draw = static_cast<const unsigned char*>(original);
    if (!draw || !in_range(reinterpret_cast<std::uintptr_t>(draw), at_draw_lighting_call + 0x20, lo, hi))
        return "CModelRender::DrawModel's slot does not point into engine.dll (another mod replaced it)";
    if (!code_matches_or_hooked(draw + at_draw_lighting_call, p_draw_lighting_call)) return "DrawModel's call to the lighting step differs";
    const unsigned char* lighting = call_target(draw + at_draw_lighting_call + 21, lo, hi);
    if (!lighting || !in_range(reinterpret_cast<std::uintptr_t>(lighting), at_custom_state + 0x40, lo, hi))
        return "the lighting step is not in engine.dll";
    if (!code_matches_or_hooked(lighting + at_custom_state, p_custom_state)) return "the lighting step's custom state differs";
    const unsigned char* setup = call_target(lighting + at_custom_state + 42, lo, hi);
    if (!setup) return "the call to R_StudioSetupLighting is not in engine.dll";
    if (!code_matches_or_hooked(setup, p_studio_setup_lighting)) return "R_StudioSetupLighting differs";
    return nullptr;
}

// The checks, once per set of loaded DLLs. Returns null when everything is usable, else why not.
const char* check_engine() {
    HMODULE client = GetModuleHandleW(L"client.dll"), engine = GetModuleHandleW(L"engine.dll"), materials = GetModuleHandleW(L"MaterialSystem.dll");
    if (!client || !engine || !materials) return "client.dll, engine.dll or MaterialSystem.dll is not loaded";
    eng.client = client; eng.engine = engine; eng.materials = materials;
    // client.dll
    auto* cb = reinterpret_cast<unsigned char*>(client);
    const std::uintptr_t clo = reinterpret_cast<std::uintptr_t>(client), chi = image_end(client);
    if (chi < clo + rva_primary_vt + 0x100) return "client.dll is smaller than the analyzed one";
    void* primary = cb + rva_primary_vt;
    void* secondary = cb + rva_secondary_vt;
    if (!rtti_class_is(primary, renderable_class, 0, clo, chi) || !rtti_class_is(secondary, renderable_class, 4, clo, chi))
        return "client.dll: CGUIClientRenderable's tables are not where they were (RTTI)";
    struct SlotCheck { void* vt; int slot; std::uint32_t rva; const char* pattern; const char* what; };
    const SlotCheck slots[] = {
        {secondary, slot_r_draw, rva_draw, p_draw, "DrawModel"},
        {secondary, slot_r_bounds, rva_bounds, p_bounds, "GetRenderBounds"},
        {secondary, slot_r_world_bounds, rva_world_bounds, p_world_bounds, "the world-space bounds"},
        {secondary, slot_r_setup_bones, rva_setup_bones, p_setup_bones, "SetupBones"},
        {primary, slot_p_build, rva_build, p_build, "the bone matrices"},
        {primary, slot_p_blend, rva_blend, p_blend, "the animation blending"},
        {primary, slot_p_prepare, rva_prepare, p_prepare, "the bone preparation"},
    };
    for (const auto& s : slots) {
        void* fn = nullptr;
        if (!read_bytes(static_cast<void**>(s.vt) + s.slot, &fn, sizeof(fn)) || fn != cb + s.rva || !code_matches(fn, s.pattern)) {
            static char why[120];
            sprintf_s(why, "client.dll: CGUIClientRenderable's %s differs", s.what);
            return why;
        }
    }
    if (!code_matches(cb + rva_ctor, p_ctor) || !imm_is(cb + rva_ctor + 0x5F, primary) || !imm_is(cb + rva_ctor + 0x66, secondary))
        return "client.dll: CGUIClientRenderable's constructor differs";
    if (!code_matches(cb + rva_dtor, p_dtor) || !imm_is(cb + rva_dtor + 0x0B, primary) || !imm_is(cb + rva_dtor + 0x13, secondary))
        return "client.dll: CGUIClientRenderable's destructor differs";
    if (!code_matches(cb + rva_seqdesc, p_seqdesc) || !code_matches(cb + rva_duration, p_duration) || !code_matches(cb + rva_seq_flags, p_seq_flags))
        return "client.dll: the sequence functions differ";
    // engine.dll
    const std::uintptr_t elo = reinterpret_cast<std::uintptr_t>(engine), ehi = image_end(engine);
    void* mr = create_interface(engine, "VEngineModel006");
    void* rv = create_interface(engine, "VEngineRenderView008");
    void* ec = create_interface(engine, "VEngineClient006");
    if (!mr || !rv || !ec) return "engine.dll: an interface is missing (VEngineModel006, VEngineRenderView008, VEngineClient006)";
    if (!rtti_class_is(vtable_of(mr), ".?AVCModelRender@@", 0, elo, ehi) || !rtti_class_is(vtable_of(rv), ".?AVCVRenderView@@", 0, elo, ehi) ||
        !rtti_class_is(vtable_of(ec), ".?AVCEngineClient@@", 0, elo, ehi))
        return "engine.dll: an interface is not the analyzed class (RTTI)";
    if (!slot_in_image(mr, slot_m_studiomodel, engine, p_get_studiomodel) || !slot_in_image(mr, slot_m_lighting, engine, p_setup_lighting) ||
        !slot_in_image(mr, slot_m_lighting_off, engine, p_lighting_off) || !slot_in_image(mr, slot_m_destroy, engine, p_destroy_instance) ||
        !scope_name_is(slot_of(mr, slot_m_destroy), 0x22, "CModelRender::DestroyInstance", elo, ehi))
        return "engine.dll: CModelRender differs";
    if (!slot_in_image(rv, slot_v_blend, engine, p_set_blend) || !slot_in_image(rv, slot_v_modulation, engine, p_color_modulation))
        return "engine.dll: CVRenderView differs";
    if (!slot_in_image(ec, slot_c_load_model, engine, p_load_model) || !scope_name_is(slot_of(ec, slot_c_load_model), 0x15, "CEngineClient::LoadModel", elo, ehi))
        return "engine.dll: CEngineClient::LoadModel differs";
    const unsigned char* loader = find_model_loader(engine, slot_of(ec, slot_c_load_model));
    // MaterialSystem.dll
    void* ms = create_interface(materials, "VMaterialSystem074");
    if (!ms) return "MaterialSystem.dll: VMaterialSystem074 is missing";
    struct MsCheck { int slot; const char* pattern; };
    const MsCheck ms_slots[] = {{slot_ms_clear, p_ms_clear}, {slot_ms_mode, p_ms_mode}, {slot_ms_identity, p_ms_identity}, {slot_ms_ortho, p_ms_ortho},
                                {slot_ms_perspective, p_ms_perspective}, {slot_ms_rotate, p_ms_rotate}, {slot_ms_translate, p_ms_translate},
                                {slot_ms_clear_color, p_ms_clear_color}};
    for (const auto& s : ms_slots)
        if (!slot_in_image(ms, s.slot, materials, s.pattern)) return "MaterialSystem.dll: a matrix or clear function differs";
    // The bone-matrix wrapper: a copy of CGUIClientRenderable's own table (with its RTTI locator).
    void** pvt = static_cast<void**>(primary);
    if (!read_bytes(pvt - 1, eng.primary_copy, sizeof(eng.primary_copy))) return "client.dll: CGUIClientRenderable's table is unreadable";
    eng.original_build = reinterpret_cast<BuildFn>(eng.primary_copy[1 + slot_p_build]);
    eng.primary_copy[1 + slot_p_build] = reinterpret_cast<void*>(&scaled_build);
    eng.client_base = cb;
    eng.model_render = mr; eng.render_view = rv; eng.engine_client = ec; eng.material_system = ms;
    eng.model_loader = loader;
    eng.ambient = true; // the SetupLighting pattern includes the lighting state's offsets
    eng.bind_cubemap = slot_in_image(ms, slot_ms_bind_cubemap, materials, p_ms_bind_cubemap); // optional
    if (!eng.bind_cubemap) say("note: MaterialSystem.dll's BindLocalCubemap differs; scene models keep the level's reflections");
    const char* world = find_lightcache(engine, mr); // optional: scenes work without it
    eng.world_reason = world ? world : "";
    eng.world_total_reason = world ? "" : find_lighting_total(engine, mr);
    eng.world_total = !world && !eng.world_total_reason;
    if (!eng.world_total_reason) eng.world_total_reason = "";
    return nullptr;
}

bool on_main() { return !main_thread || GetCurrentThreadId() == main_thread; }

bool engine_ready() {
    if (eng.checked) {
        // client.dll or engine.dll loaded again (an engine restart): check again.
        if (eng.ok && (GetModuleHandleW(L"client.dll") != eng.client || GetModuleHandleW(L"engine.dll") != eng.engine ||
                       GetModuleHandleW(L"MaterialSystem.dll") != eng.materials))
            eng = Engine();
        else
            return eng.ok;
    }
    if (!GetModuleHandleW(L"client.dll")) return false; // too early: checked again later
    eng.checked = true;
    const char* why = check_engine();
    eng.ok = why == nullptr;
    eng.reason = why ? why : "";
    if (why) {
        char line[200];
        sprintf_s(line, "unavailable: %s", why);
        say(line);
    } else {
        say("available (client.dll CGUIClientRenderable, engine and material system checked)");
        if (eng.lightcache && eng.world_total) say("light from the world: available (engine.dll LightcacheGet and the model lighting path checked)");
        else if (eng.lightcache)
        {
            char line[300];
            sprintf_s(line, "light from the world: available, but the model lighting path differs (%s): scenes get the world's light without the "
                            "engine's lighting curve (darker than models standing there)", eng.world_total_reason ? eng.world_total_reason : "");
            say(line);
        }
        else {
            char line[200];
            sprintf_s(line, "light from the world: unavailable: %s (scenes keep their own lights)", eng.world_reason);
            say(line);
        }
        if (!eng.model_loader) say("the engine's model table was not recognized: BLSE adds at most 384 new models to it in one session");
        else if (find_model_holder) {
            wchar_t path[MAX_PATH] = L"";
            char line[MAX_PATH + 120];
            GetModuleFileNameW(find_model_holder, path, MAX_PATH);
            const wchar_t* name = wcsrchr(path, L'\\');
            sprintf_s(line, "the engine's model lookup is replaced by %ls (a model loader fix); its table is read as the engine's", name ? name + 1 : path);
            say(line);
        }
    }
    return eng.ok;
}

// ---- engine calls, each guarded
float* tail_scale(void* object) { return reinterpret_cast<float*>(static_cast<unsigned char*>(object) + renderable_size); }

void __fastcall scaled_build(void* self, void* edx, void* positions, void* rotations, float* parent) {
    // Per-object scale: the model-to-world matrix's 3x3 part is scaled before the bones are built.
    // Phase 2b: per-bone overrides change `positions` / `rotations` (local bone space) here.
    const float scale = *tail_scale(self);
    if (scale != 1.0f && parent) {
        appearance_note_scaled_bones(); // the eyes are drawn with the scaled bones: their fix is needed
        float m[12];
        std::memcpy(m, parent, sizeof(m));
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) m[r * 4 + c] *= scale;
        eng.original_build(self, edx, positions, rotations, m);
        return;
    }
    eng.original_build(self, edx, positions, rotations, parent);
}

const void* studio_header(void* model) {
    if (!model) return nullptr;
    __try {
        return reinterpret_cast<StudiomodelFn>(slot_of(eng.model_render, slot_m_studiomodel))(eng.model_render, nullptr, model);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void* load_model(const char* path) {
    __try {
        return reinterpret_cast<LoadModelFn>(slot_of(eng.engine_client, slot_c_load_model))(eng.engine_client, nullptr, path);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
// The engine's model count and whether `name` has a slot already (every slot is compared, as
// FindModel compares: stricmp). False if the table is not recognized or unreadable.
bool model_table_state(const char* name, int& known, bool& in_table) {
    known = -1;
    in_table = false;
    const unsigned char* l = eng.model_loader;
    if (!l) return false;
    __try {
        const int count = *reinterpret_cast<const int*>(l + loader_count);
        if (count < 0 || count > engine_model_slots) return false;
        known = count;
        if (name && *name)
            for (int i = 0; i < engine_model_slots && !in_table; ++i) {
                const char* slot = reinterpret_cast<const char*>(l + loader_table + static_cast<std::size_t>(i) * loader_entry);
                in_table = slot[0] && !_stricmp(slot, name);
            }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { known = -1; in_table = false; return false; }
}
std::size_t limit_lines = 0;
// Whether BLSE may load `name` now (SceneModelBudget); a refusal is counted and logged (the first
// 32, then only counted). `in_table` is for SceneModelBudget::loaded.
bool may_load(const char* name, bool& in_table) {
    int known = -1;
    model_table_state(name, known, in_table);
    SceneModelBudget& budget = scene_model_budget();
    if (budget.allow(name, known, in_table)) return true;
    budget.refused();
    if (limit_lines < 32) {
        char line[400], count[48] = "an unknown number";
        if (known >= 0) sprintf_s(count, "%d", known);
        std::snprintf(line, sizeof(line), "%.127s not loaded: the engine knows %s of %d models and BLSE added %u (BLSE adds no new model from %d, nor more than %d)%s",
                      name, count, engine_model_slots, static_cast<unsigned>(budget.added()), scene_model_table_limit, max_scene_new_models,
                      ++limit_lines == 32 ? "; further refusals are only counted (blse_debug)" : "");
        say(line);
    }
    return false;
}
// LoadModel within the limits: null if refused (`refused` set) or the load failed.
void* load_model_limited(const char* name, bool& refused) {
    bool in_table = false;
    refused = !may_load(name, in_table);
    if (refused) return nullptr;
    void* model = load_model(name);
    if (model) scene_model_budget().loaded(name, in_table);
    return model;
}
// Included animation models ($includemodel, e.g. a character's npc_allsequences.mdl). The engine
// links them while it loads a model (CModelLoader::LoadModel -> chaining, engine rva 0xccf0), but only
// those it can load at that moment, and it retries on every later load of the same model. This loads
// each unlinked one (and theirs, a few levels deep) and returns true when the model should be loaded
// again so the engine links them. Entry: 0x74 bytes, +0 name offset (from the entry), +4 the link,
// +8 first sequence number, +12 how many.
bool load_includes(const void* header, const char* model, int depth) {
    if (!header || depth > 4) return false;
    const auto* h = static_cast<const unsigned char*>(header);
    std::int32_t includes = 0, table = 0, length = 0;
    if (!read_bytes(h + 0x194, &includes, 4) || !read_bytes(h + 0x198, &table, 4) || !read_bytes(h + 0x8C, &length, 4)) return false;
    if (includes <= 0 || includes >= 256 || !studio_table_fits(includes, table, 0x74, length)) return false; // the whole table inside the model
    bool loaded = false;
    for (int i = 0; i < includes; ++i) {
        const unsigned char* e = h + table + i * 0x74;
        std::int32_t entry[4] = {};
        if (!read_bytes(e, entry, sizeof(entry))) break;
        if (entry[1] != 0 && entry[3] > 0) continue; // linked already
        char name[128] = {};
        if (entry[0] <= 0 || table + i * 0x74 + entry[0] >= length || !read_bytes(e + entry[0], name, sizeof(name) - 1)) continue;
        name[sizeof(name) - 1] = 0;
        if (!name[0]) continue;
        bool refused = false;
        const void* sub = studio_header(load_model_limited(name, refused));
        char line[400];
        if (refused) continue; // logged; the model draws without that include's sequences
        if (!sub) {
            std::snprintf(line, sizeof(line), "%s: its included animation model %s could not be loaded", model, name);
            say(line);
            continue;
        }
        if (load_includes(sub, name, depth + 1)) load_model(name);
        std::snprintf(line, sizeof(line), "%s: loaded its included animation model %s", model, name);
        say(line);
        loaded = true;
    }
    return loaded;
}
// Loads a model with its included animation models linked; returns its header. Null with `refused`
// set when the model table limits refuse the model.
const void* load_linked(const char* path, void** model_out, bool& refused) {
    if (model_out) *model_out = nullptr;
    void* model = load_model_limited(path, refused);
    if (refused) return nullptr;
    const void* header = studio_header(model);
    if (header && load_includes(header, path, 0)) {
        model = load_model(path); // the engine links the includes on this load
        header = studio_header(model);
    }
    if (model_out) *model_out = model;
    return header;
}
bool make_renderable(unsigned char* object) {
    __try {
        reinterpret_cast<CtorFn>(eng.client_base + rva_ctor)(object, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool destroy_renderable(unsigned char* object) {
    __try {
        reinterpret_cast<CtorFn>(eng.client_base + rva_dtor)(object, nullptr); // also drops its model instance
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool destroy_instance(unsigned char* object) {
    __try {
        unsigned short& instance = *reinterpret_cast<unsigned short*>(object + f_instance);
        if (instance != 0xFFFF)
            reinterpret_cast<DestroyFn>(slot_of(eng.model_render, slot_m_destroy))(eng.model_render, nullptr, instance);
        instance = 0xFFFF;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// The model file must exist and be a studio model ("IDST"); a missing one would be drawn as
// models/error.mdl (and without that file the engine stops the game).
SceneResult check_model_file(const std::string& path) {
    if (!game_files_available()) return SceneResult::ok; // cannot tell (logged at start); the loader decides
    unsigned char head[4] = {};
    unsigned total = 0;
    if (read_game_file_start(path.c_str(), head, 4, total) < 4) return SceneResult::missing_model;
    return std::memcmp(head, "IDST", 4) == 0 ? SceneResult::ok : SceneResult::not_studio;
}

void free_native(SceneNative* n, bool call_game) {
    if (!n) return;
    if (n->object) {
        if (call_game && eng.ok && n->client == eng.client && n->client == GetModuleHandleW(L"client.dll")) destroy_renderable(n->object);
        ::operator delete(n->object);
        --natives_alive;
    }
    delete n;
}

// Loads (or reloads after a level change dropped it) the object's model and makes its renderable.
SceneResult ensure_native(SceneObject& o, const void** header_out) {
    if (header_out) *header_out = nullptr;
    if (!engine_ready()) return SceneResult::unavailable;
    if (o.native && o.native->client != eng.client) { free_native(o.native, false); o.native = nullptr; }
    if (!o.native) {
        const SceneResult file = check_model_file(o.model);
        if (file != SceneResult::ok) return file;
        auto* n = new SceneNative();
        n->path = o.model;
        n->client = eng.client;
        n->object = static_cast<unsigned char*>(::operator new(renderable_size + 16, std::nothrow));
        if (!n->object) { delete n; return SceneResult::full; }
        std::memset(n->object, 0, renderable_size + 16);
        ++natives_alive;
        if (!make_renderable(n->object)) {
            ::operator delete(n->object);
            --natives_alive;
            n->object = nullptr;
            delete n;
            say("the renderable could not be made; scenes are off");
            eng.ok = false;
            eng.reason = "a fault while making a renderable";
            return SceneResult::unavailable;
        }
        *reinterpret_cast<void***>(n->object) = &eng.primary_copy[1]; // the wrapped table (scale)
        *tail_scale(n->object) = 1.0f;
        o.native = n;
    }
    SceneNative* n = o.native;
    if (n->limited) return SceneResult::model_limit; // refused once: not every frame again
    const void* header = studio_header(n->model);
    if (!header) { // first use (or a failed load before): GetStudiomodel re-caches dropped data itself
        void* model = nullptr;
        bool refused = false;
        header = load_linked(n->path.c_str(), &model, refused);
        if (refused) {
            n->limited = true;
            return SceneResult::model_limit;
        }
        if (!header) {
            n->model = nullptr;
            *reinterpret_cast<void**>(n->object + f_model) = nullptr;
            return SceneResult::not_studio;
        }
        if (model != n->model) destroy_instance(n->object); // an instance belongs to the old model data
        n->model = model;
        *reinterpret_cast<void**>(n->object + f_model) = model;
        *reinterpret_cast<void**>(n->object + f_model2) = model;
        *reinterpret_cast<const void**>(n->object + f_header) = header;
    }
    if (header_out) *header_out = header;
    return SceneResult::ok;
}

// ---- sequences (client.dll functions; included animation models count)
const unsigned char* seqdesc(const void* header, int index) {
    __try { return reinterpret_cast<SeqDescFn>(eng.client_base + rva_seqdesc)(header, index); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
float seq_duration(const void* header, int index) {
    float pose[24] = {};
    __try { return static_cast<float>(reinterpret_cast<DurationFn>(eng.client_base + rva_duration)(header, index, pose)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0.0f; }
}
bool seq_loops(const void* header, int index) {
    __try { return (reinterpret_cast<SeqFlagsFn>(eng.client_base + rva_seq_flags)(header, index) & 1) != 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// How many sequence numbers to try: the model's own plus each included model's range
// (studiohdr +0x110 count, +0x194 includes, +0x198 their table: 0x74 bytes, +8 base, +12 count).
int sequence_limit(const void* header) {
    const auto* h = static_cast<const unsigned char*>(header);
    std::int32_t own = 0, includes = 0, table = 0, length = 0;
    if (!read_bytes(h + 0x110, &own, 4) || !read_bytes(h + 0x194, &includes, 4) || !read_bytes(h + 0x198, &table, 4) || !read_bytes(h + 0x8C, &length, 4))
        return 0;
    int limit = own > 0 ? own : 0;
    if (includes > 0 && includes < 256 && studio_table_fits(includes, table, 0x74, length)) {
        for (int i = 0; i < includes; ++i) {
            std::int32_t base_count[2] = {};
            if (!read_bytes(h + table + i * 0x74 + 8, base_count, 8)) break;
            if (base_count[0] < 0 || base_count[1] <= 0 || base_count[0] > 4096 || base_count[1] > 4096) continue; // unlinked: 0x7fffffff, 0
            if (base_count[0] + base_count[1] > limit) limit = base_count[0] + base_count[1];
        }
    }
    return limit > 4096 ? 4096 : limit;
}
// A sequence's texts: its name (+0) and its activity's name (+4), both offsets from the sequence.
bool seq_text(const unsigned char* desc, int field, std::string& out) {
    std::int32_t at = 0;
    char name[64] = {};
    if (!desc || !read_bytes(desc + field, &at, 4) || at <= 0 || at > 0x1000000 || !read_bytes(desc + at, name, sizeof(name) - 1)) return false;
    out.assign(name, strnlen(name, sizeof(name) - 1));
    return true;
}
bool seq_name(const unsigned char* desc, std::string& out) { return seq_text(desc, 0, out); }
// By name; else the first with that activity.
int find_sequence(const void* header, const std::string& name) {
    const int limit = sequence_limit(header);
    for (int field : {0, 4})
        for (int i = 0; i < limit; ++i) {
            std::string s;
            if (seq_text(seqdesc(header, i), field, s) && !_stricmp(s.c_str(), name.c_str())) return i;
        }
    return -1;
}
// Resolves a sequence asked for by name; false if the model has none (the object keeps sequence 0).
bool resolve_sequence(SceneObject& o, const void* header) {
    if (o.sequence >= 0 && o.sequence_name.empty()) return seqdesc(header, o.sequence) != nullptr;
    const int s = find_sequence(header, o.sequence_name);
    if (s < 0) {
        char line[200];
        sprintf_s(line, "%s has no sequence '%.63s'", o.model.c_str(), o.sequence_name.c_str());
        say(line);
        o.sequence_name.clear();
        o.sequence = 0;
        return false;
    }
    o.sequence = s;
    o.sequence_name.clear();
    return true;
}

// ---- drawing
struct DrawItem { unsigned char* object; float origin[3]; };
struct DrawPlan {
    int l, t, r, b;
    float fov, ortho, znear, zfar, aspect;
    float camera[3], angles[3];
    bool clear;
    unsigned char clear_rgba[4];
    float modulation[3], blend;
    bool ambient;
    float ambient_cube[6][3];           // added to the engine's cube: the ambient colour (+ the world's)
    bool total;                         // light from the world: total_cube goes to the state's total block
    float total_cube[6][3];
    int light_count;
    float lights[max_scene_lights + max_world_lights][22]; // LightDesc_t, 88 bytes: the scene's, then the world's
    int count;
    DrawItem items[max_scene_objects];
};

bool surface_3d(void* surface) {
    if (surface == eng.surface) return eng.surface_ok;
    eng.surface = surface;
    eng.surface_ok = false;
    eng.surface3d = nullptr;
    HMODULE m = GetModuleHandleW(L"vguimatsurface.dll");
    if (!m) return false;
    void* iface = nullptr;
    __try {
        iface = reinterpret_cast<QueryFn>(slot_of(surface, slot_s_query))(surface, nullptr, "MatSystemSurface001");
    } __except (EXCEPTION_EXECUTE_HANDLER) { iface = nullptr; }
    if (iface != static_cast<unsigned char*>(surface) + 4 || !slot_in_image(iface, slot_s_begin, m, p_begin3d) || !slot_in_image(iface, slot_s_end, m, p_end3d)) {
        say("unavailable: vguimatsurface.dll's 3D painting differs");
        return false;
    }
    eng.surface3d = iface;
    eng.surface_ok = true;
    return true;
}

// The material system's matrices for the scene's camera (Source's view setup: -90 about X, 90
// about Z, then the camera's roll, pitch and yaw, then its position).
void setup_camera(const DrawPlan& p) {
    void* ms = eng.material_system;
    reinterpret_cast<IntFn>(slot_of(ms, slot_ms_mode))(ms, nullptr, 1); // projection
    reinterpret_cast<VoidFn>(slot_of(ms, slot_ms_identity))(ms, nullptr);
    if (p.ortho > 0) {
        const double hh = p.ortho * 0.5, hw = hh * p.aspect;
        // Ortho(left, top, right, bottom, near, far): the shader API swaps top and bottom.
        reinterpret_cast<OrthoFn>(slot_of(ms, slot_ms_ortho))(ms, nullptr, -hw, -hh, hw, hh, p.znear, p.zfar);
    } else {
        reinterpret_cast<PerspectiveFn>(slot_of(ms, slot_ms_perspective))(ms, nullptr, p.fov, p.aspect, p.znear, p.zfar);
    }
    reinterpret_cast<IntFn>(slot_of(ms, slot_ms_mode))(ms, nullptr, 0); // view
    reinterpret_cast<VoidFn>(slot_of(ms, slot_ms_identity))(ms, nullptr);
    const RotateFn rotate = reinterpret_cast<RotateFn>(slot_of(ms, slot_ms_rotate));
    rotate(ms, nullptr, -90.0f, 1, 0, 0);
    rotate(ms, nullptr, 90.0f, 0, 0, 1);
    rotate(ms, nullptr, -p.angles[2], 1, 0, 0);
    rotate(ms, nullptr, -p.angles[0], 0, 1, 0);
    rotate(ms, nullptr, -p.angles[1], 0, 0, 1);
    reinterpret_cast<TranslateFn>(slot_of(ms, slot_ms_translate))(ms, nullptr, -p.camera[0], -p.camera[1], -p.camera[2]);
}

void draw_items(const DrawPlan& p) {
    void* ms = eng.material_system;
    void* mr = eng.model_render;
    void* rv = eng.render_view;
    if (p.clear) reinterpret_cast<Color4Fn>(slot_of(ms, slot_ms_clear_color))(ms, nullptr, p.clear_rgba[0], p.clear_rgba[1], p.clear_rgba[2], p.clear_rgba[3]);
    reinterpret_cast<ClearFn>(slot_of(ms, slot_ms_clear))(ms, nullptr, p.clear, true, false); // depth only, unless a clear colour is set
    reinterpret_cast<VecFn>(slot_of(rv, slot_v_modulation))(rv, nullptr, p.modulation);
    reinterpret_cast<FloatFn>(slot_of(rv, slot_v_blend))(rv, nullptr, p.blend);
    const LightingFn lighting = reinterpret_cast<LightingFn>(slot_of(mr, slot_m_lighting));
    // Keep the map's local cubemap bound so $envmap ("env_cubemap") weapons don't render missing-cubemap purple.
    for (int i = 0; i < p.count; ++i) {
        unsigned char* object = p.items[i].object;
        lighting(mr, nullptr, p.light_count, &p.lights[0][0], p.items[i].origin); // lights are evaluated at the object
        if (p.ambient) {
            float* cube = reinterpret_cast<float*>(static_cast<unsigned char*>(mr) + lighting_state);
            for (int side = 0; side < 6; ++side) for (int c = 0; c < 3; ++c) cube[side * 3 + c] += p.ambient_cube[side][c];
        }
        if (p.total) { // the world's total light, for studiorender's lighting curve (see state_total)
            float* total = reinterpret_cast<float*>(static_cast<unsigned char*>(mr) + lighting_state + state_total);
            for (int side = 0; side < 6; ++side) for (int c = 0; c < 3; ++c) total[side * 3 + c] += p.total_cube[side][c];
        }
        void* renderable = object + 4;
        float bounds[6] = {};
        reinterpret_cast<BoundsFn>(slot_of(renderable, slot_r_world_bounds))(renderable, nullptr, bounds, bounds + 3);
        reinterpret_cast<DrawFn>(slot_of(renderable, slot_r_draw))(renderable, nullptr, 1 /* STUDIO_RENDER */, bounds);
    }
    reinterpret_cast<VoidFn>(slot_of(mr, slot_m_lighting_off))(mr, nullptr);
    const float white[3] = {1, 1, 1};
    reinterpret_cast<VecFn>(slot_of(rv, slot_v_modulation))(rv, nullptr, white);
    reinterpret_cast<FloatFn>(slot_of(rv, slot_v_blend))(rv, nullptr, 1.0f);
}

// Begin3DPaint .. End3DPaint around the drawing; false on a fault (End3DPaint is still tried).
bool run_plan(const DrawPlan& p) {
    void* s3 = eng.surface3d;
    bool begun = false;
    __try {
        const int* offsets = reinterpret_cast<const int*>(static_cast<unsigned char*>(s3) + 4); // [+4] [+8] [+0xc] [+0x10]
        const int ox = offsets[0] + offsets[2], oy = offsets[1] + offsets[3];
        reinterpret_cast<Rect4Fn>(slot_of(s3, slot_s_begin))(s3, nullptr, p.l - ox, p.t - oy, p.r - ox, p.b - oy);
        begun = true;
        setup_camera(p);
        draw_items(p);
        reinterpret_cast<VoidFn>(slot_of(s3, slot_s_end))(s3, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (begun) {
            __try { reinterpret_cast<VoidFn>(slot_of(eng.model_render, slot_m_lighting_off))(eng.model_render, nullptr); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            __try { reinterpret_cast<VoidFn>(slot_of(s3, slot_s_end))(s3, nullptr); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        return false;
    }
}

bool object_bounds(unsigned char* object, float mins[3], float maxs[3]) {
    __try {
        void* renderable = object + 4;
        reinterpret_cast<BoundsFn>(slot_of(renderable, slot_r_bounds))(renderable, nullptr, mins, maxs);
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(mins[i]) || !std::isfinite(maxs[i]) || std::fabs(mins[i]) > max_scene_coordinate || std::fabs(maxs[i]) > max_scene_coordinate)
                return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

float channel(std::uint32_t color, int shift) { return static_cast<float>((color >> shift) & 0xFF) / 255.0f; }

void fill_light(float* d, const float position[3], std::uint32_t color, float range, float intensity) {
    std::memset(d, 0, 22 * sizeof(float));
    for (int i = 0; i < 3; ++i) d[i] = position[i];
    d[3] = channel(color, 24) * intensity;
    d[4] = channel(color, 16) * intensity;
    d[5] = channel(color, 8) * intensity;
    const int point = 1;
    std::memcpy(&d[10], &point, 4); // type: point
    d[15] = range > 0 ? range : 4096.0f;
    d[16] = 1.0f;                   // constant attenuation, as the game's model panel sets it
}

long long now_ticks() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
double tick_seconds(long long ticks) {
    static long long frequency = 0;
    if (!frequency) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); frequency = f.QuadPart ? f.QuadPart : 1; }
    return static_cast<double>(ticks) / static_cast<double>(frequency);
}

// ---- light from the world: sampling (main thread, while a scene is drawn)
// 0 sampled, 1 no map loaded, 2 a fault in the engine's code.
int query_lightcache(const float where[3], unsigned char* state) {
    __try {
        if (!*eng.world_brush) return 1; // LightcacheGet's per-frame part reads it without a check
        eng.lightcache(where, state, nullptr, 0.0f);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 2; }
}

void world_light_lost(SceneWorldLight& w, const char* why) {
    w.active = false;
    w.shown_set = false; // the next sample is shown at once, not faded in from an old place
    w.status = why;
}

void take_world_sample(SceneWorldLight& w) {
    if (!eng.lightcache) return world_light_lost(w, eng.world_reason && *eng.world_reason ? eng.world_reason : "unavailable");
    if (!level_running()) return world_light_lost(w, "no level is running");
    float where[3] = {0, 0, 0};
    if (w.source == SceneWorldSource::point) {
        std::memcpy(where, w.point, sizeof(where));
    } else if (split_role() == split_screen && split_linked()) {
        if (!w.remote_pos_known) return world_light_lost(w, "waiting for the world's process");
        if (!w.remote_pos_valid)
            return world_light_lost(w, w.source == SceneWorldSource::player ? "the player is not in the level" : "the entity does not exist");
        std::memcpy(where, w.remote_pos, sizeof(where));
    } else if (!entity_position(w.source == SceneWorldSource::player ? 1u : w.entity, where)) {
        return world_light_lost(w, w.source == SceneWorldSource::player ? "the player is not in the level" : "the entity does not exist");
    }
    alignas(8) unsigned char state[lighting_state_size + 16] = {};
    const int r = query_lightcache(where, state);
    if (r == 1) return world_light_lost(w, "no map is loaded");
    if (r == 2) {
        eng.lightcache = nullptr; // not tried again until the game DLLs are checked again (restart)
        eng.world_reason = "a fault in the engine's lighting query (off until the game restarts)";
        say("light from the world: a fault in the engine's lighting query; it is off until the game restarts (scenes keep their own lights)");
        return world_light_lost(w, eng.world_reason);
    }
    float cube[6][3], total[6][3];
    std::memcpy(cube, state, sizeof(cube));
    std::memcpy(total, state + state_total, sizeof(total));
    for (auto& side : cube)
        for (float& c : side) if (!std::isfinite(c) || c < 0.0f || c > 1.0e4f) c = 0.0f;
    for (auto& side : total)
        for (float& c : side) if (!std::isfinite(c) || c < 0.0f || c > 1.0e4f) c = 0.0f;
    std::int32_t count = 0;
    std::memcpy(&count, state + state_light_count, 4);
    if (count < 0) count = 0;
    if (count > max_world_lights) count = max_world_lights;
    int n = 0;
    for (int i = 0; i < count; ++i) {
        std::uint32_t at = 0;
        std::memcpy(&at, state + state_lights + 4 * i, 4);
        float* d = w.lights[n];
        if (!at || !read_bytes(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(at)), d, light_desc_size)) continue;
        for (int k = 0; k < 3; ++k) d[k] -= where[k]; // kept relative to the sampled point
        ++n;
    }
    std::memcpy(w.cube, cube, sizeof(cube));
    std::memcpy(w.total, total, sizeof(total));
    w.light_count = n;
    std::memcpy(w.where, where, sizeof(where));
    float view[3], angles[3];
    if (camera_view(view, angles)) w.view_yaw = angles[1];
    w.active = true;
    w.status.clear();
}

// Messages between the two processes (split mode) about scenes.
enum : std::uint8_t {
    scene_op_upsert = 1,
    scene_op_remove = 2,
    scene_op_clear = 3,
    scene_op_status = 4,
    scene_op_world_pos = 5,
    scene_op_ask_pos = 6,    // window -> world: where is the player / the entity (a scene made in the window)
    scene_op_answer_pos = 7, // world -> window
};

// Split mode, a scene made here in the window's process (a plugin, a script of a split-aware mod):
// the player and the entities live in the other process, so it is asked before every sample. The
// answer comes a frame or two later and is used by the next sample. Scenes of scripts in the world
// get theirs sent (scenes_world_tick).
void ask_world_position(const Scene& s, long long now) {
    const SceneWorldLight& w = s.world;
    if (s.owner == remote_python_owner || split_role() != split_screen || !split_linked()) return;
    if (w.source != SceneWorldSource::player && w.source != SceneWorldSource::entity) return;
    if (w.sampled && tick_seconds(now - w.sampled) < 1.0 / w.rate) return;
    LinkWriter out;
    out.u8(scene_op_ask_pos);
    out.u32(static_cast<std::uint32_t>(s.owner));
    out.str(s.id);
    out.u8(static_cast<std::uint8_t>(w.source));
    out.u32(w.entity);
    split_bridge_send("scene", out);
}

// Samples at most w.rate times a second; the cube drawn follows the samples.
void update_world_light(SceneWorldLight& w, long long now, double seconds) {
    if (w.source == SceneWorldSource::off) return;
    if (!w.sampled || tick_seconds(now - w.sampled) >= 1.0 / w.rate) {
        w.sampled = now;
        take_world_sample(w);
    }
    if (!w.active) return;
    if (!w.shown_set) {
        std::memcpy(w.shown, w.cube, sizeof(w.shown));
        std::memcpy(w.shown_total, w.total, sizeof(w.shown_total));
        w.shown_set = true;
    } else {
        follow_cube(w.shown, w.cube, seconds, world_follow_seconds);
        follow_cube(w.shown_total, w.total, seconds, world_follow_seconds);
    }
}

void bury_all_natives(bool call_game) {
    for (auto& s : scene_store().scenes())
        for (auto& o : s.objects) { free_native(o.native, call_game); o.native = nullptr; }
    for (SceneNative* n : scene_store().graveyard()) free_native(n, call_game);
    scene_store().graveyard().clear();
}
} // namespace

void init_scenes(void (*log)(const char*), unsigned long thread) {
    log_fn = log;
    main_thread = thread;
}

namespace {
bool scene_split_wired = false;
bool remote_scenes_status_known = false;
bool remote_scenes_ok = true;
std::string remote_scenes_reason;
}

bool scenes_available(const char** reason) {
    if (split_role() == split_world) {
        if (!split_linked()) {
            if (reason) *reason = "the game window's process is not connected";
            return false;
        }
        const bool ok = !remote_scenes_status_known || remote_scenes_ok;
        if (reason) *reason = ok ? "" : remote_scenes_reason.c_str();
        return ok;
    }
    const bool ok = on_main() && engine_ready();
    if (reason) *reason = ok ? "" : !on_main() ? "not the main thread" : eng.checked ? eng.reason : "the game is not loaded yet";
    return ok;
}

bool scene_world_light_available(const char** reason) {
    const char* why = nullptr;
    const bool scenes = scenes_available(&why);
    const bool ok = scenes && eng.lightcache != nullptr;
    if (reason) *reason = ok ? "" : !scenes ? why : eng.world_reason;
    return ok;
}

void scenes_tick() {
    if (!on_main()) return;
    try { scene_store().sync(hud_overlay()); } catch (...) {}
    auto& grave = scene_store().graveyard();
    if (grave.empty()) return;
    const bool call_game = eng.ok;
    for (SceneNative* n : grave) free_native(n, call_game);
    grave.clear();
}

void scenes_client_shutdown() {
    if (!on_main()) return;
    try { bury_all_natives(eng.ok); } catch (...) {}
    eng = Engine(); // client.dll goes away: everything is checked again with the next one
}

void scenes_engine_restart() {
    if (split_role() == split_world) {
        scene_store().remove_owner(python_owner);
        scene_bridge_clear(python_owner);
        return;
    }
    try { bury_all_natives(false); } catch (...) {} // left over only if the shutdown call did not run: never call old code
    for (auto& s : scene_store().scenes()) { // light from the world: sampled anew from the new engine
        world_light_lost(s.world, "not sampled yet");
        s.world.sampled = 0;
    }
    eng = Engine();
    draw_faulted = false;
    scene_model_budget().reset(); // the engine's shutdown emptied its model table (CModelLoader slot 1)
    limit_lines = 0;
}

void scene_counts(std::size_t& scenes, std::size_t& objects, std::size_t& natives) {
    scenes = scene_store().scenes().size();
    objects = 0;
    for (const auto& s : scene_store().scenes()) objects += s.objects.size();
    natives = natives_alive;
}

void scene_model_counts(std::size_t& added, int& engine_known, std::size_t& refused) {
    added = scene_model_budget().added();
    refused = scene_model_budget().refused_count();
    bool in_table = false;
    engine_known = -1;
    if (on_main() && engine_ready()) model_table_state(nullptr, engine_known, in_table);
}

// ======================================================================== the API
SceneResult scene_set(Owner owner, const char* id, float x, float y, float w, float h) {
    if (owner != python_owner &&
        split_refuse_window_feature("3D scenes", "this is the world process of the split; scenes are drawn by the game window's process"))
        return SceneResult::unavailable;
    if (!valid_scene_id(id)) return SceneResult::invalid;
    SceneStore& store = scene_store();
    store.sync(hud_overlay());
    if (!store.find(owner, id) && store.scenes().size() >= static_cast<std::size_t>(max_scenes)) return SceneResult::full;
    const HudSet r = hud_overlay().set_scene(owner, id, x, y, w, h);
    if (r == HudSet::invalid) return SceneResult::invalid;
    if (r == HudSet::full) return SceneResult::full;
    if (!store.add(owner, id)) { hud_overlay().remove(owner, id); return SceneResult::full; }
    if (split_role() == split_world && owner == python_owner) {
        hud_bridge_sync_element(hud_overlay(), owner, id, false);
        scene_bridge_sync(owner, id);
    }
    return SceneResult::ok;
}

SceneResult scene_model(Owner owner, const char* id, const char* object_id, const char* model, const float* origin, const float* angles, float scale) {
    SceneStore& store = scene_store();
    store.sync(hud_overlay());
    if (model) { // check the file before anything changes
        std::string path;
        if (!scene_model_path(model, path)) return SceneResult::invalid;
        if (!store.find(owner, id)) return SceneResult::no_scene;
        if (on_main()) {
            const SceneResult file = check_model_file(path);
            if (file != SceneResult::ok) {
                char line[240];
                sprintf_s(line, "%s: %s", path.c_str(), describe(file));
                say(line);
                return file;
            }
            bool in_table = false; // a new model past the model table limits: refused before anything changes
            if (split_role() != split_world && engine_ready() && !may_load(path.c_str(), in_table)) return SceneResult::model_limit;
        }
    }
    const SceneResult r = store.set_object(owner, id, object_id, model, origin, angles, scale);
    if (r != SceneResult::ok) return r;
    SceneObject* o = store.object(owner, id, object_id);
    if (!o) return SceneResult::no_object;
    if (split_role() == split_world && owner == python_owner) {
        scene_bridge_sync(owner, id);
        return SceneResult::ok;
    }
    if (on_main() && engine_ready()) { // load now, so a mod can preload when its screen opens
        const void* header = nullptr;
        const SceneResult made = ensure_native(*o, &header);
        if (made != SceneResult::ok && made != SceneResult::unavailable) {
            char line[240];
            sprintf_s(line, "%s: %s", o->model.c_str(), describe(made));
            say(line);
        }
        if (o->native && o->native->object) *tail_scale(o->native->object) = o->scale;
    }
    return SceneResult::ok;
}

SceneResult scene_animate(Owner owner, const char* id, const char* object_id, const char* sequence, float rate, float cycle, SceneLoop loop) {
    SceneStore& store = scene_store();
    const SceneResult r = store.animate(owner, id, object_id, sequence, rate, cycle, loop);
    if (r != SceneResult::ok) return r;
    if (split_role() == split_world && owner == python_owner) {
        scene_bridge_sync(owner, id);
        return SceneResult::ok;
    }
    if (!sequence) return r;
    SceneObject* o = store.object(owner, id, object_id);
    if (!o || !on_main() || !engine_ready()) return r; // resolved when drawn
    const void* header = nullptr;
    if (ensure_native(*o, &header) != SceneResult::ok || !header) return r;
    return resolve_sequence(*o, header) ? SceneResult::ok : SceneResult::no_sequence;
}

SceneResult scene_skin(Owner owner, const char* id, const char* object_id, int skin, int body) {
    SceneStore& store = scene_store();
    SceneObject* o = store.object(owner, id, object_id);
    if (o && skin >= 0 && split_role() != split_world && on_main() && engine_ready()) { // check the skin against the model
        const void* header = nullptr;
        if (ensure_native(*o, &header) == SceneResult::ok && header) {
            std::int32_t skins = 0;
            if (read_bytes(static_cast<const unsigned char*>(header) + 0x138, &skins, 4) && skins > 0 && skin >= skins) return SceneResult::invalid;
        }
    }
    const SceneResult r = store.set_skin(owner, id, object_id, skin, body);
    if (r == SceneResult::ok && split_role() == split_world && owner == python_owner) scene_bridge_sync(owner, id);
    return r;
}

namespace {
// The model's body groups (studiohdr +0x140 count, +0x144 table of 16-byte entries: +0 name offset,
// +4 sub-models, +8 base), bounded by the header's length (+0x8c in Bloodlines: the name is 128
// bytes; +0x4c lies inside the name).
struct GroupInfo { std::string name; int count, base; };
bool read_body_groups(const void* header, std::vector<GroupInfo>& out) {
    out.clear();
    const auto* h = static_cast<const unsigned char*>(header);
    std::int32_t count = 0, table = 0, length = 0;
    if (!read_bytes(h + 0x140, &count, 4) || !read_bytes(h + 0x144, &table, 4) || !read_bytes(h + 0x8C, &length, 4)) return false;
    if (count < 0 || count > 64 || !studio_table_fits(count, table, 16, length)) return false;
    for (int i = 0; i < count; ++i) {
        std::int32_t e[3] = {};
        if (!read_bytes(h + table + i * 16, e, sizeof(e))) return false;
        char name[64] = {};
        const long long at = static_cast<long long>(table) + i * 16 + e[0];
        if (e[0] > 0 && at < length) read_bytes(h + at, name, sizeof(name) - 1);
        out.push_back({std::string(name, strnlen(name, sizeof(name) - 1)), e[1], e[2]});
    }
    return true;
}
// What scene_bodygroups gives: the groups (name, sub-model count) and the skin families (+0x138).
bool header_body_groups(const void* header, std::vector<SceneBodyGroup>& out, int& skins) {
    out.clear();
    skins = 0;
    std::vector<GroupInfo> groups;
    if (!read_body_groups(header, groups)) return false;
    for (const auto& g : groups) out.push_back({g.name, g.count});
    std::int32_t n = 0;
    if (read_bytes(static_cast<const unsigned char*>(header) + 0x138, &n, 4) && n > 0 && n < 1024) skins = n;
    return true;
}
constexpr std::size_t max_listed_model_file = 64u << 20; // the largest game models are a few MB
}

bool studio_body_groups(const unsigned char* file, std::size_t size, std::vector<SceneBodyGroup>& out, int& skins) {
    out.clear();
    skins = 0;
    if (!file || size < 0x1A0 || size > max_listed_model_file || std::memcmp(file, "IDST", 4) != 0) return false;
    std::int32_t length = 0;
    std::memcpy(&length, file + 0x8C, 4);
    if (length < 0x1A0 || static_cast<std::size_t>(length) > size) return false; // the tables are bounded by the length
    // A copy with room after it: a group's name is read up to 63 bytes from where it starts.
    std::vector<unsigned char> copy(file, file + length);
    copy.resize(copy.size() + 64, 0);
    return header_body_groups(copy.data(), out, skins);
}

SceneResult scene_body_group(Owner owner, const char* id, const char* object_id, const char* group, int value) {
    SceneStore& store = scene_store();
    if (!store.find(owner, id)) return SceneResult::no_scene;
    SceneObject* o = store.object(owner, id, object_id);
    if (!o) return SceneResult::no_object;
    if (!group || !*group) return SceneResult::invalid;
    std::vector<GroupInfo> groups;
    if (split_role() == split_world && owner == python_owner) {
        std::string data;
        if (!game_files_available() || !read_game_file(o->model.c_str(), data, max_listed_model_file))
            return SceneResult::unavailable;
        if (data.size() < 0x1A0 || std::memcmp(data.data(), "IDST", 4) != 0) return SceneResult::not_studio;
        std::int32_t length = 0;
        std::memcpy(&length, data.data() + 0x8C, 4);
        if (length < 0x1A0 || static_cast<std::size_t>(length) > data.size()) return SceneResult::not_studio;
        std::vector<unsigned char> copy(reinterpret_cast<const unsigned char*>(data.data()),
                                        reinterpret_cast<const unsigned char*>(data.data()) + length);
        copy.resize(copy.size() + 64, 0);
        if (!read_body_groups(copy.data(), groups)) return SceneResult::invalid;
    } else {
        if (!on_main() || !engine_ready()) return SceneResult::unavailable;
        const void* header = nullptr;
        const SceneResult made = ensure_native(*o, &header);
        if (made != SceneResult::ok) return made;
        if (!read_body_groups(header, groups)) return SceneResult::invalid;
    }
    int index = -1;
    if (all_digits(group)) index = std::atoi(group);
    else for (std::size_t i = 0; i < groups.size(); ++i) if (!_stricmp(groups[i].name.c_str(), group)) index = static_cast<int>(i);
    if (index < 0 || index >= static_cast<int>(groups.size())) return SceneResult::invalid;
    int body = 0;
    if (!set_body_group_value(o->body, groups[static_cast<std::size_t>(index)].base, groups[static_cast<std::size_t>(index)].count, value, body))
        return SceneResult::invalid;
    o->body = body;
    if (split_role() == split_world && owner == python_owner) scene_bridge_sync(owner, id);
    return SceneResult::ok;
}

SceneResult scene_object_state(Owner owner, const char* id, const char* object_id, float& cycle, int& sequence, std::string& name, bool& finished) {
    SceneStore& store = scene_store();
    if (!store.find(owner, id)) return SceneResult::no_scene;
    SceneObject* o = store.object(owner, id, object_id);
    if (!o) return SceneResult::no_object;
    cycle = o->cycle;
    sequence = o->sequence;
    finished = o->finished;
    name = o->sequence_name;
    if (name.empty() && o->sequence >= 0 && on_main() && engine_ready() && o->native) {
        const void* header = studio_header(o->native->model);
        if (header) seq_name(seqdesc(header, o->sequence), name);
    }
    return SceneResult::ok;
}

SceneResult scene_remove(Owner owner, const char* id, const char* object_id) {
    SceneStore& store = scene_store();
    if (object_id) {
        const SceneResult r = store.remove_object(owner, id, object_id);
        if (r == SceneResult::ok && split_role() == split_world && owner == python_owner) scene_bridge_remove(owner, id, object_id);
        return r;
    }
    const HudElement* e = hud_overlay().find(owner, id);
    if (!e || e->kind != HudKind::scene) { store.remove(owner, id); return SceneResult::no_scene; }
    hud_overlay().remove(owner, id);
    store.remove(owner, id);
    if (split_role() == split_world && owner == python_owner) {
        hud_bridge_remove(owner, id);
        scene_bridge_remove(owner, id, nullptr);
    }
    return SceneResult::ok;
}

SceneResult scene_sequences(const char* model, std::vector<SceneSequence>& out) {
    out.clear();
    std::string path;
    if (!scene_model_path(model, path)) return SceneResult::invalid;
    if (!on_main() || !engine_ready()) return SceneResult::unavailable;
    const SceneResult file = check_model_file(path);
    if (file != SceneResult::ok) return file;
    bool refused = false;
    const void* header = load_linked(path.c_str(), nullptr, refused);
    if (refused) return SceneResult::model_limit;
    if (!header) return SceneResult::not_studio;
    const int limit = sequence_limit(header);
    for (int i = 0; i < limit; ++i) {
        const unsigned char* d = seqdesc(header, i);
        std::string name;
        if (!seq_name(d, name)) continue;
        out.push_back({i, name, seq_duration(header, i), seq_loops(header, i)});
    }
    return SceneResult::ok;
}

SceneResult scene_body_groups(const char* model, std::vector<SceneBodyGroup>& out, int& skins) {
    out.clear();
    skins = 0;
    std::string path;
    if (!scene_model_path(model, path)) return SceneResult::invalid;
    if (split_role() == split_world) {
        const SceneResult file = check_model_file(path);
        if (file != SceneResult::ok) return file;
        std::string data;
        if (!game_files_available() || !read_game_file(path.c_str(), data, max_listed_model_file)) return SceneResult::unavailable;
        return studio_body_groups(reinterpret_cast<const unsigned char*>(data.data()), data.size(), out, skins) ? SceneResult::ok : SceneResult::not_studio;
    }
    if (!on_main() || !engine_ready()) return SceneResult::unavailable;
    const SceneResult file = check_model_file(path);
    if (file != SceneResult::ok) return file;
    // From the file: a list must not take a slot in the engine's model table (audit5 #11). Body parts
    // and skins are the same in the loaded model (model_anims only adds includes and renames sequences).
    std::string data;
    if (game_files_available() && read_game_file(path.c_str(), data, max_listed_model_file))
        return studio_body_groups(reinterpret_cast<const unsigned char*>(data.data()), data.size(), out, skins) ? SceneResult::ok : SceneResult::not_studio;
    bool refused = false; // the file system is unavailable or the file is huge: the loaded model
    const void* header = load_linked(path.c_str(), nullptr, refused);
    if (refused) return SceneResult::model_limit;
    if (!header) return SceneResult::not_studio;
    if (!header_body_groups(header, out, skins)) { out.clear(); skins = 0; return SceneResult::not_studio; }
    return SceneResult::ok;
}

// ======================================================================== drawing a scene
void draw_scene(void* surface, Owner owner, const char* id, int x0, int y0, int x1, int y1, int screen_w, int screen_h) {
    if (draw_faulted || !on_main() || x1 - x0 < 2 || y1 - y0 < 2 || screen_w <= 0 || screen_h <= 0) return;
    Scene* s = scene_store().find(owner, id);
    if (!s || !s->visible || s->objects.empty()) return;
    if (!engine_ready() || !surface_3d(surface)) return;
    DrawPlan p = {};
    p.l = x0; p.t = y0; p.r = x1; p.b = y1;
    p.aspect = static_cast<float>(x1 - x0) / static_cast<float>(y1 - y0);
    p.fov = s->fov; p.ortho = s->ortho; p.znear = s->znear; p.zfar = s->zfar;
    // Animation: real time, so a screen animates while the game is paused by a menu.
    const long long now = now_ticks();
    double seconds = s->last_tick ? tick_seconds(now - s->last_tick) : 0.0;
    if (seconds > 0.25) seconds = 0.25; // not drawn for a while (hidden): carry on, no jump
    s->last_tick = now;
    const bool framed = s->camera_set;
    bool have_bounds = false;
    float all_mins[3] = {0, 0, 0}, all_maxs[3] = {0, 0, 0};
    float frame_center[3] = {0, 0, 0}, frame_radius = 16;
    for (auto& o : s->objects) {
        if (!o.visible || p.count >= max_scene_objects) continue;
        const void* header = nullptr;
        if (ensure_native(o, &header) != SceneResult::ok || !header) continue;
        unsigned char* object = o.native->object;
        if (!o.sequence_name.empty() || o.sequence < 0) resolve_sequence(o, header);
        if (!seqdesc(header, o.sequence)) o.sequence = 0;
        const bool loops = o.loop == SceneLoop::loop || (o.loop == SceneLoop::model && seq_loops(header, o.sequence));
        if (o.rate != 0.0f && seconds > 0 && !(o.finished && !loops))
            o.cycle = advance_cycle(o.cycle, o.rate, seconds, seq_duration(header, o.sequence), loops, o.finished);
        *reinterpret_cast<int*>(object + f_sequence) = o.sequence;
        *reinterpret_cast<float*>(object + f_cycle) = o.cycle;
        *reinterpret_cast<int*>(object + f_skin) = o.skin;
        *reinterpret_cast<int*>(object + f_body) = o.body;
        std::memcpy(object + f_origin, o.origin, sizeof(o.origin));
        std::memcpy(object + f_angles, o.angles, sizeof(o.angles));
        *tail_scale(object) = o.scale;
        DrawItem& item = p.items[p.count++];
        item.object = object;
        std::memcpy(item.origin, o.origin, sizeof(o.origin));
        if (!framed) { // the automatic camera frames all visible models together
            float local_mins[3] = {-8, -8, -8}, local_maxs[3] = {8, 8, 8}, mins[3], maxs[3];
            if (!object_bounds(object, local_mins, local_maxs))
                for (int i = 0; i < 3; ++i) { local_mins[i] = -8; local_maxs[i] = 8; }
            scene_object_box(local_mins, local_maxs, o.origin, o.angles, o.scale, mins, maxs); // turned objects too
            for (int i = 0; i < 3; ++i) {
                if (!have_bounds || mins[i] < all_mins[i]) all_mins[i] = mins[i];
                if (!have_bounds || maxs[i] > all_maxs[i]) all_maxs[i] = maxs[i];
            }
            have_bounds = true;
        }
    }
    if (!p.count) return;
    if (have_bounds) {
        frame_bounds(all_mins, all_maxs, s->ortho > 0 ? 40.0f : s->fov, p.aspect, p.camera, p.angles, frame_radius);
        for (int i = 0; i < 3; ++i) frame_center[i] = (all_mins[i] + all_maxs[i]) * 0.5f;
    }
    if (s->camera_set) {
        std::memcpy(p.camera, s->camera, sizeof(p.camera));
        std::memcpy(p.angles, s->camera_angles, sizeof(p.angles));
    } else if (p.znear > frame_radius * 0.5f) {
        p.znear = frame_radius * 0.05f > 0.1f ? frame_radius * 0.05f : 0.1f; // small models up close
    }
    // Light from the world (a sample in use): the scene's own lights, automatic light and ambient
    // get 1 - mix, the world's mix * scale. Without one, `own` is 1 and nothing below changes.
    SceneWorldLight& world = s->world;
    ask_world_position(*s, now);
    update_world_light(world, now, seconds);
    const bool from_world = world.source != SceneWorldSource::off && world.active;
    const float own = from_world ? 1.0f - world.mix : 1.0f;
    if (own > 0.0f) {
        if (s->lights_set) {
            for (const auto& l : s->lights)
                if (l.on) fill_light(p.lights[p.light_count++], l.position, l.color, l.range, l.intensity * own);
        } else { // the game's model panel light: a point light up and in front of the model
            const float at[3] = {frame_center[0] + frame_radius * 2, frame_center[1] + frame_radius, frame_center[2] + frame_radius * 1.5f};
            fill_light(p.lights[p.light_count++], at, 0xCCCCFFFFu, frame_radius * 20 + 200, own);
        }
    }
    float ambient_rgb[3] = {channel(s->ambient, 24) * own, channel(s->ambient, 16) * own, channel(s->ambient, 8) * own};
    for (int side = 0; side < 6; ++side) std::memcpy(p.ambient_cube[side], ambient_rgb, sizeof(ambient_rgb));
    p.ambient = eng.ambient && own > 0.0f && (s->ambient & 0xFFFFFF00u) != 0;
    if (from_world) {
        const float strength = world.mix * world.scale;
        float yaw = 0; // 'world': scene axes are world axes
        if (world.turn == SceneWorldTurn::view) { // the player's view direction becomes the scene camera's
            float view_yaw = world.view_yaw, o[3], a[3];
            if (camera_view(o, a)) view_yaw = a[1];
            yaw = p.angles[1] - view_yaw;
        }
        float anchor[3] = {0, 0, 0}; // the world point's place in the scene: the middle of the models
        for (int i = 0; i < p.count; ++i) for (int k = 0; k < 3; ++k) anchor[k] += p.items[i].origin[k] / static_cast<float>(p.count);
        for (int i = 0; i < world.light_count && p.light_count < max_scene_lights + max_world_lights; ++i)
            if (world_light_in_scene(world.lights[i], anchor, yaw, strength, p.lights[p.light_count])) ++p.light_count;
        add_turned_cube(p.ambient_cube, world.shown, yaw, strength);
        p.ambient = eng.ambient;
        // The total as the engine hands it for a model standing there, so studiorender applies the
        // same lighting curve (scale 1 = as bright as that model). The scene's own lights add
        // nothing to it, as before.
        p.total = eng.ambient && eng.world_total;
        add_turned_cube(p.total_cube, world.shown_total, yaw, strength);
    }
    p.clear = s->clear;
    p.clear_rgba[0] = static_cast<unsigned char>(s->clear_color >> 24);
    p.clear_rgba[1] = static_cast<unsigned char>(s->clear_color >> 16);
    p.clear_rgba[2] = static_cast<unsigned char>(s->clear_color >> 8);
    p.clear_rgba[3] = static_cast<unsigned char>(s->clear_color);
    p.modulation[0] = channel(s->tint, 24); p.modulation[1] = channel(s->tint, 16); p.modulation[2] = channel(s->tint, 8);
    p.blend = channel(s->tint, 0);
    if (!run_plan(p)) {
        draw_faulted = true;
        say("a fault while drawing a scene; scenes are off until the game restarts (the rest of the overlay keeps working)");
    }
}

// ======================================================================== 0.8: split-link 3D scenes bridge
namespace {

void send_scene_world_pos(Scene& s, bool force) {
    if (split_role() != split_world || s.owner != python_owner || !split_linked()) return;
    if (s.world.source != SceneWorldSource::player && s.world.source != SceneWorldSource::entity) return;
    const long long now = now_ticks();
    if (!force && s.world.remote_pos_sent != 0) {
        const double min_dt = 1.0 / (s.world.rate >= 1.0f ? static_cast<double>(s.world.rate) : 10.0);
        if (tick_seconds(now - s.world.remote_pos_sent) < min_dt) return;
    }
    float pos[3] = {0, 0, 0};
    const bool ok = entity_position(s.world.source == SceneWorldSource::player ? 1u : s.world.entity, pos);
    const bool changed = force || (ok != s.world.remote_pos_valid) ||
                         (ok && (std::fabs(pos[0] - s.world.remote_pos[0]) > 1.0f ||
                                 std::fabs(pos[1] - s.world.remote_pos[1]) > 1.0f ||
                                 std::fabs(pos[2] - s.world.remote_pos[2]) > 1.0f));
    s.world.remote_pos_sent = now;
    if (!changed) return;
    LinkWriter w;
    w.u8(scene_op_world_pos);
    w.str(s.id);
    w.u8(ok ? 1u : 0u);
    w.vec3(pos);
    if (split_bridge_send("scene", w)) {
        s.world.remote_pos_valid = ok;
        std::memcpy(s.world.remote_pos, pos, sizeof(pos));
    }
}

void write_scene_upsert(LinkWriter& w, const Scene& s) {
    w.u8(scene_op_upsert);
    w.str(s.id);
    const std::uint8_t flags = (s.camera_set ? 1u : 0u) | (s.lights_set ? 2u : 0u) | (s.clear ? 4u : 0u) | (s.visible ? 8u : 0u);
    w.u8(flags);
    w.vec3(s.camera);
    w.vec3(s.camera_angles);
    w.f32(s.fov); w.f32(s.ortho); w.f32(s.znear); w.f32(s.zfar);
    w.u32(s.ambient); w.u32(s.clear_color); w.u32(s.tint);
    for (int i = 0; i < max_scene_lights; ++i) {
        const SceneLight& l = s.lights[i];
        w.u8(l.on ? 1u : 0u);
        w.vec3(l.position);
        w.u32(l.color);
        w.f32(l.range);
        w.f32(l.intensity);
    }
    w.u8(static_cast<std::uint8_t>(s.world.source));
    w.u32(s.world.entity);
    w.vec3(s.world.point);
    w.f32(s.world.mix); w.f32(s.world.scale); w.f32(s.world.rate);
    w.u8(static_cast<std::uint8_t>(s.world.turn));
    const std::size_t n = s.objects.size() <= static_cast<std::size_t>(max_scene_objects) ? s.objects.size() : static_cast<std::size_t>(max_scene_objects);
    w.u16(static_cast<std::uint16_t>(n));
    for (std::size_t i = 0; i < n; ++i) {
        const SceneObject& o = s.objects[i];
        w.str(o.id);
        w.str(o.model);
        w.vec3(o.origin);
        w.vec3(o.angles);
        w.f32(o.scale);
        w.str(o.sequence_name);
        w.i32(o.sequence);
        w.f32(o.rate);
        w.f32(o.cycle);
        w.u8(static_cast<std::uint8_t>(o.loop));
        w.i32(o.skin);
        w.i32(o.body);
        w.u8(o.visible ? 1u : 0u);
        w.u32(o.anim_rev);
    }
}

void apply_remote_scene(LinkReader& r) {
    const std::string id = r.str();
    const std::uint8_t flags = r.u8();
    float cam[3], cam_ang[3];
    r.vec3(cam); r.vec3(cam_ang);
    const float fov = r.f32(), ortho = r.f32(), znear = r.f32(), zfar = r.f32();
    const std::uint32_t ambient = r.u32(), clear_color = r.u32(), tint = r.u32();
    SceneLight lights[max_scene_lights];
    for (int i = 0; i < max_scene_lights; ++i) {
        lights[i].on = r.u8() != 0;
        r.vec3(lights[i].position);
        lights[i].color = r.u32();
        lights[i].range = r.f32();
        lights[i].intensity = r.f32();
    }
    const std::uint8_t wsrc = r.u8();
    const std::uint32_t went = r.u32();
    float wpt[3];
    r.vec3(wpt);
    const float wmix = r.f32(), wscale = r.f32(), wrate = r.f32();
    const std::uint8_t wturn = r.u8();
    const std::uint16_t n = r.u16();
    if (!r.ok() || n > static_cast<std::uint16_t>(max_scene_objects) || !valid_scene_id(id.c_str()) || wsrc > 3 || wturn > 1) return;
    std::vector<SceneObject> objs(n);
    for (std::uint16_t i = 0; i < n && r.ok(); ++i) {
        SceneObject& o = objs[i];
        o.id = r.str();
        o.model = r.str();
        r.vec3(o.origin);
        r.vec3(o.angles);
        o.scale = r.f32();
        o.sequence_name = r.str();
        o.sequence = r.i32();
        o.rate = r.f32();
        o.cycle = r.f32();
        const std::uint8_t lp = r.u8();
        o.loop = lp <= 2 ? static_cast<SceneLoop>(lp) : SceneLoop::model;
        o.skin = r.i32();
        o.body = r.i32();
        o.visible = r.u8() != 0;
        o.anim_rev = r.u32();
    }
    if (!r.at_end()) return;
    SceneStore& store = scene_store();
    Scene* s = store.add(remote_python_owner, id.c_str());
    if (!s) return;
    s->camera_set = (flags & 1u) != 0;
    s->lights_set = (flags & 2u) != 0;
    s->clear = (flags & 4u) != 0;
    s->visible = (flags & 8u) != 0;
    std::memcpy(s->camera, cam, sizeof(cam));
    std::memcpy(s->camera_angles, cam_ang, sizeof(cam_ang));
    s->fov = fov; s->ortho = ortho; s->znear = znear; s->zfar = zfar;
    s->ambient = ambient; s->clear_color = clear_color; s->tint = tint;
    for (int i = 0; i < max_scene_lights; ++i) s->lights[i] = lights[i];
    store.set_world_light(remote_python_owner, id.c_str(), static_cast<SceneWorldSource>(wsrc), went, wpt, wmix, wscale, wrate,
                          static_cast<SceneWorldTurn>(wturn));
    // Reconcile objects while preserving live SceneNative* renderables and smooth animation cycles.
    std::vector<SceneObject> prev = std::move(s->objects);
    s->objects.clear();
    s->objects.reserve(objs.size());
    for (auto& incoming : objs) {
        SceneNative* kept = nullptr;
        float kept_cycle = incoming.cycle;
        bool kept_finished = false;
        int kept_seq = incoming.sequence;
        bool had_same_anim = false;
        for (auto& old : prev) {
            if (old.id != incoming.id) continue;
            if (old.model == incoming.model && old.native) {
                kept = old.native;
                old.native = nullptr;
            }
            if (old.anim_rev == incoming.anim_rev) {
                kept_cycle = old.cycle;
                kept_finished = old.finished;
                if (old.sequence >= 0 && incoming.sequence < 0 && old.sequence_name == incoming.sequence_name) kept_seq = old.sequence;
                had_same_anim = true;
            }
            break;
        }
        incoming.native = kept;
        if (had_same_anim) {
            incoming.cycle = kept_cycle;
            incoming.finished = kept_finished;
            incoming.sequence = kept_seq;
        }
        s->objects.push_back(std::move(incoming));
    }
    for (auto& old : prev) {
        if (old.native) store.graveyard().push_back(old.native);
    }
}

void send_scene_snapshot_impl(bool send_clear_first) {
    if (split_role() != split_world || !split_linked()) return;
    if (send_clear_first) {
        LinkWriter wc;
        wc.u8(scene_op_clear);
        split_bridge_send("scene", wc);
    }
    for (auto& s : scene_store().scenes()) {
        if (s.owner != python_owner) continue;
        LinkWriter w;
        write_scene_upsert(w, s);
        split_bridge_send("scene", w);
        send_scene_world_pos(s, true);
    }
}

void on_scene_link_msg(LinkReader& r) {
    const std::uint8_t op = r.u8();
    if (!r.ok()) return;
    if (split_role() == split_screen) {
        switch (op) {
        case scene_op_upsert:
            apply_remote_scene(r);
            break;
        case scene_op_remove: {
            const std::string id = r.str();
            const std::string obj = r.str();
            if (!r.at_end() || id.empty()) return;
            if (obj.empty()) scene_store().remove(remote_python_owner, id.c_str());
            else scene_store().remove_object(remote_python_owner, id.c_str(), obj.c_str());
            break;
        }
        case scene_op_clear:
            if (!r.at_end()) return;
            scene_store().remove_owner(remote_python_owner);
            break;
        case scene_op_world_pos: {
            const std::string id = r.str();
            const bool valid = r.u8() != 0;
            float pos[3] = {0, 0, 0};
            r.vec3(pos);
            if (!r.at_end() || id.empty()) return;
            Scene* s = scene_store().find(remote_python_owner, id.c_str());
            if (!s) return;
            s->world.remote_pos_known = true;
            s->world.remote_pos_valid = valid;
            std::memcpy(s->world.remote_pos, pos, sizeof(pos));
            break;
        }
        case scene_op_answer_pos: {
            const Owner owner = static_cast<Owner>(r.u32());
            const std::string id = r.str();
            const std::uint8_t source = r.u8();
            const std::uint32_t entity = r.u32();
            const bool valid = r.u8() != 0;
            float pos[3] = {0, 0, 0};
            r.vec3(pos);
            if (!r.at_end() || id.empty()) return;
            Scene* s = scene_store().find(owner, id.c_str());
            // The scene may follow something else by now: then the answer is not for it.
            if (!s || static_cast<std::uint8_t>(s->world.source) != source || s->world.entity != entity) return;
            if (!s->world.remote_pos_known) s->world.sampled = 0; // the first answer: shown at the next frame
            s->world.remote_pos_known = true;
            s->world.remote_pos_valid = valid;
            std::memcpy(s->world.remote_pos, pos, sizeof(pos));
            break;
        }
        default: break;
        }
    } else if (split_role() == split_world) {
        if (op == scene_op_status) {
            const bool ok = r.u8() != 0;
            const std::string why = r.str();
            if (!r.at_end()) return;
            remote_scenes_status_known = true;
            remote_scenes_ok = ok;
            remote_scenes_reason = why;
        } else if (op == scene_op_ask_pos) {
            const std::uint32_t owner = r.u32();
            const std::string id = r.str();
            const std::uint8_t source = r.u8();
            const std::uint32_t entity = r.u32();
            if (!r.at_end() || id.empty()) return;
            float pos[3] = {0, 0, 0};
            const bool ok = entity_position(source == static_cast<std::uint8_t>(SceneWorldSource::player) ? 1u : entity, pos);
            LinkWriter w;
            w.u8(scene_op_answer_pos);
            w.u32(owner);
            w.str(id);
            w.u8(source);
            w.u32(entity);
            w.u8(ok ? 1u : 0u);
            w.vec3(pos);
            split_bridge_send("scene", w);
        }
    }
}

void on_scene_link_up() {
    if (split_role() == split_world) {
        send_scene_snapshot_impl(true);
    } else if (split_role() == split_screen) {
        const char* why = "";
        const bool ok = scenes_available(&why);
        LinkWriter w;
        w.u8(scene_op_status);
        w.u8(ok ? 1u : 0u);
        w.str(why ? why : "");
        split_bridge_send("scene", w);
    }
}

void on_scene_link_down() {
    if (split_role() == split_world) {
        remote_scenes_status_known = false;
        remote_scenes_ok = true;
        remote_scenes_reason.clear();
    }
}

void on_scene_snapshot() { send_scene_snapshot_impl(false); }

void on_scene_drop() {
    if (split_role() != split_screen) return;
    scene_store().remove_owner(remote_python_owner);
    for (auto& s : scene_store().scenes()) s.world.remote_pos_known = s.world.remote_pos_valid = false; // asked again
}
}

void init_scenes_split() {
    if (scene_split_wired) return;
    scene_split_wired = true;
    split_bridge_on("scene", on_scene_link_msg);
    split_bridge_on_link(on_scene_link_up, on_scene_link_down);
    split_bridge_snapshot(on_scene_snapshot);
    split_bridge_on_drop(on_scene_drop);
}

void scenes_world_tick() {
    if (split_role() != split_world || !split_linked()) return;
    for (auto& s : scene_store().scenes()) {
        if (s.owner != python_owner || !s.visible) continue;
        send_scene_world_pos(s, false);
    }
}

void scene_bridge_sync(Owner owner, const char* id) {
    if (split_role() != split_world || owner != python_owner || !split_linked() || !id) return;
    Scene* s = scene_store().find(owner, id);
    if (!s) return;
    LinkWriter w;
    write_scene_upsert(w, *s);
    split_bridge_send("scene", w);
    send_scene_world_pos(*s, true);
}

void scene_bridge_remove(Owner owner, const char* id, const char* object_id) {
    if (split_role() != split_world || owner != python_owner || !split_linked() || !id) return;
    LinkWriter w;
    w.u8(scene_op_remove);
    w.str(id);
    w.str(object_id ? object_id : "");
    split_bridge_send("scene", w);
}

void scene_bridge_clear(Owner owner) {
    if (split_role() != split_world || owner != python_owner || !split_linked()) return;
    LinkWriter w;
    w.u8(scene_op_clear);
    split_bridge_send("scene", w);
}
}
