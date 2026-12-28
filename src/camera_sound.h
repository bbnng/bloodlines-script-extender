#ifndef BLSE_CAMERA_SOUND_H
#define BLSE_CAMERA_SOUND_H
// Camera and sounds (b0.5.30).
//
// Camera (client.dll, checked by code bytes): the client's CInput object is the pointer at rva
// 0x27ba58 (vtable rva 0x224d4c). Its byte +0xf0 is "third person". Slot 36 is what the
// `togglecamera` command runs (rva 0xff800): it flips the flag and lets the game apply its rules
// (sniper rifles force third person off and on, an unholstered weapon may be put away). The
// `thirdperson` / `firstperson` commands (slots 34 / 35) only set the flag.
// Field of view (vampire.dll): CBasePlayer::m_Local (+0x1e40) m_iFOV (+0x38), networked to the
// client, which renders with it; the cheat-protected `fov` command writes the same field.
//
// Sounds (engine.dll IEngineSoundClient003, checked by code bytes): slot 3 EmitSound with a filter
// naming the local player, the way client.dll plays player/stealth_discovered.wav (see the .cpp);
// SND_STOP (4) on the same entity and channel stops it. Paths are below sound/.
// (Slot 12 GetSoundDuration returned nonsense: 0.0025 s for a one-second sound.)
#include "message_bus.h"
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
namespace blse {
// Remembers client.dll; the camera is bound (and its code checked) at the first use.
bool init_camera(HMODULE client_dll);
// 1 third person, 0 first person, -1 unavailable.
int camera_third_person();
// Switches through the game's own toggle when the mode differs. False if unavailable, outside a
// level or not on the main thread. (A placed camera then no longer switches back afterwards.)
bool set_camera_third_person(bool third);
// The player's field of view (degrees; 0 = the game's default, as normally), -1 outside a level.
int player_fov();
bool set_player_fov(int degrees); // 0..179, 0 restores the default

// The view the last frame was rendered from (b0.5.31): position and angles (pitch, yaw, roll), in
// first and third person. False outside a level.
bool camera_view(float (&origin)[3], float (&angles)[3]);
// b0.5.32: renders from this position and/or these angles (null keeps the game's) until cleared or
// the level ends. Only the picture moves: the player still walks and aims as before. The hook on
// CViewRender::Render is installed at the first use. With a position BLSE switches to third person (so
// the player's character is seen) unless keep_mode (0.7): the view mode stays as the player has
// it (first person: no character, the hands and weapon drawn at the placed view), and a third person BLSE
// switched to for an earlier call is switched back.
bool set_camera_view(Owner owner, const float* origin, const float* angles, bool keep_mode = false);
void clear_camera_view();
// Clears it if this owner placed it (Python restart, a plugin disabled or unloaded).
void clear_camera_view_of(Owner owner);
// At level_init: the view goes back to the game's; third person BLSE switched to for the camera is
// switched back at the next game frame (camera_tick, from the game frame's safe point).
void camera_level_changed();
void camera_tick();
bool camera_view_overridden();

// Moves the game's own view a little (0.8.1, head bob and the like): per owner, added up, applied in the same
// hook as set_camera_view, but only while no view is placed. The view models (the hands and weapon,
// CViewRender +0x2b8, two of 44 bytes: origin +8, angles +0x14) move with it. All null ends the owner's shift.
struct CameraShift {
    float move[3] = {}, turn[3] = {};             // forward, right, up; pitch, yaw, roll
    float hands_move[3] = {}, hands_turn[3] = {}; // of the hands and weapon, in the view
};
bool set_camera_shift(Owner owner, const float* move, const float* turn, const float* hands_move, const float* hands_turn);
void clear_camera_shift_of(Owner owner);
// Exposed for tests: the shifted view, and a view model's place in it.
void shift_view(const CameraShift& shift, float (&origin)[3], float (&angles)[3], float (*hands)[2][3], int hands_count);
struct PlayerMotion { float velocity[3]; float frame_time; int flags; };
bool player_motion(PlayerMotion& out);
// Turns the player's view angles by (delta_yaw, delta_pitch) degrees (positive yaw turns left, positive pitch looks down).
bool camera_turn(float delta_yaw, float delta_pitch);
// Pure, for tests: applies relative yaw/pitch turn with pitch clamped to [-89, 89] and yaw wrapped to [-180, 180].
void apply_view_turn(float (&angles)[3], float delta_yaw, float delta_pitch);

bool init_sound(HMODULE engine_dll);
// Music (files below sound/music/) goes on while a menu pauses the game, as long as an owner asks for it.
// The mixer (engine.dll 0x134530) leaves out channels without the flag that StartSound sets for SND flag
// 0x2000 (+0x9d) while the game is paused; music_tick, once per painted frame, sets it for the music.
bool music_while_paused(Owner owner, bool on); // false: this engine.dll is another one
void music_while_paused_remove_owner(Owner owner);
void waiting_sounds_tick(); // each painted frame: sounds that waited for the loading screen to close
void sound_level_shutdown(); // sounds still waiting for the level that ends are dropped
void sound_level_started();  // before the mods hear of the new level
void music_tick();
// Exposed for tests: "music/..." after the sound prefix characters and an optional "sound/".
bool is_music_file(const char* name);
// Exposed for tests: sets the flag of music channels (`on`) or takes it from those in `marked` again.
constexpr int sound_channels = 128, sound_channel_size = 0xa0;
void mark_music_channels(unsigned char* channels, int count, bool on, const void* (&marked)[sound_channels]);
// Heard by the player without position (also while the game is paused by a menu or the console).
bool play_sound(const char* file, float volume, int pitch, Owner owner = 0);
// C33: an interface sound, the way the game's main menu plays its own (IEngineSoundClient003 slot 10
// EmitAmbientSound, flags 0x2800), also on the main menu with no level loaded and over the paused
// Esc menu. If slot 10's code differs, it falls back to play_sound's way (slot 3, which very likely
// also plays there: not tried in game). Main thread. Button sounds (menu_sounds.h) play with it.
bool play_ui_sound(const char* file, float volume, int pitch, Owner owner);
bool play_ui_sound_here(const char* file, float volume, int pitch); // in this process, whatever the split
bool ui_sound_uses_ambient(); // true when slot 10 was found (else play_ui_sound uses slot 3)
// b0.5.31: from a point in the world, or following an entity (by index); attenuation 0 is heard
// everywhere, 0.8 is normal, larger fades faster.
bool play_sound_at(const char* file, const float (&origin)[3], float volume, int pitch, float attenuation, Owner owner = 0);
bool play_sound_on(const char* file, int entity_index, float volume, int pitch, float attenuation, Owner owner = 0);
// Stops a sound: the one on that entity, or (entity_index 0) one from play_sound or play_sound_at.
bool stop_sound(const char* file, int entity_index = 0, Owner owner = 0);
// b0.5.31: a sound file's length in seconds, read from its header (WAV: format and data size; MP3: the
// Xing/Info frame count or the bit rate) through the game's file system; -1 if unknown.
double sound_length(const char* file);
// Exposed for tests: the length of a sound file from its first `n` bytes and its total size.
double sound_file_length(const unsigned char* data, int n, unsigned total);

// ---- Split bridge codecs and helpers (0.7.2, pure; tested in unit_tests).
enum CameraLinkOp : std::uint8_t { camera_op_view = 0, camera_op_clear = 1, camera_op_owner_gone = 2, camera_op_mode = 3 };
struct CameraLinkMessage {
    std::uint8_t op = camera_op_view;
    std::string owner;
    bool has_origin = false;
    float origin[3] = {0, 0, 0};
    bool has_angles = false;
    float angles[3] = {0, 0, 0};
    bool keep_mode = false;
    bool third = false;
    bool mirrored = false; // as in SoundLinkMessage
};
std::string encode_camera_link(const CameraLinkMessage& m);
bool decode_camera_link(const void* data, std::size_t size, CameraLinkMessage& out);

enum SoundLinkOp : std::uint8_t { sound_op_play = 0, sound_op_at = 1, sound_op_on = 2, sound_op_stop = 3, sound_op_ui = 4,
                                  sound_op_level_end = 5 }; // the world's level ended: its waiting sounds go
struct SoundLinkMessage {
    std::uint8_t op = sound_op_play;
    std::string owner;
    std::string file;
    float volume = 1.0f;
    std::int32_t pitch = 100;
    float attenuation = 0.0f;
    float origin[3] = {0, 0, 0};
    std::uint16_t entity_index = 0;
    // Asked for from an event that both processes have (split_mirrored). A plugin, or a mod that runs in both,
    // makes the same call in the window; a script that runs only in the world (the normal case) does not.
    // The window leaves it out only if its own copy just made it.
    bool mirrored = false;
};
std::string encode_sound_link(const SoundLinkMessage& m);
bool decode_sound_link(const void* data, std::size_t size, SoundLinkMessage& out);
std::uint64_t sound_dedupe_key(const SoundLinkMessage& m);
// The same call by the other process's copy: its volume, pitch and place may differ a little (random pitch).
std::uint64_t sound_twin_key(const SoundLinkMessage& m);

// Split mode, in the window: which sound calls the two copies of a mod share. One entry is one call, waiting
// for the other side's: a call from an event both processes have (SoundLinkMessage::mirrored) is matched by its
// twin key, any other by all its values. Matching uses the entry up, so a later call is heard again.
class SharedSoundCalls {
public:
    static constexpr std::size_t capacity = 64;
    static constexpr double window_seconds = 1.0;
    bool window_call(const SoundLinkMessage& m, double now); // true: the world's copy already had it played
    bool world_call(const SoundLinkMessage& m, double now);  // true: the window's copy already played it
    // The window's level starts, up to many seconds after the world's: calls the world made since `since`
    // count as made now.
    void renew_world_calls(double since, double now);
    void clear() { for (auto& c : calls_) c = Call(); next_ = 0; }
private:
    struct Call { std::uint64_t exact = 0, twin = 0; double time = 0; bool from_world = false, mirrored = false, used = false; };
    bool take(std::uint64_t exact, std::uint64_t twin, double now, bool from_world, bool mirrored);
    Call calls_[capacity] = {};
    std::size_t next_ = 0;
};

// The window's own camera calls, per operation and owner: the world's copy of the same call is left out.
// The other way round nothing is left out, as repeating a camera call does no harm.
class WindowCameraCalls {
public:
    void note(std::uint64_t key, double now);
    bool take(std::uint64_t key, double now); // true: made less than a second ago; once per call
    void clear() { calls_.clear(); }
private:
    std::vector<std::pair<std::uint64_t, double>> calls_;
};

// Sounds asked for while a level loads; they start when its loading screen closes. In split mode the
// world's level starts first, so its sounds can come before the window has a level at all, and they end
// with the world's level, not with the window's. A mod that runs in both processes asks in both: the
// second request, from the other side, is the same sound.
class WaitingSounds {
public:
    static constexpr std::size_t capacity = 32;
    void add(SoundLinkMessage m, bool from_world);
    void stop(const char* file, int entity_index); // as stop_sound
    void end_level(bool from_world);               // drops that side's sounds
    bool empty() const { return list_.empty(); }
    std::size_t size() const { return list_.size(); }
    std::vector<SoundLinkMessage> take();
private:
    struct Entry { SoundLinkMessage message; std::uint64_t key; bool from_world; bool paired; };
    std::vector<Entry> list_;
};
#ifdef BLSE_OFFLINE_TESTS
std::size_t waiting_sounds_for_tests();
#endif
bool camera_thread_allows_fov(int role, unsigned long cam_thread, unsigned long snd_thread, unsigned long current_thread);
}
#endif
