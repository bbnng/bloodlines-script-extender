#include "camera_sound.h"
#include "game_entities.h"
#include "game_events.h"
#include "module_check.h"
#include "inline_hook.h"
#include "game_files.h"
#include "menus.h"
#include "split_bridge.h"
#include "split_link.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
namespace blse {
namespace {
// ---------------------------------------------------------------- camera
constexpr std::uint32_t rva_input_pointer = 0x27ba58, rva_input_vtable = 0x224d4c;
constexpr int slot_toggle_camera = 36;
constexpr std::uint32_t rva_toggle_camera = 0xff800; // the game's function in that slot
constexpr std::size_t input_third_person = 0xf0;
// push ebp; push esi; push edi; mov esi,ecx; push 0; mov ecx, <cvar>
const unsigned char code_toggle[8] = {0x55, 0x56, 0x57, 0x8B, 0xF1, 0x6A, 0x00, 0xB9};
constexpr std::size_t player_fov_field = 0x1e40 + 0x38; // m_Local.m_iFOV

HMODULE camera_module = nullptr;
unsigned char* input_object = nullptr;
void** toggle_slot = nullptr; // in the vtable of the game's input object
DWORD camera_thread = 0;

typedef void (__fastcall* ToggleFn)(void*, void*);

int read_byte(const unsigned char* p) {
    __try { return *p; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool call_toggle(void* fn, void* object) {
    __try { reinterpret_cast<ToggleFn>(fn)(object, nullptr); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool read_int_at(const void* base, std::size_t offset, int& out) {
    __try { out = *reinterpret_cast<const int*>(static_cast<const unsigned char*>(base) + offset); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool write_int_at(const void* base, std::size_t offset, int value) {
    __try { *reinterpret_cast<int*>(const_cast<unsigned char*>(static_cast<const unsigned char*>(base)) + offset) = value; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool matches(const void* code, const unsigned char* expected, const unsigned char* mask, std::size_t size) {
    __try {
        const auto* c = static_cast<const unsigned char*>(code);
        for (std::size_t i = 0; i < size; ++i) if ((!mask || mask[i]) && c[i] != expected[i]) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void* pointer_at(const void* p) {
    __try { return *static_cast<void* const*>(p); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// ---------------------------------------------------------------- sound
// IEngineSoundClient003 slot 3 EmitSound(filter, entity, channel, sample, volume, attenuation, flags,
// pitch, origin, direction, update_positions, sound_time) (ret 0x30). client.dll plays
// player/stealth_discovered.wav this way: entity -1 (the view entity), channel 0 (auto), volume 1,
// attenuation 0 (heard everywhere), flags 0x800, pitch 100. The engine plays it only if the filter
// lists the local player (GetRecipientCount slot 2, GetRecipientIndex slot 3; index 1 in single
// player). Slot 10 EmitAmbientSound (a static channel, no filter) was accepted but never heard.
constexpr int slot_emit_sound = 3;
// C33: slot 10 EmitAmbientSound(sample, volume, pitch, flags, sound_time) (ret 0x14): how the game's
// main menu (= the Esc menu) plays its sounds (client.dll 0x100666d0: pitch 100, flags | 0x2800, time
// 0), also with no level loaded. The engine plays it on a static channel at the view entity
// (S_StartStaticSound). BLSE's earlier try of slot 10 was with flags 0 and was never heard.
constexpr int slot_emit_ambient = 10;
// fld [esp+14h]; push esi; fcomp [abs]; xor esi,esi; fnstsw ax; test ah,44h
const unsigned char code_ambient[18] = {0xD9, 0x44, 0x24, 0x14, 0x56, 0xD8, 0x1D, 0, 0, 0, 0, 0x33, 0xF6, 0xDF, 0xE0, 0xF6, 0xC4, 0x44};
typedef void (__fastcall* AmbientFn)(void*, void*, const char* sample, float volume, int pitch, int flags, float sound_time);
constexpr int snd_stop = 4, snd_play_flags = 0x2800; // 0x800 as client.dll's stealth sound; 0x2000 as its interface sounds, which play while menus pause the game
// fld [esp+18h]; push esi; fcomp [abs]; push edi; mov esi,ecx; fnstsw ax; test ah,44h
const unsigned char code_emit[18] = {0xD9, 0x44, 0x24, 0x18, 0x56, 0xD8, 0x1D, 0, 0, 0, 0, 0x57, 0x8B, 0xF1, 0xDF, 0xE0, 0xF6, 0xC4};
const unsigned char mask_emit[18] = {1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1};
typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);
typedef void (__fastcall* EmitFn)(void*, void*, void* filter, int entity, int channel, const char* sample, float volume,
                                  float attenuation, int flags, int pitch, const float* origin, const float* direction,
                                  bool update_positions, float sound_time);
// IRecipientFilter: the local player only.
class LocalPlayerFilter {
public:
    virtual ~LocalPlayerFilter() {}
    virtual bool IsReliable() const { return false; }
    virtual int GetRecipientCount() const { return 1; }
    virtual int GetRecipientIndex(int) const { return 1; }
};
LocalPlayerFilter local_player;
void* sound_iface = nullptr;
void* emit_fn = nullptr;
void* ambient_fn = nullptr; // C33: play_ui_sound
DWORD sound_thread = 0;

// Positional sounds as client.dll's emitters play them (its EmitSound calls with an origin): the
// world entity 0 on the static channel 6 with an origin and an attenuation (0.8 is normal), flags 0.
// A sound that follows an entity: its index on the auto channel 0 without an origin (the engine
// takes the entity's own each update).
constexpr int channel_auto = 0, channel_static = 6, world_entity = 0, view_entity = -1;
bool call_emit(int entity, int channel, const char* file, float volume, float attenuation, int flags, int pitch,
               const float* origin, bool update) {
    __try {
        reinterpret_cast<EmitFn>(emit_fn)(sound_iface, nullptr, &local_player, entity, channel, file, volume, attenuation, flags, pitch,
                                          origin, nullptr, update, 0.0f);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool call_ambient(const char* file, float volume, int pitch) {
    __try {
        reinterpret_cast<AmbientFn>(ambient_fn)(sound_iface, nullptr, file, volume, pitch, snd_play_flags, 0.0f);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool sound_ready() { return sound_iface && emit_fn && GetCurrentThreadId() == sound_thread; }
bool valid_file(const char* file) { return file && *file && std::strlen(file) < 260; }
void clamp_sound(float& volume, int& pitch, float& attenuation) {
    if (!(volume >= 0.0f)) volume = 0.0f; // also NaN
    if (volume > 1.0f) volume = 1.0f;
    if (pitch < 1) pitch = 1;
    if (pitch > 255) pitch = 255;
    if (!(attenuation >= 0.0f)) attenuation = 0.0f;
    if (attenuation > 4.0f) attenuation = 4.0f;
}

}

namespace {
// ---------------------------------------------------------------- camera position
// client.dll MainViewOrigin() (0x1018f340) returns the vector at 0x105fc464, MainViewAngles()
// (0x1018f350) the angles at 0x105fbe04: the view the last frame was rendered from (third person
// included); the debug overlay prints them as "cam_pos" / "cam_ang".
constexpr std::uint32_t rva_view_origin = 0x5fc464, rva_view_angles = 0x5fbe04;
bool read_vectors(const unsigned char* base, float (&origin)[3], float (&angles)[3]) {
    __try {
        std::memcpy(origin, base + rva_view_origin, sizeof(origin));
        std::memcpy(angles, base + rva_view_angles, sizeof(angles));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
}

namespace {
std::uint32_t le32(const unsigned char* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<std::uint32_t>(p[3]) << 24; }
std::uint16_t le16(const unsigned char* p) { return static_cast<std::uint16_t>(p[0] | p[1] << 8); }
}

double sound_file_length(const unsigned char* d, int n, unsigned total) {
    if (n >= 12 && !std::memcmp(d, "RIFF", 4) && !std::memcmp(d + 8, "WAVE", 4)) {
        // RIFF chunks: "fmt " gives the format, "fact" the sample count (compressed formats), "data" the size.
        unsigned rate = 0, byte_rate = 0, samples = 0, format = 0;
        for (int at = 12; at + 8 <= n;) {
            const std::uint32_t size = le32(d + at + 4);
            if (!std::memcmp(d + at, "fmt ", 4) && at + 8 + 16 <= n) {
                format = le16(d + at + 8);
                rate = le32(d + at + 12);
                byte_rate = le32(d + at + 16);
            } else if (!std::memcmp(d + at, "fact", 4) && at + 12 <= n) {
                samples = le32(d + at + 8);
            } else if (!std::memcmp(d + at, "data", 4)) {
                std::uint32_t bytes = size;
                if (total > static_cast<unsigned>(at + 8) && bytes > total - (at + 8)) bytes = total - (at + 8);
                if (format != 1 && samples && rate) return static_cast<double>(samples) / rate;
                return byte_rate ? static_cast<double>(bytes) / byte_rate : -1.0;
            }
            // A chunk reaching past the bytes read ends the search (and keeps `at` from overflowing).
            if (size > static_cast<std::uint32_t>(n - at)) break;
            at += 8 + static_cast<int>(size + (size & 1));
        }
        return -1.0;
    }
    // MPEG audio: skip an ID3v2 tag, find the first frame; a Xing/Info header gives the frame count,
    // else the file is taken as constant bit rate.
    int at = 0;
    if (n >= 10 && !std::memcmp(d, "ID3", 3)) at = 10 + ((d[6] & 0x7f) << 21 | (d[7] & 0x7f) << 14 | (d[8] & 0x7f) << 7 | (d[9] & 0x7f));
    for (; at + 4 <= n; ++at) {
        if (d[at] != 0xFF || (d[at + 1] & 0xE0) != 0xE0) continue;
        const int version = (d[at + 1] >> 3) & 3; // 3 MPEG-1, 2 MPEG-2, 0 MPEG-2.5
        const int layer = (d[at + 1] >> 1) & 3;    // 1 layer III, 2 layer II, 3 layer I
        const int bitrate_index = d[at + 2] >> 4, rate_index = (d[at + 2] >> 2) & 3;
        if (version == 1 || layer == 0 || bitrate_index == 0 || bitrate_index == 15 || rate_index == 3) continue;
        static const int rates[3] = {44100, 48000, 32000};
        static const int bitrates_v1[3][16] = {
            {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0},      // layer III
            {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 0},     // layer II
            {0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, 0}}; // layer I
        static const int bitrates_v2[3][16] = {
            {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0},
            {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0},
            {0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256, 0}};
        const int rate = rates[rate_index] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
        const int kbps = (version == 3 ? bitrates_v1 : bitrates_v2)[layer - 1][bitrate_index];
        const int per_frame = layer == 3 ? 384 : (layer == 2 || version == 3) ? 1152 : 576;
        const int mono = (d[at + 3] >> 6) == 3;
        const int side = version == 3 ? (mono ? 17 : 32) : (mono ? 9 : 17);
        const int x = at + 4 + ((d[at + 1] & 1) ? 0 : 2) + side; // protection bit 0: a 2-byte CRC follows the header
        if (x + 12 <= n && (!std::memcmp(d + x, "Xing", 4) || !std::memcmp(d + x, "Info", 4))) {
            const std::uint32_t flags = static_cast<std::uint32_t>(d[x + 4]) << 24 | d[x + 5] << 16 | d[x + 6] << 8 | d[x + 7];
            if (flags & 1) {
                const std::uint32_t frames = static_cast<std::uint32_t>(d[x + 8]) << 24 | d[x + 9] << 16 | d[x + 10] << 8 | d[x + 11];
                return static_cast<double>(frames) * per_frame / rate;
            }
        }
        if (!total || static_cast<unsigned>(at) >= total) return -1.0;
        return (total - at) * 8.0 / (kbps * 1000.0);
    }
    return -1.0;
}

namespace {
// client.dll's globals are set up by its DllMain, which may not have run when BLSE hears that it was
// loaded: bound at the first use instead.
bool bind_camera() {
    if (input_object) return true;
    HMODULE client = camera_module;
    if (!client) return false;
    auto* base = reinterpret_cast<unsigned char*>(client);
    auto* object = static_cast<unsigned char*>(pointer_at(base + rva_input_pointer));
    if (!object || !module_contains(client, object)) return false;
    void** vtable = static_cast<void**>(pointer_at(object));
    if (vtable != reinterpret_cast<void**>(base + rva_input_vtable)) return false;
    // The game's own code decides whether this is the analyzed client.dll. What stands in the slot, or
    // jumps from the function's start, may be a camera mod's (CaineCam): BLSE calls it as the game does,
    // so that mod's rules apply.
    unsigned char* original = base + rva_toggle_camera;
    if (!is_module_code(client, original)) return false;
    if (!matches(original, code_toggle, nullptr, sizeof(code_toggle)) &&
        !(read_byte(original) == 0xE9 && matches(original + 5, code_toggle + 5, nullptr, sizeof(code_toggle) - 5))) return false;
    void* fn = pointer_at(&vtable[slot_toggle_camera]);
    if (fn != original && !is_code(fn)) return false;
    input_object = object;
    toggle_slot = &vtable[slot_toggle_camera];
    return true;
}
}

void ensure_camera_sound_split();
void forget_camera_shifts();

bool init_camera(HMODULE client) {
    input_object = nullptr;
    toggle_slot = nullptr;
    forget_camera_shifts(); // a new engine: plugins ask again
    camera_module = client;
    camera_thread = GetCurrentThreadId();
    ensure_camera_sound_split();
    return client != nullptr;
}

int camera_third_person() {
    if (!bind_camera()) return -1;
    const int v = read_byte(input_object + input_third_person);
    return v < 0 ? -1 : v != 0 ? 1 : 0;
}

namespace {
bool switch_mode(bool third) {
    if (GetCurrentThreadId() != camera_thread || !level_running() || !bind_camera()) return false;
    const int now = camera_third_person();
    if (now < 0) return false;
    if ((now != 0) == third) return true;
    return call_toggle(pointer_at(toggle_slot), input_object) && (camera_third_person() != 0) == third;
}
bool switched_third_person = false; // BLSE switched to third person for a placed camera
bool restore_pending = false;       // ... and switches back at the next game frame (the level changed)
int restore_tries = 0;
SharedSoundCalls sound_calls;
WindowCameraCalls camera_calls;
CameraLinkMessage pending_mode;  // the world's camera mode for a level the window does not have yet
bool mode_pending = false;
int mode_tries = 0;
double world_level_ended = 0.0;  // when the world said its level ended; 0 once the window's new one started

double sound_now_seconds() {
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return freq.QuadPart ? static_cast<double>(now.QuadPart) / static_cast<double>(freq.QuadPart) : 0.0;
}

std::string sound_owner_name(Owner owner) {
    const Owner eff = owner ? owner : current_owner();
    return eff ? split_owner_name(eff) : "python";
}

void write_camera_link(LinkWriter& w, const CameraLinkMessage& m) {
    w.u8(m.op);
    w.str(m.owner);
    if (m.op == camera_op_view) {
        w.u8(m.has_origin ? 1u : 0u);
        w.vec3(m.origin);
        w.u8(m.has_angles ? 1u : 0u);
        w.vec3(m.angles);
        w.u8(m.keep_mode ? 1u : 0u);
    } else if (m.op == camera_op_mode) {
        w.u8(m.third ? 1u : 0u);
    }
    w.u8(m.mirrored ? 1u : 0u);
}

bool read_camera_link(LinkReader& r, CameraLinkMessage& out) {
    out = CameraLinkMessage();
    out.op = r.u8();
    out.owner = r.str();
    if (out.op == camera_op_view) {
        out.has_origin = r.u8() != 0;
        r.vec3(out.origin);
        out.has_angles = r.u8() != 0;
        r.vec3(out.angles);
        out.keep_mode = r.u8() != 0;
    } else if (out.op == camera_op_mode) {
        out.third = r.u8() != 0;
    } else if (out.op != camera_op_clear && out.op != camera_op_owner_gone) {
        return false;
    }
    out.mirrored = r.u8() != 0;
    return r.at_end();
}

void send_camera_msg(const CameraLinkMessage& m) {
    LinkWriter w;
    write_camera_link(w, m);
    split_bridge_send("camera", w);
}

void write_sound_link(LinkWriter& w, const SoundLinkMessage& m) {
    w.u8(m.op);
    w.str(m.owner);
    w.str(m.file);
    w.f32(m.volume);
    w.i32(m.pitch);
    w.f32(m.attenuation);
    w.vec3(m.origin);
    w.u16(m.entity_index);
    w.u8(m.mirrored ? 1u : 0u);
}

bool read_sound_link(LinkReader& r, SoundLinkMessage& out) {
    out = SoundLinkMessage();
    out.op = r.u8();
    out.owner = r.str();
    out.file = r.str();
    out.volume = r.f32();
    out.pitch = r.i32();
    out.attenuation = r.f32();
    r.vec3(out.origin);
    out.entity_index = r.u16();
    out.mirrored = r.u8() != 0;
    if (out.op > sound_op_level_end) return false;
    return r.at_end();
}

void send_sound_msg(const SoundLinkMessage& m) {
    LinkWriter w;
    write_sound_link(w, m);
    split_bridge_send("sound", w);
}

// Sounds asked for while a level is there but its loading screen is still up (blse.level_init,
// blse.after_load): the game stops every sound when play begins, so they start once it closes.
WaitingSounds waiting_sounds;
// False while the window still shows the level that the world has left already: what the world asks for then
// belongs to its next level. At most 5 seconds, should the window's level have started before the news came.
bool window_in_worlds_level() {
    return level_running() && !(world_level_ended > 0.0 && sound_now_seconds() - world_level_ended < 5.0);
}
bool loading_screen_up() { return screen_open([](const char* name) { return std::strcmp(name, "loading") == 0; }); }
bool sound_waits(SoundLinkMessage&& m) {
    if (!level_running() || !loading_screen_up()) return false;
    try { waiting_sounds.add(std::move(m), false); } catch (...) {}
    return true;
}
SoundLinkMessage sound_message(SoundLinkOp op, const std::string& owner, const char* file, float volume, int pitch, float attenuation) {
    SoundLinkMessage m;
    m.op = op;
    m.owner = owner;
    m.file = file;
    m.volume = volume;
    m.pitch = pitch;
    m.attenuation = attenuation;
    return m;
}

// `owner`: as over the link; only needed where the two copies of a mod may ask for the same sound.
bool emit_play_sound(const char* file, float volume, int pitch, const std::string& owner = std::string()) {
    if (!sound_ready() || !valid_file(file)) return false;
    float attenuation = 0.0f;
    clamp_sound(volume, pitch, attenuation);
    if (sound_waits(sound_message(sound_op_play, owner, file, volume, pitch, attenuation))) return true;
    return call_emit(view_entity, channel_auto, file, volume, 0.0f, snd_play_flags, pitch, nullptr, true);
}

bool emit_play_sound_at(const char* file, const float (&origin)[3], float volume, int pitch, float attenuation, const std::string& owner = std::string()) {
    if (!sound_ready() || !valid_file(file) || !level_running()) return false;
    for (float v : origin) if (!(v == v) || v > 1e6f || v < -1e6f) return false;
    clamp_sound(volume, pitch, attenuation);
    SoundLinkMessage m = sound_message(sound_op_at, owner, file, volume, pitch, attenuation);
    std::memcpy(m.origin, origin, sizeof(m.origin));
    if (sound_waits(std::move(m))) return true;
    return call_emit(world_entity, channel_static, file, volume, attenuation, 0, pitch, origin, false);
}

bool emit_play_sound_on(const char* file, int entity_index, float volume, int pitch, float attenuation, const std::string& owner = std::string()) {
    if (!sound_ready() || !valid_file(file) || !level_running() || entity_index < 1 || entity_index >= 8192) return false;
    clamp_sound(volume, pitch, attenuation);
    SoundLinkMessage m = sound_message(sound_op_on, owner, file, volume, pitch, attenuation);
    m.entity_index = static_cast<std::uint16_t>(entity_index);
    if (sound_waits(std::move(m))) return true;
    return call_emit(entity_index, channel_auto, file, volume, attenuation, 0, pitch, nullptr, true);
}

bool emit_stop_sound(const char* file, int entity_index) {
    if (!sound_ready() || !valid_file(file)) return false;
    waiting_sounds.stop(file, entity_index);
    if (entity_index >= 1) return call_emit(entity_index, channel_auto, file, 0.0f, 0.0f, snd_stop, 100, nullptr, true);
    const bool a = call_emit(view_entity, channel_auto, file, 0.0f, 0.0f, snd_stop, 100, nullptr, true);
    const float zero[3] = {0, 0, 0};
    const bool b = level_running() && call_emit(world_entity, channel_static, file, 0.0f, 0.0f, snd_stop, 100, zero, false);
    return a || b;
}
}

std::string encode_camera_link(const CameraLinkMessage& m) {
    LinkWriter w;
    write_camera_link(w, m);
    return w.data();
}

bool decode_camera_link(const void* data, std::size_t size, CameraLinkMessage& out) {
    LinkReader r(data, size);
    return read_camera_link(r, out);
}

std::string encode_sound_link(const SoundLinkMessage& m) {
    LinkWriter w;
    write_sound_link(w, m);
    return w.data();
}

bool decode_sound_link(const void* data, std::size_t size, SoundLinkMessage& out) {
    LinkReader r(data, size);
    return read_sound_link(r, out);
}

std::uint64_t sound_dedupe_key(const SoundLinkMessage& m) {
    std::uint64_t h = fnv1a_begin();
    h = fnv1a_u32(h, m.op);
    h = fnv1a_str(h, m.owner);
    h = fnv1a_str(h, m.file);
    h = fnv1a_f32_100(h, m.volume);
    h = fnv1a_i32(h, m.pitch);
    h = fnv1a_f32_100(h, m.attenuation);
    h = fnv1a_f32_100(h, m.origin[0]);
    h = fnv1a_f32_100(h, m.origin[1]);
    h = fnv1a_f32_100(h, m.origin[2]);
    h = fnv1a_u32(h, m.entity_index);
    return h;
}

void WaitingSounds::add(SoundLinkMessage m, bool from_world) {
    const std::uint64_t key = sound_twin_key(m);
    for (auto& w : list_)
        if (w.key == key && w.from_world != from_world && !w.paired) { w.paired = true; return; }
    if (list_.size() < capacity) list_.push_back({std::move(m), key, from_world, false});
}
void WaitingSounds::stop(const char* file, int entity_index) {
    if (!file) return;
    list_.erase(std::remove_if(list_.begin(), list_.end(), [&](const Entry& w) {
        const SoundLinkMessage& m = w.message;
        return (m.op == sound_op_on ? m.entity_index == entity_index : entity_index < 1) && !_stricmp(m.file.c_str(), file);
    }), list_.end());
}
void WaitingSounds::end_level(bool from_world) {
    if (from_world) // asked for by the window's copy too: that request stays
        for (auto& w : list_) if (w.from_world && w.paired) w.from_world = w.paired = false;
    list_.erase(std::remove_if(list_.begin(), list_.end(), [&](const Entry& w) { return w.from_world == from_world; }), list_.end());
}
std::vector<SoundLinkMessage> WaitingSounds::take() {
    std::vector<SoundLinkMessage> out;
    for (auto& w : list_) out.push_back(std::move(w.message));
    list_.clear();
    return out;
}

std::uint64_t sound_twin_key(const SoundLinkMessage& m) {
    return fnv1a_u32(fnv1a_str(fnv1a_str(fnv1a_u32(fnv1a_begin(), m.op), m.owner), m.file), m.entity_index);
}

bool SharedSoundCalls::take(std::uint64_t exact, std::uint64_t twin, double now, bool from_world, bool mirrored) {
    for (auto& c : calls_) {
        const double age = now - c.time;
        if (!c.used || c.from_world == from_world || age < 0.0 || age >= window_seconds) continue;
        if ((from_world ? mirrored : c.mirrored) ? c.twin != twin : c.exact != exact) continue; // the world's call decides
        c.used = false;
        return true;
    }
    calls_[next_] = {exact, twin, now, from_world, mirrored, true};
    next_ = (next_ + 1) % capacity;
    return false;
}
bool SharedSoundCalls::window_call(const SoundLinkMessage& m, double now) { return take(sound_dedupe_key(m), sound_twin_key(m), now, false, false); }
bool SharedSoundCalls::world_call(const SoundLinkMessage& m, double now) { return take(sound_dedupe_key(m), sound_twin_key(m), now, true, m.mirrored); }
void SharedSoundCalls::renew_world_calls(double since, double now) {
    for (auto& c : calls_) if (c.used && c.from_world && c.time >= since) c.time = now;
}
void WindowCameraCalls::note(std::uint64_t key, double now) {
    for (auto& c : calls_) if (c.first == key) { c.second = now; return; }
    if (calls_.size() < 256) calls_.push_back({key, now});
}
bool WindowCameraCalls::take(std::uint64_t key, double now) {
    for (auto it = calls_.begin(); it != calls_.end(); ++it) {
        if (it->first != key) continue;
        const bool recent = now - it->second >= 0.0 && now - it->second < 1.0;
        calls_.erase(it);
        return recent;
    }
    return false;
}

namespace {
std::uint64_t camera_call_key(std::uint8_t op, const std::string& owner) { return fnv1a_str(fnv1a_u32(fnv1a_begin(), op), owner); }
bool camera_call_from_link = false; // on_camera_msg is carrying out the world's call
void window_camera_call(std::uint8_t op, Owner owner) {
    if (camera_call_from_link || split_role() != split_screen || !split_linked()) return;
    camera_calls.note(camera_call_key(op, sound_owner_name(owner)), sound_now_seconds());
}
bool camera_call_done(const CameraLinkMessage& m) {
    return m.mirrored && camera_calls.take(camera_call_key(m.op, m.owner), sound_now_seconds());
}
}

bool set_camera_third_person(bool third) {
    if (split_role() == split_world) {
        if ((camera_thread && GetCurrentThreadId() != camera_thread) || !world_level_running()) return false;
        CameraLinkMessage m;
        m.op = camera_op_mode;
        m.owner = sound_owner_name(0);
        m.third = third;
        m.mirrored = split_mirrored();
        send_camera_msg(m);
        return true;
    }
    // A mod choosing the mode itself: BLSE does not switch it back later.
    switched_third_person = restore_pending = mode_pending = false;
    if (!switch_mode(third)) {
        // From blse.level_init the player cannot switch yet: at the first game frame that can (camera_tick).
        if (GetCurrentThreadId() != camera_thread || !level_running() || !loading_screen_up() || !bind_camera()) return false;
        pending_mode = CameraLinkMessage();
        pending_mode.op = camera_op_mode;
        pending_mode.third = third;
        mode_pending = true;
        mode_tries = 0;
    }
    window_camera_call(camera_op_mode, 0);
    return true;
}

int player_fov() {
    if (!world_level_running()) return -1;
    const void* player = entity_by_index(1);
    int v = 0;
    return player && read_int_at(player, player_fov_field, v) ? v : -1;
}

bool camera_thread_allows_fov(int role, unsigned long cam_thread, unsigned long snd_thread, unsigned long current_thread) {
    const unsigned long expected = cam_thread ? cam_thread : (role == split_world ? snd_thread : 0);
    return expected != 0 && current_thread == expected;
}

bool set_player_fov(int degrees) {
    if (degrees < 0 || degrees > 179 || !camera_thread_allows_fov(split_role(), camera_thread, sound_thread, GetCurrentThreadId()) || !world_level_running()) return false;
    const void* player = entity_by_index(1);
    return player && write_int_at(player, player_fov_field, degrees);
}

namespace {
constexpr std::uint32_t rva_channels = 0x1310b08, rva_channel_count = 0x13107d4;
constexpr int channel_plays_paused = 0x9d;
unsigned char* channel_table = nullptr; // channel_t[128]
const int* channel_count = nullptr;     // how many of them are in use
const void* music_marked[sound_channels] = {}; // the sound whose flag BLSE set, per channel
std::vector<Owner> music_owners;

bool starts_with_folder(const char* p, const char* folder) { // "music/" also matches "Music\\"
    for (; *folder; ++p, ++folder) {
        const char c = *p == '\\' ? '/' : *p >= 'A' && *p <= 'Z' ? static_cast<char>(*p + 32) : *p;
        if (c != *folder) return false;
    }
    return true;
}
bool is_abs(const unsigned char* at, const void* address) {
    std::uint32_t v = 0;
    std::memcpy(&v, at, 4);
    return v == reinterpret_cast<std::uintptr_t>(address);
}
// The channels, if the mixer and StartSound use them the way analyzed.
void find_channels(HMODULE engine) {
    channel_table = nullptr;
    channel_count = nullptr;
    for (const void*& m : music_marked) m = nullptr;
    auto* base = reinterpret_cast<unsigned char*>(engine);
    if (!module_contains(engine, base + rva_channels + sound_channels * sound_channel_size - 1)) return;
    static const unsigned char reads_flag[6] = {0x38, 0x9e, 0x91, 0, 0, 0};           // cmp [esi+91h], bl (esi: the channel + 0ch)
    static const unsigned char sets_flag[7] = {0xc6, 0x86, 0x9d, 0, 0, 0, 1};         // mov byte [esi+9dh], 1
    static const unsigned char count_read[2] = {0x39, 0x1d}, first_channel[1] = {0xbe}; // cmp [count], ebx; mov esi, channels + 0ch
    if (!matches(base + 0x1346b4, reads_flag, nullptr, sizeof(reads_flag)) || !matches(base + 0x11f232, sets_flag, nullptr, sizeof(sets_flag)) ||
        !matches(base + 0x13455e, count_read, nullptr, sizeof(count_read)) || !matches(base + 0x13456f, first_channel, nullptr, sizeof(first_channel)) ||
        !is_abs(base + 0x134560, base + rva_channel_count) || !is_abs(base + 0x134570, base + rva_channels + 0xc)) return;
    channel_table = base + rva_channels;
    channel_count = reinterpret_cast<const int*>(base + rva_channel_count);
}
}

bool is_music_file(const char* name) {
    if (!name) return false;
    for (int i = 0; i < 2 && *name && std::strchr("*?!#@><^)", *name); ++i) ++name;
    while (*name == '/' || *name == '\\') ++name;
    if (starts_with_folder(name, "sound/")) name += 6;
    return starts_with_folder(name, "music/") && name[6];
}

void mark_music_channels(unsigned char* channels, int count, bool on, const void* (&marked)[sound_channels]) {
    if (count > sound_channels) count = sound_channels;
    __try {
        for (int i = 0; i < count; ++i) {
            unsigned char* ch = channels + i * sound_channel_size;
            const void* sound = *reinterpret_cast<const void* const*>(ch); // CSfxTable: starts with the file's name
            unsigned char& flag = ch[channel_plays_paused];
            if (marked[i] && (marked[i] != sound || !flag)) marked[i] = nullptr; // ended; the channel plays something else
            if (!sound) continue;
            if (on && !flag && is_music_file(static_cast<const char*>(sound))) {
                flag = 1;
                marked[i] = sound;
            } else if (!on && marked[i]) {
                flag = 0;
                marked[i] = nullptr;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool music_while_paused(Owner owner, bool on) {
    const auto at = std::find(music_owners.begin(), music_owners.end(), owner);
    if (on && at == music_owners.end()) music_owners.push_back(owner);
    if (!on && at != music_owners.end()) music_owners.erase(at);
    if (!on && music_owners.empty()) music_tick(); // the flags go back right away
    return channel_table != nullptr;
}

void music_while_paused_remove_owner(Owner owner) { music_while_paused(owner, false); }

#ifdef BLSE_OFFLINE_TESTS
std::size_t waiting_sounds_for_tests() { return waiting_sounds.size(); }
#endif

void waiting_sounds_tick() {
    if (waiting_sounds.empty()) return;
    if (!level_running()) { waiting_sounds.end_level(false); return; } // the world's wait for the window's level
    if (loading_screen_up() || !window_in_worlds_level()) return;
    if (!waiting_sounds.size()) return;
    sound_calls.clear(); // calls the two copies made while the level loaded were matched in waiting_sounds
    for (const auto& m : waiting_sounds.take()) {
        if (m.op == sound_op_play) emit_play_sound(m.file.c_str(), m.volume, m.pitch, m.owner);
        else if (m.op == sound_op_at) emit_play_sound_at(m.file.c_str(), m.origin, m.volume, m.pitch, m.attenuation, m.owner);
        else if (m.op == sound_op_on) emit_play_sound_on(m.file.c_str(), m.entity_index, m.volume, m.pitch, m.attenuation, m.owner);
    }
}

void sound_level_shutdown() {
    if (split_role() == split_world) {
        SoundLinkMessage m;
        m.op = sound_op_level_end;
        if (split_linked()) send_sound_msg(m);
        return;
    }
    waiting_sounds.end_level(false);
    if (!split_linked()) mode_pending = false; // in split mode the world's may be for the next level already
}

void sound_level_started() {
    if (split_role() != split_screen) return;
    if (world_level_ended > 0.0) sound_calls.renew_world_calls(world_level_ended, sound_now_seconds());
    world_level_ended = 0.0;
}

void music_tick() {
    static bool was_on = false;
    const bool on = !music_owners.empty();
    if (!channel_table || GetCurrentThreadId() != sound_thread || (!on && !was_on)) return;
    was_on = on;
    mark_music_channels(channel_table, on ? *channel_count : sound_channels, on, music_marked);
}

bool init_sound(HMODULE engine) {
    waiting_sounds.take(); // a new engine: no level yet
    channel_table = nullptr;
    if (engine) find_channels(engine);
    sound_iface = nullptr;
    emit_fn = nullptr;
    ambient_fn = nullptr;
    sound_thread = GetCurrentThreadId();
    if (!camera_thread && split_role() == split_world) camera_thread = sound_thread;
    ensure_camera_sound_split();
    auto create = engine ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(engine, "CreateInterface")) : nullptr;
    if (!create) return false;
    int code = 0;
    void* iface = create("IEngineSoundClient003", &code);
    if (!iface || !module_contains(engine, iface)) return false;
    void** vtable = static_cast<void**>(pointer_at(iface));
    if (!vtable || !module_contains(engine, vtable)) return false;
    void* emit = pointer_at(&vtable[slot_emit_sound]);
    if (!is_module_code(engine, emit) || !matches(emit, code_emit, mask_emit, sizeof(code_emit))) return false;
    sound_iface = iface;
    emit_fn = emit;
    void* ambient = pointer_at(&vtable[slot_emit_ambient]);
    ambient_fn = is_module_code(engine, ambient) && matches(ambient, code_ambient, mask_emit, sizeof(code_ambient)) ? ambient : nullptr;
    return true;
}

bool play_ui_sound_here(const char* file, float volume, int pitch) {
    if (!sound_ready() || !valid_file(file)) return false;
    float attenuation = 0.0f;
    clamp_sound(volume, pitch, attenuation);
    if (ambient_fn) return call_ambient(file, volume, pitch);
    return call_emit(view_entity, channel_auto, file, volume, 0.0f, snd_play_flags, pitch, nullptr, true); // play_sound's way
}

bool play_ui_sound(const char* file, float volume, int pitch, Owner owner) {
    if (split_role() == split_world || (split_role() == split_screen && split_linked())) {
        if (!split_linked() || (sound_thread && GetCurrentThreadId() != sound_thread) || !valid_file(file)) return false;
        const bool world = split_role() == split_world;
        float attenuation = 0.0f;
        clamp_sound(volume, pitch, attenuation);
        SoundLinkMessage m;
        m.op = sound_op_ui;
        m.mirrored = split_mirrored();
        m.owner = sound_owner_name(owner);
        m.file = file;
        m.volume = volume;
        m.pitch = pitch;
        if (world) {
            send_sound_msg(m);
            return true;
        }
        if (sound_calls.window_call(m, sound_now_seconds())) return true;
    }
    return play_ui_sound_here(file, volume, pitch);
}

bool ui_sound_uses_ambient() { return ambient_fn != nullptr; }

bool play_sound(const char* file, float volume, int pitch, Owner owner) {
    if (split_role() == split_world) {
        if (!split_linked() || (sound_thread && GetCurrentThreadId() != sound_thread) || !valid_file(file) || !world_level_running()) return false;
        float attenuation = 0.0f;
        clamp_sound(volume, pitch, attenuation);
        SoundLinkMessage m;
        m.mirrored = split_mirrored();
        m.op = sound_op_play;
        m.owner = sound_owner_name(owner);
        m.file = file;
        m.volume = volume;
        m.pitch = pitch;
        send_sound_msg(m);
        return true;
    }
    if (split_role() == split_screen && split_linked()) {
        if (!valid_file(file)) return false;
        float attenuation = 0.0f;
        clamp_sound(volume, pitch, attenuation);
        SoundLinkMessage m;
        m.mirrored = split_mirrored();
        m.op = sound_op_play;
        m.owner = sound_owner_name(owner);
        m.file = file;
        m.volume = volume;
        m.pitch = pitch;
        if (sound_calls.window_call(m, sound_now_seconds())) return true;
    }
    return emit_play_sound(file, volume, pitch, split_role() == split_none ? std::string() : sound_owner_name(owner));
}

bool play_sound_at(const char* file, const float (&origin)[3], float volume, int pitch, float attenuation, Owner owner) {
    if (split_role() == split_world) {
        if (!split_linked() || (sound_thread && GetCurrentThreadId() != sound_thread) || !valid_file(file) || !world_level_running()) return false;
        for (float v : origin) if (!(v == v) || v > 1e6f || v < -1e6f) return false;
        clamp_sound(volume, pitch, attenuation);
        SoundLinkMessage m;
        m.mirrored = split_mirrored();
        m.op = sound_op_at;
        m.owner = sound_owner_name(owner);
        m.file = file;
        m.volume = volume;
        m.pitch = pitch;
        m.attenuation = attenuation;
        std::memcpy(m.origin, origin, sizeof(m.origin));
        send_sound_msg(m);
        return true;
    }
    if (split_role() == split_screen && split_linked()) {
        if (!valid_file(file) || !level_running()) return false;
        for (float v : origin) if (!(v == v) || v > 1e6f || v < -1e6f) return false;
        clamp_sound(volume, pitch, attenuation);
        SoundLinkMessage m;
        m.mirrored = split_mirrored();
        m.op = sound_op_at;
        m.owner = sound_owner_name(owner);
        m.file = file;
        m.volume = volume;
        m.pitch = pitch;
        m.attenuation = attenuation;
        std::memcpy(m.origin, origin, sizeof(m.origin));
        if (sound_calls.window_call(m, sound_now_seconds())) return true;
    }
    return emit_play_sound_at(file, origin, volume, pitch, attenuation, split_role() == split_none ? std::string() : sound_owner_name(owner));
}

bool play_sound_on(const char* file, int entity_index, float volume, int pitch, float attenuation, Owner owner) {
    if (split_role() == split_world) {
        if (!split_linked() || (sound_thread && GetCurrentThreadId() != sound_thread) || !valid_file(file) || !world_level_running() ||
            entity_index < 1 || entity_index >= 8192)
            return false;
        clamp_sound(volume, pitch, attenuation);
        SoundLinkMessage m;
        m.mirrored = split_mirrored();
        m.op = sound_op_on;
        m.owner = sound_owner_name(owner);
        m.file = file;
        m.volume = volume;
        m.pitch = pitch;
        m.attenuation = attenuation;
        m.entity_index = static_cast<std::uint16_t>(entity_index);
        send_sound_msg(m);
        return true;
    }
    if (split_role() == split_screen && split_linked()) {
        if (!valid_file(file) || !level_running() || entity_index < 1 || entity_index >= 8192) return false;
        clamp_sound(volume, pitch, attenuation);
        SoundLinkMessage m;
        m.mirrored = split_mirrored();
        m.op = sound_op_on;
        m.owner = sound_owner_name(owner);
        m.file = file;
        m.volume = volume;
        m.pitch = pitch;
        m.attenuation = attenuation;
        m.entity_index = static_cast<std::uint16_t>(entity_index);
        if (sound_calls.window_call(m, sound_now_seconds())) return true;
    }
    return emit_play_sound_on(file, entity_index, volume, pitch, attenuation, split_role() == split_none ? std::string() : sound_owner_name(owner));
}

bool stop_sound(const char* file, int entity_index, Owner owner) {
    if (split_role() == split_world) {
        if (!split_linked() || (sound_thread && GetCurrentThreadId() != sound_thread) || !valid_file(file)) return false;
        SoundLinkMessage m;
        m.op = sound_op_stop;
        m.owner = sound_owner_name(owner);
        m.file = file;
        m.entity_index = entity_index >= 1 && entity_index < 8192 ? static_cast<std::uint16_t>(entity_index) : 0;
        send_sound_msg(m);
        return true;
    }
    return emit_stop_sound(file, entity_index);
}

double sound_length(const char* file) {
    if (!valid_file(file) || GetCurrentThreadId() != sound_thread) return -1.0;
    // The engine strips these prefix characters (streaming, spatial hints) from sound names.
    while (*file && std::strchr("*#@<>^)(}$!?", *file)) ++file;
    char path[300];
    if (std::snprintf(path, sizeof(path), "sound/%s", file) <= 0) return -1.0;
    for (char* p = path; *p; ++p) if (*p == '\\') *p = '/';
    static unsigned char head[16384];
    unsigned total = 0;
    const int n = read_game_file_start(path, head, sizeof(head), total);
    return n <= 0 ? -1.0 : sound_file_length(head, n, total);
}

bool camera_view(float (&origin)[3], float (&angles)[3]) {
    if (!camera_module || !level_running()) return false;
    return read_vectors(reinterpret_cast<const unsigned char*>(camera_module), origin, angles);
}

// ---------------------------------------------------------------- camera override (b0.5.32)
// CViewRender::Render(rect) (client.dll 0x10191f10, thiscall, ret 4) starts with the frame's view
// setup already in `this` (origin +0x48, angles +0x60, from SetUpView): it computes the direction
// vectors from them, stores MainViewOrigin/MainViewAngles and renders. BLSE replaces the two vectors
// at its entry. The first instruction is mov eax,[0x101e3128] (5 bytes, an absolute address).
namespace {
constexpr std::uint32_t rva_render = 0x191f10, rva_render_operand = 0x1e3128;
constexpr std::size_t view_origin = 0x48, view_angles = 0x60;
InlineHook render_hook;
struct Override { bool origin, angles; float o[3], a[3]; };
Override view_override = {false, false, {0, 0, 0}, {0, 0, 0}};
typedef void (__fastcall* RenderFn)(void*, void*, void*);
void write_view(void* self) {
    __try {
        auto* p = static_cast<unsigned char*>(self);
        if (view_override.origin) std::memcpy(p + view_origin, view_override.o, sizeof(view_override.o));
        if (view_override.angles) std::memcpy(p + view_angles, view_override.a, sizeof(view_override.a));
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// ---- small shifts of the game's own view (0.8.1)
struct OwnedShift { Owner owner; CameraShift shift; };
std::vector<OwnedShift> shifts;
CameraShift shift_sum;
constexpr std::size_t view_origin_2 = 0x54;                                    // SetUpView's second copy of the origin
constexpr std::size_t view_hands = 0x2B8, hands_size = 44, hands_origin = 8, hands_angles = 0x14; // CViewModelInfo[2]
constexpr int hands_count = 2;
struct ViewParts { float origin[3], angles[3], origin_2[3], hands[hands_count][2][3]; };
bool read_parts(void* self, ViewParts& v) {
    __try {
        const auto* p = static_cast<const unsigned char*>(self);
        std::memcpy(v.origin, p + view_origin, 12);
        std::memcpy(v.angles, p + view_angles, 12);
        std::memcpy(v.origin_2, p + view_origin_2, 12);
        for (int i = 0; i < hands_count; ++i) {
            std::memcpy(v.hands[i][0], p + view_hands + hands_size * i + hands_origin, 12);
            std::memcpy(v.hands[i][1], p + view_hands + hands_size * i + hands_angles, 12);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void write_parts(void* self, const ViewParts& v) {
    __try {
        auto* p = static_cast<unsigned char*>(self);
        std::memcpy(p + view_origin, v.origin, 12);
        std::memcpy(p + view_angles, v.angles, 12);
        std::memcpy(p + view_origin_2, v.origin_2, 12);
        for (int i = 0; i < hands_count; ++i) {
            std::memcpy(p + view_hands + hands_size * i + hands_origin, v.hands[i][0], 12);
            std::memcpy(p + view_hands + hands_size * i + hands_angles, v.hands[i][1], 12);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void __fastcall hook_render(void* self, void* edx, void* rect) {
    const auto original = reinterpret_cast<RenderFn>(render_hook.original());
    if (view_override.origin || view_override.angles) {
        if (level_running()) write_view(self);
    } else if (!shifts.empty() && level_running()) {
        ViewParts own;
        if (read_parts(self, own)) {
            ViewParts moved = own;
            shift_view(shift_sum, moved.origin, moved.angles, moved.hands, hands_count);
            std::memcpy(moved.origin_2, moved.origin, sizeof(moved.origin_2));
            write_parts(self, moved);
            original(self, edx, rect);
            write_parts(self, own); // whoever looks at it before the next frame's setup finds the game's
            return;
        }
    }
    original(self, edx, rect);
}
HMODULE render_module = nullptr; // the client.dll the render hook was installed in
bool install_render_hook() {
    if (!camera_module) return false;
    auto* base = reinterpret_cast<unsigned char*>(camera_module);
    // Checked in the code, not by the module's address: an engine restart can load client.dll again
    // at the same address, unpatched (prerelease-a).
    if (render_hook.original() && render_module == camera_module && jumps_to(base + rva_render, reinterpret_cast<void*>(&hook_render))) return true;
    unsigned char expected[5] = {0xA1};
    const std::uint32_t operand = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(base + rva_render_operand));
    std::memcpy(expected + 1, &operand, 4);
    const HookResult r = render_hook.install(base + rva_render, expected, sizeof(expected), reinterpret_cast<void*>(&hook_render),
                                             internal_owner, "BLSE: camera override");
    const bool ok = r == HookResult::installed || r == HookResult::already_installed;
    if (ok) render_module = camera_module;
    return ok;
}
bool finite_value(float v) { return v == v && v < 1e7f && v > -1e7f; }
void sum_shifts() {
    CameraShift all;
    for (const OwnedShift& s : shifts)
        for (int i = 0; i < 3; ++i) {
            all.move[i] += s.shift.move[i];
            all.turn[i] += s.shift.turn[i];
            all.hands_move[i] += s.shift.hands_move[i];
            all.hands_turn[i] += s.shift.hands_turn[i];
        }
    shift_sum = all;
}
Owner camera_owner = 0; // who placed the camera
bool shadow_keep_mode = false;
bool camera_from_link = false;
bool camera_sound_split_wired = false;
void restore_third_person() {
    if (switched_third_person && camera_third_person() == 1) switch_mode(false);
    switched_third_person = restore_pending = false;
}

bool set_camera_view_local(Owner owner, const float* origin, const float* angles, bool keep_mode, bool from_link) {
    if (GetCurrentThreadId() != camera_thread || (!origin && !angles)) return false;
    for (int i = 0; i < 3; ++i)
        if ((origin && !finite_value(origin[i])) || (angles && !finite_value(angles[i]))) return false;
    if (!install_render_hook()) return false;
    Override o = {origin != nullptr, angles != nullptr, {0, 0, 0}, {0, 0, 0}};
    if (origin) std::memcpy(o.o, origin, sizeof(o.o));
    if (angles) std::memcpy(o.a, angles, sizeof(o.a));
    view_override = o;
    camera_owner = owner;
    camera_from_link = from_link;
    // The game draws the player's own model only in third person (invisible from a placed
    // camera): while the camera has its own position, BLSE switches to third person through the
    // game's toggle and back afterwards. (Setting CInput's flag alone left the game in third person
    // after the flag was put back: the toggle also tells the player.) keep_mode: no switch (0.7).
    if (origin && !keep_mode && restore_pending) {
        restore_pending = false; // still in the third person BLSE switched to before the level changed
        switched_third_person = true;
    } else if (origin && !keep_mode && !switched_third_person && camera_third_person() == 0) {
        switched_third_person = switch_mode(true);
    } else if (origin && keep_mode) {
        // back to the player's own mode if an earlier call switched; a switch-back still pending after a
        // level change stays pending (camera_tick)
        if (switched_third_person && camera_third_person() == 1) switch_mode(false);
        switched_third_person = false;
    } else if (!origin) {
        restore_third_person();
    }
    return true;
}

void on_camera_msg(LinkReader& r) {
    if (split_role() != split_screen) return;
    CameraLinkMessage m;
    if (!read_camera_link(r, m)) return;
    if (m.op == camera_op_mode && (!window_in_worlds_level() || loading_screen_up())) { // camera_tick
        pending_mode = std::move(m);
        mode_pending = true;
        mode_tries = 0;
        return;
    }
    if ((m.op != camera_op_view || level_running()) && camera_call_done(m)) return;
    struct FromLink {
        const bool before = camera_call_from_link;
        FromLink() { camera_call_from_link = true; }
        ~FromLink() { camera_call_from_link = before; }
    } from_link;
    switch (m.op) {
    case camera_op_view:
        if (!level_running()) return; // snapshot after shown brings it
        set_camera_view_local(split_resolve_owner(m.owner), m.has_origin ? m.origin : nullptr, m.has_angles ? m.angles : nullptr, m.keep_mode, true);
        break;
    case camera_op_clear:
        clear_camera_view();
        break;
    case camera_op_owner_gone:
        clear_camera_view_of(split_resolve_owner(m.owner));
        break;
    case camera_op_mode:
        set_camera_third_person(m.third);
        break;
    default: break;
    }
}

void on_sound_msg(LinkReader& r) {
    if (split_role() != split_screen) return;
    SoundLinkMessage m;
    if (!read_sound_link(r, m)) return;
    if (m.op == sound_op_level_end) {
        waiting_sounds.end_level(true);
        mode_pending = false;
        world_level_ended = sound_now_seconds();
        return;
    }
    if (m.op != sound_op_ui && (!window_in_worlds_level() || loading_screen_up())) { // interface sounds: also in the main menu
        if (m.op != sound_op_stop) { waiting_sounds.add(std::move(m), true); return; }
        waiting_sounds.stop(m.file.c_str(), m.entity_index);
        if (!level_running()) return;
    }
    if (m.op != sound_op_stop && sound_calls.world_call(m, sound_now_seconds())) return;
    switch (m.op) {
    case sound_op_play: emit_play_sound(m.file.c_str(), m.volume, m.pitch); break;
    case sound_op_at: emit_play_sound_at(m.file.c_str(), m.origin, m.volume, m.pitch, m.attenuation); break;
    case sound_op_on: emit_play_sound_on(m.file.c_str(), m.entity_index, m.volume, m.pitch, m.attenuation); break;
    case sound_op_stop: emit_stop_sound(m.file.c_str(), m.entity_index); break;
    case sound_op_ui: play_ui_sound_here(m.file.c_str(), m.volume, m.pitch); break;
    default: break;
    }
}

void on_camera_snapshot() {
    if (split_role() != split_world || !camera_view_overridden()) return;
    CameraLinkMessage m;
    m.op = camera_op_view;
    m.owner = split_owner_name(camera_owner);
    m.has_origin = view_override.origin;
    std::memcpy(m.origin, view_override.o, sizeof(m.origin));
    m.has_angles = view_override.angles;
    std::memcpy(m.angles, view_override.a, sizeof(m.angles));
    m.keep_mode = shadow_keep_mode;
    send_camera_msg(m);
}

void on_camera_sound_drop() {
    if (split_role() != split_screen) return;
    if (camera_from_link) clear_camera_view();
    sound_calls.clear();
    camera_calls.clear();
    // Not the waiting sounds: this also runs when the window shows a new level, for which the world asked for them.
}
void on_sound_link_down() {
    if (split_role() != split_screen) return;
    waiting_sounds.end_level(true);
    mode_pending = false;
    world_level_ended = 0.0;
}
}

void ensure_camera_sound_split() {
    if (camera_sound_split_wired) return;
    camera_sound_split_wired = true;
    split_bridge_on("camera", on_camera_msg);
    split_bridge_on("sound", on_sound_msg);
    split_bridge_snapshot(on_camera_snapshot);
    split_bridge_on_drop(on_camera_sound_drop);
    split_bridge_on_link(nullptr, on_sound_link_down);
}

bool set_camera_view(Owner owner, const float* origin, const float* angles, bool keep_mode) {
    if (split_role() == split_world) {
        if ((camera_thread && GetCurrentThreadId() != camera_thread) || (!origin && !angles)) return false;
        for (int i = 0; i < 3; ++i)
            if ((origin && !finite_value(origin[i])) || (angles && !finite_value(angles[i]))) return false;
        Override o = {origin != nullptr, angles != nullptr, {0, 0, 0}, {0, 0, 0}};
        if (origin) std::memcpy(o.o, origin, sizeof(o.o));
        if (angles) std::memcpy(o.a, angles, sizeof(o.a));
        view_override = o;
        camera_owner = owner;
        shadow_keep_mode = keep_mode;
        CameraLinkMessage m;
        m.op = camera_op_view;
        m.owner = split_owner_name(owner);
        m.has_origin = o.origin;
        std::memcpy(m.origin, o.o, sizeof(m.origin));
        m.has_angles = o.angles;
        std::memcpy(m.angles, o.a, sizeof(m.angles));
        m.keep_mode = keep_mode;
        m.mirrored = split_mirrored();
        send_camera_msg(m);
        return true;
    }
    if (!set_camera_view_local(owner, origin, angles, keep_mode, false)) return false;
    window_camera_call(camera_op_view, owner);
    return true;
}

void clear_camera_view() {
    if (split_role() == split_world) {
        view_override.origin = view_override.angles = false;
        camera_owner = 0;
        shadow_keep_mode = false;
        CameraLinkMessage m;
        m.op = camera_op_clear;
        m.owner = sound_owner_name(0);
        m.mirrored = split_mirrored();
        send_camera_msg(m);
        return;
    }
    window_camera_call(camera_op_clear, 0);
    view_override.origin = view_override.angles = false;
    camera_owner = 0;
    camera_from_link = false;
    restore_third_person();
}

void clear_camera_view_of(Owner owner) {
    if (split_role() == split_world) {
        if (camera_view_overridden() && camera_owner == owner) {
            view_override.origin = view_override.angles = false;
            camera_owner = 0;
            shadow_keep_mode = false;
            CameraLinkMessage m;
            m.op = camera_op_owner_gone;
            m.owner = split_owner_name(owner);
            m.mirrored = split_mirrored();
            send_camera_msg(m);
        }
        return;
    }
    window_camera_call(camera_op_owner_gone, owner);
    if (camera_view_overridden() && camera_owner == owner) clear_camera_view();
}

// ---- the view moved a little (0.8.1)
namespace {
using Matrix = float[3][3]; // columns: forward, left, up
void to_matrix(const float (&a)[3], Matrix& m) {
    constexpr float deg = 3.14159265358979f / 180.0f;
    const float sp = std::sin(a[0] * deg), cp = std::cos(a[0] * deg), sy = std::sin(a[1] * deg), cy = std::cos(a[1] * deg),
                sr = std::sin(a[2] * deg), cr = std::cos(a[2] * deg);
    m[0][0] = cp * cy; m[0][1] = sr * sp * cy - cr * sy; m[0][2] = cr * sp * cy + sr * sy;
    m[1][0] = cp * sy; m[1][1] = sr * sp * sy + cr * cy; m[1][2] = cr * sp * sy - sr * cy;
    m[2][0] = -sp;     m[2][1] = sr * cp;                m[2][2] = cr * cp;
}
void to_angles(const Matrix& m, float (&a)[3]) {
    constexpr float rad = 180.0f / 3.14159265358979f;
    const float flat = std::sqrt(m[0][0] * m[0][0] + m[1][0] * m[1][0]);
    a[0] = std::atan2(-m[2][0], flat) * rad;
    if (flat > 0.001f) {
        a[1] = std::atan2(m[1][0], m[0][0]) * rad;
        a[2] = std::atan2(m[2][1], m[2][2]) * rad;
    } else { // straight up or down: yaw and roll are the same turn
        a[1] = std::atan2(-m[0][1], m[1][1]) * rad;
        a[2] = 0.0f;
    }
}
void multiply(const Matrix& a, const Matrix& b, Matrix& out) {
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) out[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
}
}

void shift_view(const CameraShift& s, float (&origin)[3], float (&angles)[3], float (*hands)[2][3], int count) {
    Matrix was, now, hands_turn, back;
    to_matrix(angles, was);
    const float o[3] = {origin[0], origin[1], origin[2]};
    for (int i = 0; i < 3; ++i) origin[i] += was[i][0] * s.move[0] - was[i][1] * s.move[1] + was[i][2] * s.move[2];
    float a[3] = {std::clamp(angles[0] + s.turn[0], -89.9f, 89.9f), angles[1] + s.turn[1], angles[2] + s.turn[2]};
    if (angles[0] > 89.9f || angles[0] < -89.9f) a[0] = angles[0];
    to_matrix(a, now);
    to_matrix(s.hands_turn, hands_turn);
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) back[i][j] = was[j][i];
    for (int n = 0; n < count; ++n) {
        float(&at)[3] = hands[n][0];
        const float d[3] = {at[0] - o[0], at[1] - o[1], at[2] - o[2]};
        if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > 128.0f * 128.0f) continue; // not in use: no place near the eye
        float in_view[3]; // forward, left, up
        for (int i = 0; i < 3; ++i) in_view[i] = back[i][0] * d[0] + back[i][1] * d[1] + back[i][2] * d[2];
        in_view[0] += s.hands_move[0];
        in_view[1] -= s.hands_move[1];
        in_view[2] += s.hands_move[2];
        for (int i = 0; i < 3; ++i) at[i] = origin[i] + now[i][0] * in_view[0] + now[i][1] * in_view[1] + now[i][2] * in_view[2];
        Matrix own, rel, turned, all;
        to_matrix(hands[n][1], own);
        multiply(back, own, rel);
        multiply(hands_turn, rel, turned);
        multiply(now, turned, all);
        to_angles(all, hands[n][1]);
    }
    for (int i = 0; i < 3; ++i) angles[i] = a[i];
}

bool set_camera_shift(Owner owner, const float* move, const float* turn, const float* hands_move, const float* hands_turn) {
    if (split_role() == split_world) return false; // nothing is drawn there
    if (!camera_module || GetCurrentThreadId() != camera_thread) return false;
    if (!move && !turn && !hands_move && !hands_turn) { clear_camera_shift_of(owner); return true; }
    CameraShift s;
    auto take = [](const float* from, float (&to)[3], float limit) {
        for (int i = 0; from && i < 3; ++i) {
            if (!finite_value(from[i])) return false;
            to[i] = std::clamp(from[i], -limit, limit);
        }
        return true;
    };
    if (!take(move, s.move, 16.0f) || !take(turn, s.turn, 45.0f) || !take(hands_move, s.hands_move, 16.0f) || !take(hands_turn, s.hands_turn, 45.0f)) return false;
    if (!level_running() || !install_render_hook()) return false;
    auto it = std::find_if(shifts.begin(), shifts.end(), [&](const OwnedShift& o) { return o.owner == owner; });
    if (it == shifts.end()) shifts.push_back({owner, s});
    else it->shift = s;
    sum_shifts();
    return true;
}

void clear_camera_shift_of(Owner owner) {
    shifts.erase(std::remove_if(shifts.begin(), shifts.end(), [&](const OwnedShift& o) { return o.owner == owner; }), shifts.end());
    sum_shifts();
}

// The client's player (0x104a0d50): the velocity at +0xa8 and the flags at +0x2cc (C_BasePlayer::GetFlags,
// 0x100a2450) are what the game's own CalcBob (0x1018ffd0) uses; the engine's slot 41 is the frame's time.
bool player_motion(PlayerMotion& out) {
    if (split_role() == split_world || !camera_module || GetCurrentThreadId() != camera_thread || !level_running()) return false;
    auto* base = reinterpret_cast<unsigned char*>(camera_module);
    __try {
        static const unsigned char get_flags[7] = {0x8B, 0x81, 0xCC, 0x02, 0x00, 0x00, 0xC3};
        if (std::memcmp(base + 0xA2450, get_flags, sizeof(get_flags)) != 0) return false; // another client.dll
        const auto* player = *reinterpret_cast<unsigned char* const*>(base + 0x4A0D50);
        void* engine = *reinterpret_cast<void**>(base + 0x4A57D4);
        if (!player || !engine) return false;
        std::memcpy(out.velocity, player + 0xA8, sizeof(out.velocity));
        out.flags = *reinterpret_cast<const int*>(player + 0x2CC) & 3; // FL_ONGROUND, FL_DUCKING
        typedef double(__fastcall * FrameTimeFn)(void*, void*, int);
        out.frame_time = static_cast<float>(reinterpret_cast<FrameTimeFn>((*static_cast<void***>(engine))[41])(engine, nullptr, 0));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void apply_view_turn(float (&angles)[3], float delta_yaw, float delta_pitch) {
    angles[0] = std::clamp(angles[0] + delta_pitch, -89.0f, 89.0f);
    float yaw = std::fmod(angles[1] + delta_yaw, 360.0f);
    if (yaw > 180.0f) yaw -= 360.0f;
    else if (yaw < -180.0f) yaw += 360.0f;
    angles[1] = yaw;
}

bool camera_turn(float delta_yaw, float delta_pitch) {
    if (split_role() == split_world || !camera_module || GetCurrentThreadId() != camera_thread || !level_running()) return false;
    if (!finite_value(delta_yaw) || !finite_value(delta_pitch)) return false;
    if (delta_yaw == 0.0f && delta_pitch == 0.0f) return true;
    auto* base = reinterpret_cast<unsigned char*>(camera_module);
    __try {
        static const unsigned char get_flags[7] = {0x8B, 0x81, 0xCC, 0x02, 0x00, 0x00, 0xC3};
        if (std::memcmp(base + 0xA2450, get_flags, sizeof(get_flags)) != 0) return false; // another client.dll
        void* engine = *reinterpret_cast<void**>(base + 0x4A57D4);
        if (!engine) return false;
        void** vt = *static_cast<void***>(engine);
        typedef void(__fastcall* GetAnglesFn)(void*, void*, float*);
        typedef void(__fastcall* SetAnglesFn)(void*, void*, const float*);
        float angles[3] = {0.0f, 0.0f, 0.0f};
        reinterpret_cast<GetAnglesFn>(vt[49])(engine, nullptr, angles);
        if (!finite_value(angles[0]) || !finite_value(angles[1])) return false;
        apply_view_turn(angles, delta_yaw, delta_pitch);
        reinterpret_cast<SetAnglesFn>(vt[50])(engine, nullptr, angles);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void forget_camera_shifts() {
    shifts.clear();
    sum_shifts();
}

void camera_level_changed() {
    forget_camera_shifts();
    view_override.origin = view_override.angles = false;
    camera_owner = 0;
    shadow_keep_mode = false;
    camera_from_link = false;
    // In the middle of the level change the game's toggle may not reach the player: at the first
    // game frame that has one instead (camera_tick).
    if (switched_third_person) { restore_pending = true; restore_tries = 0; }
    switched_third_person = false;
}

namespace {
// The camera mode asked for while the level was loading: once the window's player can switch.
void pending_mode_tick() {
    if (!mode_pending || GetCurrentThreadId() != camera_thread || !window_in_worlds_level() || loading_screen_up()) return;
    if (!mode_tries && camera_call_done(pending_mode)) { mode_pending = false; return; }
    mode_pending = false;
    switched_third_person = restore_pending = false;
    if (!switch_mode(pending_mode.third)) mode_pending = ++mode_tries < 100;
}
}

void camera_tick() {
    pending_mode_tick();
    if (!restore_pending || GetCurrentThreadId() != camera_thread || !level_running()) return;
    if (camera_third_person() != 1) { restore_pending = false; return; } // first person already
    if (!(split_role() == split_screen && split_linked()) && !entity_by_index(1)) return;
    if (switch_mode(false) || ++restore_tries >= 100) restore_pending = false;
}

bool camera_view_overridden() { return view_override.origin || view_override.angles; }

}
