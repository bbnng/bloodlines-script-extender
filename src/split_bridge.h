#ifndef BLSE_SPLIT_BRIDGE_H
#define BLSE_SPLIT_BRIDGE_H
// Bridge core over the split link (0.7.2): binary codec, mirrored-context tracking, one-shot
// action deduplication, cross-process owner mapping by name, internal topic dispatch and snapshots.
// Pure helpers (LinkWriter, LinkReader, OneShotDedupe, RemoteOwners, MirroredScope) have no game
// dependencies and are tested offline.
#include "message_bus.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace blse {
class ConsoleRegistry;
// ---------------------------------------------------------------- binary codec (little-endian, v1)
constexpr std::uint8_t link_codec_version = 1;

class LinkWriter {
public:
    explicit LinkWriter(std::uint8_t version = link_codec_version) { u8(version); }
    void u8(std::uint8_t v);
    void u16(std::uint16_t v);
    void i16(std::int16_t v);
    void u32(std::uint32_t v);
    void i32(std::int32_t v);
    void f32(float v);
    void str(const std::string& s);
    void str(const char* s);
    void vec3(const float* v);
    const std::string& data() const { return buf_; }
    bool ok() const { return ok_; }
private:
    std::string buf_;
    bool ok_ = true;
};

class LinkReader {
public:
    LinkReader(const void* data, std::size_t size, std::uint8_t expected_version = link_codec_version);
    std::uint8_t u8();
    std::uint16_t u16();
    std::int16_t i16();
    std::uint32_t u32();
    std::int32_t i32();
    float f32();
    std::string str();
    void vec3(float (&out)[3]);
    bool ok() const { return ok_; }
    bool at_end() const { return ok_ && pos_ == size_; }
    std::size_t remaining() const { return ok_ ? size_ - pos_ : 0; }
private:
    bool take(void* dst, std::size_t n);
    const unsigned char* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t pos_ = 0;
    bool ok_ = false;
};

// ---------------------------------------------------------------- mirrored context
// True on the main thread while BLSE runs code that both processes run for the same trigger
// (script load, plugin load, post_load, engine_restart, level_init, level_shutdown, and events
// forwarded across the split link).
bool split_mirrored();
bool split_mirrored_topic(const char* topic);

class MirroredScope {
public:
    MirroredScope();
    ~MirroredScope();
    MirroredScope(const MirroredScope&) = delete;
    MirroredScope& operator=(const MirroredScope&) = delete;
};

// ---------------------------------------------------------------- one-shot dedupe (sounds)
// Drops a call when the same key arrived from the OTHER side less than 1.0 s ago (consuming it).
class OneShotDedupe {
public:
    static constexpr std::size_t capacity = 64;
    static constexpr double window_seconds = 1.0;
    bool drop(std::uint64_t key, double now, bool from_link);
    void clear();
private:
    struct Entry {
        std::uint64_t key = 0;
        double time = 0.0;
        bool from_link = false;
        bool used = false;
    };
    Entry ring_[capacity] = {};
    std::size_t next_ = 0;
};

// FNV-1a 64-bit key helpers for OneShotDedupe (floats rounded to 1/100).
std::uint64_t fnv1a_begin();
std::uint64_t fnv1a_bytes(std::uint64_t h, const void* data, std::size_t size);
std::uint64_t fnv1a_str(std::uint64_t h, const char* s);
std::uint64_t fnv1a_str(std::uint64_t h, const std::string& s);
std::uint64_t fnv1a_u32(std::uint64_t h, std::uint32_t v);
std::uint64_t fnv1a_i32(std::uint64_t h, std::int32_t v);
std::uint64_t fnv1a_f32_100(std::uint64_t h, float v);

// ---------------------------------------------------------------- cross-process owner names
// Maps an owner name ("python" or a plugin's name) to the receiver's local Owner id, or a stable
// synthetic Owner in a reserved range just below internal_owner (one per unknown name).
class RemoteOwners {
public:
    Owner owner_for(const std::string& name, Owner (*lookup)(const char*));
    static std::string name_of(Owner owner, const char* (*name_lookup)(Owner));
    void clear();
private:
    std::vector<std::pair<std::string, Owner>> synthetic_;
};

RemoteOwners& split_remote_owners();
Owner split_resolve_owner(const std::string& name);
std::string split_owner_name(Owner owner);

// ---------------------------------------------------------------- bridge wiring (main thread)
using LinkHandler = void (*)(LinkReader&);
void split_bridge_on(const char* name, LinkHandler handler);
bool split_bridge_send(const char* name, const LinkWriter& writer);
bool split_bridge_send_raw(const char* name, const std::string& payload);
void split_bridge_on_link(void (*up)(), void (*down)());
void split_bridge_snapshot(void (*provider)());
void split_bridge_on_drop(void (*drop)());

// Called by split_link_start, split_link_poll and hook_post_entity.
void split_bridge_init(MessageBus& bus, void (*log)(const char*));
void split_bridge_set_console(ConsoleRegistry* console);
void split_bridge_dispatch(const char* topic, const std::string& payload);
void split_bridge_link_changed(bool now_linked);
void split_bridge_notify_shown(const std::string& map);

// 0.7.2: window event forwarding, interest list, key mirroring, and world print prefixing/chunking.
bool split_forwardable_topic(const char* topic);
std::vector<std::string> split_compute_interest(const MessageBus& bus);
bool split_wanted(const char* topic);
void split_bridge_sync_interest();
void split_bridge_request_key_mirror();
void split_bridge_engine_restart();
std::string split_prefix_world_lines(const std::string& text);
std::vector<std::string> split_chunk_world_output(const std::string& text, std::size_t max_bytes = 60000);

#ifdef BLSE_OFFLINE_TESTS
using LinkTestSender = void (*)(const char* name, const std::string& payload);
void split_bridge_set_test_sender(LinkTestSender fn);
void split_bridge_run_snapshot_for_tests();
void split_bridge_run_drop_for_tests();
void split_bridge_set_wanted_for_tests(const std::vector<std::string>& topics);
void split_bridge_tap_for_tests(const char* topic, const void* payload, std::size_t size);
void split_bridge_clear_bus_for_tests();
void split_bridge_reset_key_mirror_for_tests();
#endif
}
#endif
