#ifndef BLSE_MESSAGE_BUS_H
#define BLSE_MESSAGE_BUS_H
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
using MessageCallback = void (*)(const char*, const void*, std::size_t, void*);
using Subscription = std::uint64_t;
using Owner = std::uintptr_t;
// The owner of BLSE's own subscriptions (never a plugin: those count up from 1 and stop below it;
// Python is ~0; remote world-process Python bridged into the screen process is internal_owner - 1).
// Owner 0 is not accepted by subscribe.
constexpr Owner internal_owner = ~static_cast<Owner>(0) - 1;
constexpr Owner remote_python_owner = ~static_cast<Owner>(0) - 2;

constexpr std::size_t max_topic_length = 128;
constexpr unsigned max_publish_depth = 16;
// 1..128 bytes, NUL-terminated.
bool valid_topic(const char* topic);
// Topics starting with "blse." are published only by BLSE itself.
bool reserved_topic(const char* topic);

// The owner whose code BLSE is running right now on this thread (0 when none, e.g. BLSE itself).
// Set while BLSE calls into a plugin: its load function, its message callbacks and its console
// commands. Used to attribute log lines; never for security decisions.
Owner current_owner();
// For crash reports: the owner whose code runs (any thread) and the thread it runs on.
Owner crash_owner(unsigned long* thread);
// For crash reports: the topics being delivered right now, outermost first. Returns the count.
int delivering_topics(const char** out, int capacity);
class OwnerScope {
public:
    explicit OwnerScope(Owner owner);
    ~OwnerScope();
    OwnerScope(const OwnerScope&) = delete;
    OwnerScope& operator=(const OwnerScope&) = delete;
private:
    Owner previous_;
    unsigned long previous_thread_;
};

// True while BLSE publishes from inside the game's own code (e.g. during an entity output). Python
// subscribers are then called at the next safe point instead of immediately; running Python in
// the middle of game internals stalled a tutorial cutscene.
bool in_game_internals();
class InternalsScope {
public:
    InternalsScope();
    ~InternalsScope();
    InternalsScope(const InternalsScope&) = delete;
    InternalsScope& operator=(const InternalsScope&) = delete;
};

// Single-threaded synchronous publish/subscribe. Owners (nonzero) group subscriptions so a
// plugin's callbacks can be removed in one step. Callbacks may subscribe, unsubscribe and
// publish re-entrantly: subscriptions added during a dispatch do not receive it, removed
// ones that have not yet run are skipped. Exceptions from callbacks propagate to the caller.
class MessageBus {
public:
    Subscription subscribe(Owner owner, const char* topic, MessageCallback callback, void* user);
    bool unsubscribe(Owner owner, Subscription subscription);
    void remove_owner(Owner owner);
    // Returns false for invalid arguments or when nesting exceeds max_publish_depth.
    bool publish(const char* topic, const void* payload, std::size_t size);
    std::size_t subscriber_count(const char* topic) const;
    // Subscribers other than internal_owner (for split-link event forwarding).
    std::size_t external_subscriber_count(const char* topic) const;
    // Incremented whenever subscriptions change (subscribe, unsubscribe, remove_owner).
    std::uint64_t revision() const { return revision_; }
    std::size_t size() const { return entries_.size(); } // every subscription (blse_debug)
    // Nesting of publish calls; restored after a caught plugin crash that skipped a publish.
    unsigned depth() const { return depth_; }
    void restore_depth(unsigned depth) { depth_ = depth; }
    // Optional tap called after local subscribers (installed only in the game window of a split).
    using PublishTap = void (*)(const char* topic, const void* payload, std::size_t size);
    void set_publish_tap(PublishTap tap) { tap_ = tap; }
private:
    struct Entry { Owner owner; Subscription id; std::string topic; MessageCallback callback; void* user; };
    struct TopicSlot {
        std::uint32_t hash = 0;
        std::string topic;
        std::size_t total = 0;
        std::size_t external = 0;
        std::vector<std::size_t> entry_indices;
    };
    void rebuild_counts();
    const TopicSlot* find_slot(const char* topic) const;
    const TopicSlot* find_slot_hashed(const char* topic, std::size_t len, std::uint32_t hash) const;
    std::vector<Entry> entries_;
    std::vector<TopicSlot> counts_;
    Subscription next_ = 1;
    unsigned depth_ = 0;
    std::uint64_t revision_ = 0;
    PublishTap tap_ = nullptr;
};
}
#endif
