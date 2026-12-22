#include "message_bus.h"
#include "plugin_guard.h"
#include "split_bridge.h"
#include <algorithm>
#include <cstring>
#include <windows.h>
namespace blse {
namespace {
Owner running_owner = 0;
DWORD running_thread = 0; // the thread `running_owner` belongs to
}

namespace {
unsigned internals_depth = 0; // only ever changed on the game's main thread
DWORD internals_thread = 0;
}

// Restored after a caught plugin crash (see plugin_guard.h).
static const bool states_registered =
    register_fault_state([]() -> std::uintptr_t { return internals_depth; }, [](std::uintptr_t v) { internals_depth = static_cast<unsigned>(v); }) &&
    register_fault_state([]() -> std::uintptr_t { return internals_thread; }, [](std::uintptr_t v) { internals_thread = static_cast<DWORD>(v); }) &&
    register_fault_state([]() -> std::uintptr_t { return running_owner; }, [](std::uintptr_t v) { running_owner = v; }) &&
    register_fault_state([]() -> std::uintptr_t { return running_thread; }, [](std::uintptr_t v) { running_thread = static_cast<DWORD>(v); });

bool in_game_internals() { return internals_depth && GetCurrentThreadId() == internals_thread; }
InternalsScope::InternalsScope() { if (!internals_depth++) internals_thread = GetCurrentThreadId(); }
InternalsScope::~InternalsScope() { --internals_depth; }

// Topics being delivered right now (nested publishes), for crash reports. Main thread only.
const char* delivering[max_publish_depth] = {};
unsigned delivering_depth = 0;

static const bool delivering_registered =
    register_fault_state([]() -> std::uintptr_t { return delivering_depth; }, [](std::uintptr_t v) { delivering_depth = static_cast<unsigned>(v); });

int delivering_topics(const char** out, int capacity) {
    int n = 0;
    for (unsigned i = 0; i < delivering_depth && i < max_publish_depth && n < capacity; ++i) out[n++] = delivering[i];
    return n;
}

Owner crash_owner(unsigned long* thread) {
    if (thread) *thread = running_thread;
    return running_owner;
}

Owner current_owner() { return running_owner && GetCurrentThreadId() == running_thread ? running_owner : 0; }

OwnerScope::OwnerScope(Owner owner) : previous_(running_owner), previous_thread_(running_thread) {
    running_owner = owner;
    running_thread = GetCurrentThreadId();
}

OwnerScope::~OwnerScope() {
    running_owner = previous_;
    running_thread = previous_thread_;
}
bool valid_topic(const char* topic) {
    if (!topic || !*topic) return false;
    std::size_t n = 0;
    while (n <= max_topic_length && topic[n]) ++n;
    return n <= max_topic_length;
}

bool reserved_topic(const char* topic) { return topic && std::strncmp(topic, "blse.", 5) == 0; }

namespace {
// 32-bit FNV-1a hash of a valid topic (1..max_topic_length bytes); returns 0 if invalid.
// Non-zero hashes mark occupied slots in MessageBus::counts_.
std::uint32_t hash_topic(const char* topic, std::size_t& out_len) {
    out_len = 0;
    if (!topic || !*topic) return 0;
    std::uint32_t h = 2166136261u;
    std::size_t n = 0;
    for (; topic[n]; ++n) {
        if (n >= max_topic_length) return 0;
        h ^= static_cast<unsigned char>(topic[n]);
        h *= 16777619u;
    }
    out_len = n;
    return h ? h : 1u;
}
std::uint32_t hash_topic_copy(const char* topic, char (&out)[max_topic_length + 1], std::size_t& out_len) {
    out_len = 0;
    if (!topic || !*topic) return 0;
    std::uint32_t h = 2166136261u;
    std::size_t n = 0;
    for (; topic[n]; ++n) {
        if (n >= max_topic_length) return 0;
        const char c = topic[n];
        out[n] = c;
        h ^= static_cast<unsigned char>(c);
        h *= 16777619u;
    }
    out[n] = '\0';
    out_len = n;
    return h ? h : 1u;
}
}

void MessageBus::rebuild_counts() {
    counts_.clear();
    if (entries_.empty()) return;
    // Size the open-addressed table to at least 2x entries (power of two, min 32) for O(1) lookups.
    std::size_t cap = 32;
    while (cap < entries_.size() * 2 + 8) cap <<= 1;
    counts_.resize(cap);
    const std::size_t mask = cap - 1;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const auto& e = entries_[i];
        std::size_t len = 0;
        const std::uint32_t h = hash_topic(e.topic.c_str(), len);
        if (!h) continue;
        std::size_t idx = h & mask;
        while (counts_[idx].hash != 0 && (counts_[idx].hash != h || counts_[idx].topic != e.topic)) {
            idx = (idx + 1) & mask;
        }
        if (counts_[idx].hash == 0) {
            counts_[idx].hash = h;
            counts_[idx].topic = e.topic;
        }
        ++counts_[idx].total;
        if (e.owner != internal_owner) ++counts_[idx].external;
        counts_[idx].entry_indices.push_back(i);
    }
}

