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
std::uint32_t hash_topic(const char* topic) {
    if (!topic || !*topic) return 0;
    std::uint32_t h = 2166136261u;
    std::size_t n = 0;
    for (; topic[n]; ++n) {
        if (n >= max_topic_length) return 0;
        h ^= static_cast<unsigned char>(topic[n]);
        h *= 16777619u;
    }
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
    for (const auto& e : entries_) {
        const std::uint32_t h = hash_topic(e.topic.c_str());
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
    }
}

const MessageBus::TopicSlot* MessageBus::find_slot(const char* topic) const {
    if (counts_.empty()) return nullptr;
    const std::uint32_t h = hash_topic(topic);
    if (!h) return nullptr;
    const std::size_t mask = counts_.size() - 1;
    std::size_t idx = h & mask;
    for (std::size_t probe = 0; probe < counts_.size(); ++probe) {
        const TopicSlot& s = counts_[idx];
        if (s.hash == 0) return nullptr;
        if (s.hash == h && s.topic == topic) return &s;
        idx = (idx + 1) & mask;
    }
    return nullptr;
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
    if (!valid_topic(topic) || (size && !payload) || depth_ >= max_publish_depth) return false;
    const bool has_subscriber = find_slot(topic) != nullptr;
    if (!has_subscriber && !tap_) return true;
    const std::string stable_topic(topic); // the caller's buffer may not outlive a callback
    std::vector<Subscription> snapshot;
    if (has_subscriber) {
        for (const auto& e : entries_) if (e.topic == stable_topic) snapshot.push_back(e.id);
    }
    struct DepthGuard { unsigned& v; explicit DepthGuard(unsigned& d) : v(d) { ++v; } ~DepthGuard() { --v; } } guard(depth_);
    struct TopicGuard {
        bool pushed = false;
        explicit TopicGuard(const char* t) { if (delivering_depth < max_publish_depth) { delivering[delivering_depth++] = t; pushed = true; } }
        ~TopicGuard() { if (pushed) --delivering_depth; }
    } topic_guard(stable_topic.c_str());
    const bool mirrored = split_mirrored_topic(stable_topic.c_str());
    auto deliver_all = [&] {
        for (auto id : snapshot) {
            auto it = std::find_if(entries_.begin(), entries_.end(), [=](const Entry& e) { return e.id == id; });
            if (it == entries_.end()) continue;
            const auto callback = it->callback;
            void* user = it->user;
            OwnerScope scope(it->owner);
            callback(stable_topic.c_str(), payload, size, user); // `it` may be invalid afterwards
        }
    };
    if (mirrored) { MirroredScope ms; deliver_all(); }
    else deliver_all();
    if (tap_) tap_(stable_topic.c_str(), payload, size);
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
