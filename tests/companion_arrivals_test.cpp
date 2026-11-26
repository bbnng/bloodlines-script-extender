// Offline fixture: compile the real companion implementation against a controlled engine.
// No hooks, game DLL, Python interpreter or filesystem save is used.
#include "companions.h"
#include "appearance.h"
#include "blse_api.h"
#include "entity_data.h"
#include "entity_outputs.h"
#include "game_entities.h"
#include "game_events.h"
#include "inline_hook.h"
#include "log.h"
#include "menus.h"
#include "models.h"
#include "module_check.h"
#include "npc_ai.h"
#include "save_store.h"
#include <functional>
#include <map>
#include <cstdio>
#include <cstring>
#include <algorithm>
namespace fixture {
struct Entity { unsigned char bytes[0x5cc4] = {}; bool exists = true; } entities[8];
bool duplicate_names = false;
std::function<void(unsigned)> calm_action, follow_action;
std::vector<unsigned> calmed, followed;
const void* by_index(int i) { return i >= 2 && i < 8 && entities[i].exists ? &entities[i] : nullptr; }
const void* by_handle(unsigned h) { return h >= 8192 ? by_index(static_cast<int>(h & 0x1fff)) : nullptr; }
const void* by_ref(unsigned h) { return h < 8192 ? by_index(static_cast<int>(h)) : by_handle(h); }
unsigned handle(const void* p) { for (int i = 2; i < 8; ++i) if (p == &entities[i] && entities[i].exists) return 8192u + i; return blse::no_entity; }
std::string classname(const void*) { return "npc_fixture"; }
std::string name(const void* p) { return duplicate_names ? "shared" : std::to_string(handle(p)); }
bool position(unsigned, float (&p)[3]) { p[0] = p[1] = p[2] = 0; return true; }
bool derives(const void*, const char*) { return true; }
bool running() { return true; }
const char* map() { return "new_map"; }
int restored(const std::string&, const std::string&, const float (&)[3], const std::vector<int>&) { return -1; }
bool calm(unsigned h, unsigned) { calmed.push_back(h); if (calm_action) calm_action(h); return true; }
bool follow(unsigned h, unsigned target) { if (target == 1) { followed.push_back(h); if (follow_action) follow_action(h); } return true; }
}
#define entity_by_index fixture::by_index
#define entity_from_handle fixture::by_handle
#define entity_from_ref fixture::by_ref
#define entity_handle fixture::handle
#define entity_classname fixture::classname
#define entity_name fixture::name
#define entity_position fixture::position
#define rtti_derives_from fixture::derives
#define level_running fixture::running
#define world_level_running fixture::running
#define current_map fixture::map
#define find_restored_entity fixture::restored
#define set_enemy fixture::calm
#define follow_npc fixture::follow
#include "../src/companions.cpp"
#undef entity_by_index
#undef entity_from_handle
#undef entity_from_ref
#undef entity_handle
#undef entity_classname
#undef entity_name
#undef entity_position
#undef rtti_derives_from
#undef level_running
#undef world_level_running
#undef current_map
#undef find_restored_entity
#undef set_enemy
#undef follow_npc