const MessageBus::TopicSlot* MessageBus::find_slot_hashed(const char* topic, std::size_t len, std::uint32_t h) const {
    if (counts_.empty() || !h) return nullptr;
    const std::size_t mask = counts_.size() - 1;
    std::size_t idx = h & mask;
    for (std::size_t probe = 0; probe < counts_.size(); ++probe) {
        const TopicSlot& s = counts_[idx];
        if (s.hash == 0) return nullptr;
        if (s.hash == h && s.topic.size() == len && std::memcmp(s.topic.data(), topic, len) == 0) return &s;
        idx = (idx + 1) & mask;
    }
    return nullptr;
}

const MessageBus::TopicSlot* MessageBus::find_slot(const char* topic) const {
    if (counts_.empty()) return nullptr;
    std::size_t len = 0;
    const std::uint32_t h = hash_topic(topic, len);
    return find_slot_hashed(topic, len, h);
}

Subscription MessageBus::subscribe(Owner owner, const char* topic, MessageCallback callback, void* user) {
    if (!owner || !valid_topic(topic) || !callback || !next_) return 0;
    entries_.push_back({owner, next_, topic, callback, user});
    rebuild_counts();
    ++revision_;
    return next_++;
}

bool MessageBus::unsubscribe(Owner owner, Subscription id) {
    auto it = std::find_if(entries_.begin(), entries_.end(), [=](const Entry& e) { return e.owner == owner && e.id == id; });
    if (it == entries_.end()) return false;
    entries_.erase(it);
    rebuild_counts();
    ++revision_;
    return true;
}

void MessageBus::remove_owner(Owner owner) {
    const std::size_t before = entries_.size();
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [=](const Entry& e) { return e.owner == owner; }),
                   entries_.end());
    if (entries_.size() != before) {
        rebuild_counts();
        ++revision_;
    }
}

bool MessageBus::publish(const char* topic, const void* payload, std::size_t size) {
    char stable_topic[max_topic_length + 1]; // the caller's buffer may not outlive a callback
    std::size_t topic_len = 0;
    const std::uint32_t h = hash_topic_copy(topic, stable_topic, topic_len);
    if (!h || (size && !payload) || depth_ >= max_publish_depth) return false;
    const TopicSlot* slot = find_slot_hashed(stable_topic, topic_len, h);
    if (!slot && !tap_) return true;
    struct Snap { Subscription id; std::size_t idx; };
    Snap small_snap[16];
    std::vector<Snap> big_snap;
    Snap* snap_ptr = small_snap;
    std::size_t snap_count = 0;
    if (slot) {
        snap_count = slot->entry_indices.size();
        if (snap_count > 16) {
            big_snap.resize(snap_count);
            snap_ptr = big_snap.data();
        }
        for (std::size_t i = 0; i < snap_count; ++i) {
            const std::size_t idx = slot->entry_indices[i];
            snap_ptr[i] = {entries_[idx].id, idx};
        }
    }
    const std::uint64_t snap_rev = revision_;
    struct DepthGuard { unsigned& v; explicit DepthGuard(unsigned& d) : v(d) { ++v; } ~DepthGuard() { --v; } } guard(depth_);
    struct TopicGuard {
        bool pushed = false;
        explicit TopicGuard(const char* t) { if (delivering_depth < max_publish_depth) { delivering[delivering_depth++] = t; pushed = true; } }
        ~TopicGuard() { if (pushed) --delivering_depth; }
    } topic_guard(stable_topic);
    const bool mirrored = split_mirrored_topic(stable_topic);
    auto deliver_all = [&] {
        for (std::size_t i = 0; i < snap_count; ++i) {
            const Entry* entry = nullptr;
            if (revision_ == snap_rev) {
                entry = &entries_[snap_ptr[i].idx];
            } else {
                const Subscription id = snap_ptr[i].id;
                auto it = std::find_if(entries_.begin(), entries_.end(), [id](const Entry& e) { return e.id == id; });
                if (it != entries_.end()) entry = &*it;
            }
            if (!entry) continue;
            const auto callback = entry->callback;
            void* user = entry->user;
            OwnerScope scope(entry->owner);
            callback(stable_topic, payload, size, user); // `entry` may be invalid afterwards
        }
    };
    if (mirrored) { MirroredScope ms; deliver_all(); }
    else deliver_all();
    if (tap_) tap_(stable_topic, payload, size);
    return true;
}

std::size_t MessageBus::subscriber_count(const char* topic) const {
    const TopicSlot* s = find_slot(topic);
    return s ? s->total : 0;
}

std::size_t MessageBus::external_subscriber_count(const char* topic) const {
    const TopicSlot* s = find_slot(topic);
    return s ? s->external : 0;
}
}
