#ifndef BLSE_SPLIT_LINK_H
#define BLSE_SPLIT_LINK_H
// The split link: Memory Expansion's process split ([Split] enabled = 1) runs the game's world
// (vampire.dll, Python, AI, the save games) in a second Vampire.exe with no window (-memx_server) and
// the game window (client.dll: drawing, HUD, keys, sounds) in the first. Each process loads its own BLSE.
// The link lets the two copies talk: plugins send messages to the other process (split_send), and the
// game process gets the level lifecycle and game frames of the level it shows.
//
// Roles: 0 one process (single player; nothing here runs), 1 the world's process, 2 the game window's
// process. Messages go over two named pipes, \\.\pipe\blse-link-<game process id>-w (to the world) and
// -s (to the screen); the game process is their server, and a world process connects when it starts.
#include <windows.h>
#include <cstddef>
#include <cstdint>

namespace blse {
class MessageBus;

enum { split_none = 0, split_world = 1, split_screen = 2 };
int split_role();          // fixed for the process (read once)
bool split_linked();       // the other process is connected now
// Starts the link threads (roles 1 and 2). Main thread, once.
void split_link_start(MessageBus& bus, DWORD main_thread, void (*log)(const char*));
// Queues a message for the other process: published there on its main thread, at its next frame, to
// the subscribers of `topic`. False when not linked or the message is too big.
bool split_send(const char* topic, const void* payload, std::size_t size);
// Main thread: publishes the messages that arrived.
void split_link_poll();

// Game process (role 2): client.dll's level start and end (CHLClient's LevelInitPreEntity,
// LevelInitPostEntity, LevelShutdown) while linked: blse.level_init / blse.level_shutdown and a
// running level for BLSE's client-side features. Installed at loaded_client.
const char* split_install_client_level(HMODULE client);
// client.dll's interfaces are registered after loaded_client: from then on (and again after an engine
// restart) the painted frames try until the hook is in. Main thread.
void split_client_level_wanted();
void split_client_level_tick();
bool split_client_level();       // the game shows a level of the world's process (and is linked)
bool split_client_level_shown(); // the game shows a level of the world's process (even if the link just dropped)
// 0.7.2: runs a lightweight callback on the reader thread for a specific internal topic (e.g. item classes).
void split_link_set_reader_hook(const char* topic, void (*fn)(const void* payload, std::size_t size));

// 0.7.2: process-split feature gates. Return true when the caller is in the wrong process for a
// window-only feature (role 1) or a world-only feature (role 2 while linked). When `feature` and
// `explanation` are given, logs one line per feature and process.
bool split_refuse_window_feature(const char* feature, const char* explanation);
bool split_refuse_world_feature(const char* feature, const char* explanation);
// Pure link-poll transition step (0.7.2): decides down/up notifications and whether to drain incoming.
struct SplitLinkPollAction {
    bool fire_down = false;
    bool fire_up = false;
    bool take_incoming = false;
};
SplitLinkPollAction split_link_poll_step(bool& last_linked, std::uint64_t& last_gen, bool now_linked, std::uint64_t now_gen);
#ifdef BLSE_OFFLINE_TESTS
void split_set_role_for_tests(int role, bool linked);
#endif
}
#endif