namespace blse { // access implementation state only in this fixture translation unit
struct MemoryStore : SaveStore {
    std::map<std::string, std::string> values;
    bool set(const char*, const void*, std::size_t) override { return false; }
    bool get(const char*, std::string&) override { return false; }
    bool set_reserved(const char* k, const void* p, std::size_t n) override {
        if (p) values[k] = std::string(static_cast<const char*>(p), n); else values.erase(k);
        return true;
    }
    bool get_reserved(const char* k, std::string& out) override {
        const auto i = values.find(k); if (i == values.end()) return false; out = i->second; return true;
    }
};
int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)
std::vector<std::string> messages;
std::function<void()> on_arrival;
void receive(const char*, const void* p, std::size_t n, void*) {
    const std::string data(static_cast<const char*>(p), n);
    messages.push_back(data);
    if (data.compare(0, 7, "arrived") == 0 && on_arrival) on_arrival();
}
void setup(MemoryStore& memory, MessageBus& messages_bus) {
    available = true; main_thread = GetCurrentThreadId(); bus = &messages_bus;
    store = &memory; memory.values.clear(); ++level_epoch;
    active.clear(); arrivals.clear(); travellers.clear(); came_from = "old_map";
    binding = false; level_bound = false; level_seen = true; hooks_tried = hooks_ready = true;
    fixture::calm_action = {}; fixture::follow_action = {}; on_arrival = {};
    fixture::duplicate_names = false; fixture::calmed.clear(); fixture::followed.clear(); messages.clear();
    for (auto& e : fixture::entities) e.exists = true;
    std::vector<CompanionEntry> entries;
    for (int i = 2; i <= 3; ++i) {
        CompanionEntry c; c.map = "old_map"; c.index = i; c.classname = "npc_fixture";
        c.name = std::to_string(8192 + i); c.options = "follow"; entries.push_back(c);
        Traveller t = {}; t.map = c.map; t.index = i; t.classname = c.classname; t.name = c.name;
        t.options = c.options; t.companion = t.kept = true; travellers.push_back(t);
        arrivals.push_back({fixture::by_index(i), static_cast<std::size_t>(i - 2)});
    }
    CHECK(write_entries(entries));
}
void run_tests() {
    MemoryStore memory; MessageBus messages_bus;
    messages_bus.subscribe(1, BLSE_MSG_COMPANION, receive, nullptr);
    setup(memory, messages_bus); companions_tick(); companions_tick();
    CHECK(messages.size() == 2 && fixture::calmed.size() == 2 && fixture::followed.size() == 2);
    CHECK(messages[0] == std::string("arrived\0" "8194\0npc_fixture\0" "8194\0old_map", 37));
    CHECK(parse_companions(memory.values[store_key]).size() == 2);
    CHECK(fixture::calmed == std::vector<unsigned>({8194, 8195}));
    CHECK(fixture::followed == std::vector<unsigned>({8194, 8195}));
    setup(memory, messages_bus);
    fixture::duplicate_names = true;
    auto duplicate_entries = read_entries();
    for (auto& c : duplicate_entries) c.name = "shared";
    for (auto& t : travellers) t.name = "shared";
    CHECK(write_entries(duplicate_entries));
    companions_tick();
    CHECK(messages.size() == 2 && fixture::calmed.size() == 2); // not class/name cross product
    for (int scenario = 0; scenario < 6; ++scenario) {
        setup(memory, messages_bus);
        on_arrival = [scenario]() {
            if (messages.size() != 1) return;
            if (scenario == 0) CHECK(set_companion(8194, false, "")); // current
            if (scenario == 1) CHECK(set_companion(8195, false, "")); // next
            if (scenario == 2) { CHECK(set_companion(8194, false, "")); CHECK(set_companion(8195, false, "")); }
            if (scenario == 3) CHECK(set_companion(8195, true, "follow")); // same handle/options, new identity
            if (scenario == 4) { for (unsigned i = 4; i < 8; ++i) CHECK(set_companion(i, true, "")); }
            if (scenario == 5) { std::vector<CompanionInfo> list; CHECK(list_companions(false, list) && list.size() == 2); companions_tick(); }
        };
        companions_tick(); companions_tick();
        CHECK(messages.size() == ((scenario == 1 || scenario == 2 || scenario == 3) ? 1u : 2u));
    }
    // Reentry from immediate engine AI work, before arrival publication.
    for (int phase = 0; phase < 2; ++phase) {
        setup(memory, messages_bus);
        auto mutate = [](unsigned h) { if (h == 8194) { CHECK(set_companion(8194, false, "")); CHECK(set_companion(8195, false, "")); } };
        if (phase == 0) fixture::calm_action = mutate; else fixture::follow_action = mutate;
        companions_tick(); CHECK(messages.empty());
        CHECK(fixture::calmed.size() == (phase == 0 ? 1u : 2u));
        CHECK(fixture::followed.size() == (phase == 0 ? 0u : 1u));
    }
    setup(memory, messages_bus);
    fixture::calm_action = [](unsigned h) { if (h == 8194) fixture::entities[3].exists = false; };
    companions_tick(); CHECK(messages.size() == 1 && fixture::calmed.size() == 1 && fixture::followed.size() == 1);
    // A shutdown/init during dispatch cancels the batch, and outer cleanup cannot erase new work.
    setup(memory, messages_bus);
    on_arrival = []() {
        if (messages.size() != 1) return;
        on_level_shutdown(nullptr, nullptr, 0, nullptr);
        const char data[] = "new_map\0old_map\0\0" "0";
        on_level_init(nullptr, data, sizeof(data) - 1, nullptr);
        travellers.push_back({}); arrivals.push_back({nullptr, 0});
        companions_tick(); CHECK(!level_bound);
        CHECK(!set_companion(8196, true, "")); // cannot bind partially during old batch
    };
    companions_tick(); CHECK(messages.size() == 1 && arrivals.size() == 1 && travellers.size() == 1);
    setup(memory, messages_bus);
    on_arrival = []() { set_companions_store(nullptr); };
    companions_tick(); CHECK(messages.size() == 1);
    // Explicit binding API must resolve the requested entity after callbacks, not retain a pointer.
    setup(memory, messages_bus);
    on_arrival = []() { fixture::entities[4].exists = false; };
    CHECK(!set_companion(8196, true, ""));
    store = nullptr; bus = nullptr; available = false;
}
}
int main() { blse::run_tests(); std::printf("companion arrivals: %d checks, %d failed\n", blse::checks, blse::failures); return blse::failures ? 1 : 0; }
