// Offline tests of the particle effect records (fx.h) and the screen overlay list (fx_screen.h), with a
// fake game backend. Built and run by build.cmd.
#include "fx.h"
#include "fx_screen.h"
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>
using namespace blse;

namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

struct Fake : FxBackend {
    bool ready = true;
    bool screen_off = false;           // unavailable(screen)
    int client_cap = max_fx_client;    // 512 expanded, 64 fallback
    FxMake next = FxMake::made;        // what make() answers
    int retries_before_made = 0;
    std::set<std::string> definitions = {"fire", "d_bloodbuff_view_emitter", "burst"};
    bool table_full = false;
    std::set<std::string> alive_ids;   // emitters/entities the game still has
    std::set<std::string> dead_ids;    // entity places whose entity died
    std::vector<std::string> calls;
    std::uint32_t next_handle = 100;
    int leftovers = 0;
    const char* unavailable(FxPlaceKind kind) override { return kind == FxPlaceKind::screen && screen_off ? "off" : nullptr; }
    bool level_ready() override { return ready; }
    FxResult check_definition(const char* d) override {
        if (!definitions.count(d)) return FxResult::no_definition;
        return table_full ? FxResult::table_full : FxResult::ok;
    }
    FxMake make(FxRecord& r) override {
        calls.push_back("make " + r.id);
        if (retries_before_made > 0) { --retries_before_made; return FxMake::retry; }
        if (next == FxMake::failed) { r.error = FxResult::no_bone; r.last_error = "no bone"; return FxMake::failed; }
        if (next == FxMake::retry) return FxMake::retry;
        alive_ids.insert(r.id);
        if (r.place.kind == FxPlaceKind::screen) r.server_handle = next_handle++;
        return FxMake::made;
    }
    bool alive(const FxRecord& r) override { return alive_ids.count(r.id) != 0; }
    bool entity_dead(const FxRecord& r) override { return dead_ids.count(r.id) != 0; }
    void stop(FxRecord& r, bool now) override { calls.push_back(std::string(now ? "kill " : "fade ") + r.id); alive_ids.erase(r.id); }
    bool move(FxRecord& r) override { calls.push_back("move " + r.id); return true; }
    void follow(FxRecord& r) override { calls.push_back("follow " + r.id); }
    bool apply_options(FxRecord& r) override { calls.push_back("options " + r.id); return true; }
    void remove_entity(std::uint32_t h) override { calls.push_back("remove " + std::to_string(h)); }
    int clear_leftovers() override { calls.push_back("leftovers"); const int n = leftovers; leftovers = 0; return n; }
    void switch_screen(FxRecord& r, bool on) override { calls.push_back(std::string(on ? "on " : "off ") + r.id); }
    int max_client_effects() const override { return client_cap; }
    bool called(const std::string& c) const { for (const auto& x : calls) if (x == c) return true; return false; }
    int count(const std::string& c) const { int n = 0; for (const auto& x : calls) if (x == c) ++n; return n; }
};

FxPlace world(float x = 0, float y = 0, float z = 0) { FxPlace p; p.kind = FxPlaceKind::world; p.position[0] = x; p.position[1] = y; p.position[2] = z; return p; }
FxPlace entity(std::uint32_t e, FxAttach a, const char* name = "") { FxPlace p; p.kind = FxPlaceKind::entity; p.entity = e; p.attach = a; p.name = name; return p; }
FxPlace screen(FxScreen s = FxScreen::center) { FxPlace p; p.kind = FxPlaceKind::screen; p.screen = s; return p; }

void names() {
    CHECK(valid_fx_id("a"));
    CHECK(valid_fx_id("my effect 1"));
    CHECK(!valid_fx_id(""));
    CHECK(!valid_fx_id(nullptr));
    CHECK(!valid_fx_id("bad\"quote"));
    CHECK(!valid_fx_id(std::string(64, 'x').c_str()));
    CHECK(valid_fx_id(std::string(63, 'x').c_str()));
    CHECK(valid_fx_definition("d_bloodbuff_view_emitter"));
    CHECK(valid_fx_definition("fire-1.v2"));
    CHECK(!valid_fx_definition(" fire")); // the engine's PrecacheParticle stops the game for names starting with a control or space
    CHECK(!valid_fx_definition(".hidden"));
    CHECK(!valid_fx_definition("a/../b"));
    CHECK(!valid_fx_definition("a b"));
    FxAttach a;
    CHECK(fx_attach_from_name("Bone", a) && a == FxAttach::bone && fx_game_attach_type(a) == 2);
    CHECK(fx_attach_from_name("attachment", a) && fx_game_attach_type(a) == 6);
    CHECK(fx_attach_from_name("tree_colors", a) && fx_game_attach_type(a) == 3);
    CHECK(!fx_attach_from_name("head", a));
    FxScreen s;
    CHECK(fx_screen_from_name("center", s) && fx_game_screen_type(s) == 14);
    CHECK(fx_screen_from_name("border", s) && fx_game_screen_type(s) == 5);
    CHECK(fx_screen_from_name("bottom", s) && fx_game_screen_type(s) == 7);
    CHECK(fx_screen_from_name("random", s) && fx_game_screen_type(s) == 16);
    CHECK(!fx_screen_from_name("top", s));
    CHECK(valid_fx_place(world(1, 2, 3)));
    FxPlace far = world(1e6f);
    CHECK(!valid_fx_place(far));
    CHECK(!valid_fx_place(entity(5, FxAttach::bone)));          // a bone needs its name
    CHECK(valid_fx_place(entity(5, FxAttach::bone, "Bip01 Head")));
    CHECK(valid_fx_place(entity(5, FxAttach::tree)));
    CHECK(!valid_fx_place(entity(0, FxAttach::origin)));
    FxOptions o;
    CHECK(valid_fx_options(o));
    o.alpha = 2; CHECK(!valid_fx_options(o)); o.alpha = 1;
    o.size = 5; CHECK(!valid_fx_options(o)); o.size = 1;
    o.life = -1; CHECK(!valid_fx_options(o)); o.life = 0;
    o.rgb = 0x1000000; CHECK(!valid_fx_options(o));
}

void start_stop() {
    Fake b;
    FxManager m(b);
    const Owner a = 7, c = 8;
    CHECK(m.start(a, "f", "fire", world(), FxOptions()) == FxResult::ok);
    CHECK(m.size() == 1);
    CHECK(m.start(a, "f", "nope", world(), FxOptions()) == FxResult::no_definition);
    CHECK(m.size() == 1); // refused before the old one is touched
    b.table_full = true;
    CHECK(m.start(a, "g", "fire", world(), FxOptions()) == FxResult::table_full);
    b.table_full = false;
    // Same id: replaces (the old one is removed at once).
    CHECK(m.start(a, "f", "burst", world(), FxOptions()) == FxResult::ok);
    CHECK(b.called("kill f"));
    CHECK(m.size() == 1);
    // Ids are per owner.
    CHECK(m.start(c, "f", "fire", world(), FxOptions()) == FxResult::ok);
    CHECK(m.size() == 2);
    CHECK(m.list(a).size() == 1 && m.list(c).size() == 1);
    CHECK(m.stop(a, "f", false));
    CHECK(b.called("fade f"));
    CHECK(!m.stop(a, "f", false));
    CHECK(m.list(c).size() == 1);
    m.remove_owner(c);
    CHECK(m.size() == 0);
    // No level: world and entity effects are refused, screen effects wait.
    b.ready = false;
    CHECK(m.start(a, "w", "fire", world(), FxOptions()) == FxResult::no_level);
    CHECK(m.start(a, "s", "d_bloodbuff_view_emitter", screen(), FxOptions()) == FxResult::ok);
    FxStateInfo info;
    CHECK(m.state(a, "s", info) && info.pending && !info.made);
    b.ready = true;
    m.tick(0.016f);
    CHECK(b.called("leftovers"));
    CHECK(m.state(a, "s", info) && info.made);
    // Unavailable kinds.
    b.screen_off = true;
    CHECK(m.start(a, "s2", "fire", screen(), FxOptions()) == FxResult::unavailable);
    b.screen_off = false;
    // Invalid arguments.
    CHECK(m.start(a, "", "fire", world(), FxOptions()) == FxResult::invalid);
    CHECK(m.start(a, "x", "fire", entity(3, FxAttach::attachment), FxOptions()) == FxResult::invalid);
    // A failed make is not recorded, with the backend's reason.
    b.next = FxMake::failed;
    CHECK(m.start(a, "e", "fire", entity(3, FxAttach::bone, "nobone"), FxOptions()) == FxResult::no_bone);
    CHECK(!m.state(a, "e", info));
    b.next = FxMake::made;
}

void limits() {
    Fake b;
    FxManager m(b);
    CHECK(max_fx_client == 512);
    CHECK(expanded_fx_pool_size == vanilla_fx_pool_size + extra_fx_pool_size);
    char id[16];
    for (int i = 0; i < max_fx_client; ++i) {
        std::snprintf(id, sizeof(id), "w%d", i);
        CHECK(m.start(1, id, "fire", world(), FxOptions()) == FxResult::ok);
    }
    CHECK(m.start(2, "more", "fire", world(), FxOptions()) == FxResult::full);
    CHECK(m.start(1, "w0", "fire", world(1, 1, 1), FxOptions()) == FxResult::ok); // replacing is not "more"
    // Tick with all 512 active effects (verifies >128 effects survive tick cleanly).
    m.tick(0.016f);
    CHECK(m.count(FxPlaceKind::world) == static_cast<std::size_t>(max_fx_client));
    for (int i = 0; i < max_fx_screen; ++i) {
        std::snprintf(id, sizeof(id), "s%d", i);
        CHECK(m.start(1, id, "fire", screen(), FxOptions()) == FxResult::ok);
    }
    CHECK(m.start(3, "s", "fire", screen(), FxOptions()) == FxResult::full);
    CHECK(m.count(FxPlaceKind::world) == static_cast<std::size_t>(max_fx_client));
    CHECK(m.count(FxPlaceKind::screen) == static_cast<std::size_t>(max_fx_screen));
    // Fallback mode (pool expansion unavailable): caps cleanly at vanilla_max_fx_client (64).
    Fake fb;
    fb.client_cap = vanilla_max_fx_client;
    FxManager fm(fb);
    for (int i = 0; i < vanilla_max_fx_client; ++i) {
        std::snprintf(id, sizeof(id), "f%d", i);
        CHECK(fm.start(1, id, "fire", world(), FxOptions()) == FxResult::ok);
    }
    CHECK(fm.start(2, "over", "fire", world(), FxOptions()) == FxResult::full);
}

void expanded_client_pool() {
    struct FakeEmitter { std::uint32_t engine_handle = 1; bool freed = false; };
    void* vanilla[vanilla_fx_pool_size] = {};
    std::vector<FakeEmitter> emitters(static_cast<std::size_t>(expanded_fx_pool_size + 4));

    ClientParticlePool pool;
    CHECK(!pool.attached() && !pool.expanded() && pool.capacity() == vanilla_fx_pool_size);

    // Fallback attach (expanded = false): 128 capacity, 8 headroom, 64 BLSE cap.
    pool.attach(vanilla, false);
    CHECK(pool.attached() && !pool.expanded() && pool.capacity() == 128 && pool.headroom() == 8 && pool.max_blse_effects() == 64);
    for (int i = 0; i < vanilla_fx_pool_size; ++i) {
        const int slot = pool.find_free_slot();
        CHECK(slot == i);
        CHECK(pool.store_slot(slot, &emitters[static_cast<std::size_t>(i)]));
    }
    CHECK(pool.find_free_slot() == -1);
    CHECK(pool.used_count() == vanilla_fx_pool_size);

    // Expanded attach while vanilla already has 128 live emitters: extra 512 slots seamlessly absorb 128..639.
    pool.attach(vanilla, true);
    CHECK(pool.attached() && pool.expanded() && pool.capacity() == expanded_fx_pool_size);
    CHECK(pool.headroom() == 16 && pool.max_blse_effects() == max_fx_client);
    CHECK(pool.used_count() == vanilla_fx_pool_size);
    for (int i = vanilla_fx_pool_size; i < expanded_fx_pool_size; ++i) {
        const int slot = pool.find_free_slot();
        CHECK(slot == i);
        CHECK(pool.store_slot(slot, &emitters[static_cast<std::size_t>(i)]));
        CHECK(pool.last_allocated_slot() == slot);
        CHECK(pool.slot_of(&emitters[static_cast<std::size_t>(i)]) == slot);
        CHECK(pool.contains(&emitters[static_cast<std::size_t>(i)], slot));
    }
    CHECK(pool.find_free_slot() == -1);
    CHECK(pool.used_count() == expanded_fx_pool_size);
    CHECK(pool.extra_used() == extra_fx_pool_size);

    // Mark half of extra emitters as finished (engine_handle == 0) and sweep them.
    int marked = 0;
    for (int i = vanilla_fx_pool_size; i < expanded_fx_pool_size; i += 2) {
        emitters[static_cast<std::size_t>(i)].engine_handle = 0;
        ++marked;
    }
    const int swept = pool.sweep_extra(
        [](void* obj) { return static_cast<FakeEmitter*>(obj)->engine_handle == 0; },
        [](void*& slot_ref) {
            auto* e = static_cast<FakeEmitter*>(slot_ref);
            e->freed = true;
            slot_ref = nullptr;
        });
    CHECK(swept == marked);
    CHECK(pool.extra_used() == extra_fx_pool_size - marked);
    CHECK(pool.used_count() == expanded_fx_pool_size - marked);
    CHECK(!pool.contains(&emitters[vanilla_fx_pool_size], vanilla_fx_pool_size));
    CHECK(emitters[vanilla_fx_pool_size].freed);
    CHECK(pool.contains(&emitters[vanilla_fx_pool_size + 1], vanilla_fx_pool_size + 1));
    CHECK(!emitters[vanilla_fx_pool_size + 1].freed);

    // Reallocate into swept slots (verifies circular hint reuse and full reuse).
    for (int k = 0; k < marked; ++k) {
        const int slot = pool.find_free_slot();
        CHECK(slot >= vanilla_fx_pool_size && slot < expanded_fx_pool_size);
        CHECK(pool.store_slot(slot, &emitters[static_cast<std::size_t>(expanded_fx_pool_size)]));
    }
    CHECK(pool.find_free_slot() == -1 && pool.extra_used() == extra_fx_pool_size);

    // Level shutdown: vanilla clears its 128 slots and BLSE resets extra slots cleanly.
    std::memset(vanilla, 0, sizeof(vanilla));
    pool.reset_extra();
    CHECK(pool.used_count() == 0 && pool.extra_used() == 0);
    CHECK(pool.find_free_slot() == 0);

    // Engine restart: detach clears all pool state cleanly, then re-attach works for a fresh client.dll.
    void* vanilla2[vanilla_fx_pool_size] = {};
    pool.detach();
    CHECK(!pool.attached() && !pool.expanded() && pool.find_free_slot() == -1);
    pool.attach(vanilla2, true);
    CHECK(pool.attached() && pool.expanded() && pool.used_count() == 0);
    for (int i = 0; i < 200; ++i) {
        const int slot = pool.find_free_slot();
        CHECK(slot == i);
        CHECK(pool.store_slot(slot, &emitters[static_cast<std::size_t>(i)]));
    }
    CHECK(pool.used_count() == 200 && pool.extra_used() == 200 - vanilla_fx_pool_size);
    CHECK(pool.contains(&emitters[199], 199));
}

void pending_and_life() {
    Fake b;
    FxManager m(b);
    // Made after two frames (a new precache reaching the client).
    b.retries_before_made = 2;
    CHECK(m.start(1, "p", "fire", world(), FxOptions()) == FxResult::ok);
    FxStateInfo info;
    CHECK(m.state(1, "p", info) && info.pending);
    m.tick(0.1f);
    CHECK(m.state(1, "p", info) && info.pending);
    m.tick(0.1f);
    CHECK(m.state(1, "p", info) && info.made);
    // Never made: dropped after 2 seconds.
    b.next = FxMake::retry;
    CHECK(m.start(1, "q", "fire", world(), FxOptions()) == FxResult::ok);
    for (int i = 0; i < 25; ++i) m.tick(0.1f);
    CHECK(!m.state(1, "q", info));
    b.next = FxMake::made;
    // Life: stops (fade) by itself.
    FxOptions o;
    o.life = 0.5f;
    CHECK(m.start(1, "l", "fire", world(), o) == FxResult::ok);
    m.tick(0.3f);
    CHECK(m.state(1, "l", info));
    m.tick(0.3f);
    CHECK(!m.state(1, "l", info));
    CHECK(b.called("fade l"));
    // The game freed it (one-shot finished, entity gone): the record ends.
    CHECK(m.start(1, "o", "burst", world(), FxOptions()) == FxResult::ok);
    b.alive_ids.erase("o");
    m.tick(0.016f);
    CHECK(!m.state(1, "o", info));
    // Origin effects follow their entity every frame.
    CHECK(m.start(1, "org", "fire", entity(5, FxAttach::origin), FxOptions()) == FxResult::ok);
    m.tick(0.016f);
    CHECK(b.called("follow org"));
    // A long pause does not count against lives.
    o.life = 1;
    CHECK(m.start(1, "l2", "fire", world(), o) == FxResult::ok);
    m.tick(30.0f);
    CHECK(m.state(1, "l2", info));
    // until_death: a dead entity's effect stops (fades); without it the effect stays on the body.
    FxOptions d;
    d.until_death = true;
    CHECK(m.start(1, "aura", "fire", entity(7, FxAttach::tree), d) == FxResult::ok);
    CHECK(m.start(1, "body", "fire", entity(7, FxAttach::tree), FxOptions()) == FxResult::ok);
    m.tick(0.016f);
    CHECK(m.state(1, "aura", info) && m.state(1, "body", info));
    b.dead_ids.insert("aura");
    b.dead_ids.insert("body");
    m.tick(0.016f);
    CHECK(!m.state(1, "aura", info) && b.called("fade aura"));
    CHECK(m.state(1, "body", info) && !b.called("fade body"));
    // ...and only for entity places: a world effect with the option is not affected.
    CHECK(m.start(1, "wd", "fire", world(), d) == FxResult::ok);
    b.dead_ids.insert("wd");
    m.tick(0.016f);
    CHECK(m.state(1, "wd", info));
    // a death, not a state. An entity "dead" from the start (a prop with health 0, a corpse)
    // keeps the effect; one seen alive first and then dead stops it.
    b.dead_ids.insert("prop");
    CHECK(m.start(1, "prop", "fire", entity(8, FxAttach::origin), d) == FxResult::ok);
    m.tick(0.016f);
    m.tick(0.016f);
    CHECK(m.state(1, "prop", info) && !b.called("fade prop"));
    CHECK(m.start(1, "npc", "fire", entity(9, FxAttach::tree), d) == FxResult::ok);
    m.tick(0.016f); // seen alive
    b.dead_ids.insert("npc");
    m.tick(0.016f);
    CHECK(!m.state(1, "npc", info) && b.called("fade npc"));
}

void screen_effects_across_levels() {
    Fake b;
    FxManager m(b);
    CHECK(m.start(1, "s", "d_bloodbuff_view_emitter", screen(FxScreen::border), FxOptions()) == FxResult::ok);
    CHECK(m.start(1, "w", "fire", world(), FxOptions()) == FxResult::ok);
    CHECK(m.start(1, "e", "fire", entity(9, FxAttach::bone, "Bip01 Head"), FxOptions()) == FxResult::ok);
    m.tick(0.016f); // the first level start removes leftovers
    b.calls.clear();
    // Stopping a screen effect with a fade: its entity is removed 2 seconds later.
    CHECK(m.start(1, "s2", "fire", screen(), FxOptions()) == FxResult::ok);
    CHECK(m.stop(1, "s2", false));
    CHECK(m.dying() == 1);
    m.tick(1.0f);
    CHECK(m.dying() == 1);
    m.tick(0.6f);
    m.tick(0.6f);
    CHECK(m.dying() == 0);
    CHECK(b.count("remove 101") == 1);
    // A load or level change: world and entity effects end, the screen effect waits.
    m.level_ended();
    CHECK(m.list(1).size() == 1);
    FxStateInfo info;
    CHECK(m.state(1, "s", info) && !info.made);
    CHECK(m.level_start_pending());
    // During the load nothing is made.
    b.ready = false;
    b.calls.clear();
    m.tick(0.016f);
    CHECK(b.calls.empty());
    // First frame of the new level: leftovers (named entities from a save) go first, then it is made again.
    b.ready = true;
    b.leftovers = 2;
    m.tick(0.016f);
    CHECK(b.calls.size() >= 2 && b.calls[0] == "leftovers" && b.calls[1] == "make s");
    CHECK(m.state(1, "s", info) && info.made);
    // an effect started before the level's first tick (an after_load handler): the leftovers
    // are removed first, once, so the sweep never removes the entity made now.
    m.level_ended();
    b.calls.clear();
    CHECK(m.start(1, "early", "fire", screen(), FxOptions()) == FxResult::ok);
    CHECK(b.calls.size() >= 2 && b.calls[0] == "leftovers" && b.calls[1] == "make early");
    CHECK(!m.level_start_pending());
    m.tick(0.016f);
    CHECK(b.count("leftovers") == 1 && b.called("make s"));
    CHECK(m.state(1, "early", info) && info.made && m.state(1, "s", info) && info.made);
    CHECK(m.stop(1, "early", true));
    // Entity numbers never cross a load: a fading entity from the old level is not removed later.
    CHECK(m.start(1, "s3", "fire", screen(), FxOptions()) == FxResult::ok);
    CHECK(m.stop(1, "s3", false));
    m.level_ended();
    CHECK(m.dying() == 0);
    // Saves: switched off before, on after.
    m.tick(0.016f);
    b.calls.clear();
    m.before_save();
    CHECK(b.called("off s"));
    m.after_save();
    CHECK(b.called("on s"));
    // A screen entity removed by something else is made again.
    b.alive_ids.erase("s");
    m.tick(0.016f);
    m.tick(0.016f);
    CHECK(m.state(1, "s", info) && info.made);
    // Gives up after 3 failed tries in a level (logged), tries again at the next level.
    b.alive_ids.erase("s");
    b.next = FxMake::failed;
    b.calls.clear();
    for (int i = 0; i < 6; ++i) m.tick(0.016f);
    CHECK(b.count("make s") == 3);
    b.next = FxMake::made;
    m.level_ended();
    m.tick(0.016f);
    CHECK(m.state(1, "s", info) && info.made);
}

void restart_and_options() {
    Fake b;
    FxManager m(b);
    const Owner python = ~static_cast<Owner>(0), plugin = 5;
    CHECK(m.start(python, "s", "fire", screen(), FxOptions()) == FxResult::ok);
    CHECK(m.start(plugin, "s", "fire", screen(), FxOptions()) == FxResult::ok);
    CHECK(m.start(plugin, "w", "fire", world(), FxOptions()) == FxResult::ok);
    m.engine_restart(python);
    CHECK(m.list(python).empty());
    CHECK(m.list(plugin).size() == 1);
    // Moving a world effect moves it; another kind starts it again.
    m.tick(0.016f);
    CHECK(m.start(plugin, "w", "fire", world(), FxOptions()) == FxResult::ok);
    b.calls.clear();
    CHECK(m.move(plugin, "w", world(5, 5, 5)) == FxResult::ok);
    CHECK(b.called("move w"));
    CHECK(m.move(plugin, "w", entity(4, FxAttach::tree)) == FxResult::ok);
    CHECK(b.called("kill w") && b.called("make w"));
    CHECK(m.move(plugin, "none", world()) == FxResult::no_effect);
    // Options.
    FxOptions o;
    o.rate = 2;
    o.rate_set = true;
    b.calls.clear();
    CHECK(m.set_options(plugin, "w", o) == FxResult::ok);
    CHECK(b.called("options w"));
    o.rate = 99;
    CHECK(m.set_options(plugin, "w", o) == FxResult::invalid);
    // The third-person flag of a screen effect makes it again.
    FxOptions t;
    t.third_person = true;
    b.calls.clear();
    CHECK(m.set_options(plugin, "s", t) == FxResult::ok);
    CHECK(b.called("kill s") && b.called("make s"));
}

void overlays() {
    CHECK(valid_overlay_material("effects/redvision"));
    CHECK(valid_overlay_material("mymod/overlays/red-edge.v2"));
    CHECK(!valid_overlay_material("/abs"));
    CHECK(!valid_overlay_material("../x"));
    CHECK(!valid_overlay_material("a//b"));
    CHECK(!valid_overlay_material("c:x"));
    CHECK(!valid_overlay_material(""));
    ScreenOverlayList l;
    ScreenOverlay o;
    o.owner = 1; o.id = "a"; o.material = "effects/redvision"; o.order = 5;
    bool changed = false;
    CHECK(l.set(o, &changed) == OverlayResult::ok && changed);
    l.find(1, "a")->handle = reinterpret_cast<void*>(0x1234);
    o.alpha = 0.5f;
    CHECK(l.set(o, &changed) == OverlayResult::ok && !changed);
    CHECK(l.find(1, "a")->handle == reinterpret_cast<void*>(0x1234)); // kept while the material is the same
    CHECK(l.find(1, "a")->alpha == 0.5f);
    o.material = "effects/Obfuscate_overlay";
    CHECK(l.set(o, &changed) == OverlayResult::ok && changed);
    CHECK(l.find(1, "a")->handle == nullptr);
    ScreenOverlay p = o;
    p.owner = 2; p.id = "a"; p.order = -3;
    CHECK(l.set(p) == OverlayResult::ok);
    ScreenOverlay q = o;
    q.owner = 3; q.id = "z"; q.order = 5;
    CHECK(l.set(q) == OverlayResult::ok);
    auto order = l.drawing_order();
    CHECK(order.size() == 3 && order[0]->owner == 2 && order[1]->owner == 1 && order[2]->owner == 3); // by order, then age
    l.find(3, "z")->alpha = 0;
    CHECK(l.drawing_order().size() == 2);
    ScreenOverlay bad = o;
    bad.alpha = 1.5f; CHECK(l.set(bad) == OverlayResult::invalid);
    bad = o; bad.blur = 0.06f; CHECK(l.set(bad) == OverlayResult::invalid);
    bad = o; bad.blur = 0.004f; CHECK(l.set(bad) == OverlayResult::ok);           // Auspex's radius
    bad = o; bad.frame = 3; CHECK(l.set(bad) == OverlayResult::invalid);
    bad = o; bad.frame = frame_delay; CHECK(l.set(bad) == OverlayResult::ok);
    bad = o; bad.order = 101; CHECK(l.set(bad) == OverlayResult::invalid);
    bad = o; bad.expand = -0.1f; CHECK(l.set(bad) == OverlayResult::invalid);
    for (int i = 0; i < max_screen_overlays - 3; ++i) { ScreenOverlay f = o; f.owner = 9; f.id = std::to_string(i); CHECK(l.set(f) == OverlayResult::ok); }
    ScreenOverlay extra = o; extra.owner = 10; extra.id = "x";
    CHECK(l.set(extra) == OverlayResult::full);
    CHECK(l.remove_owner(9).size() == static_cast<std::size_t>(max_screen_overlays - 3));
    ScreenOverlay removed;
    CHECK(l.remove(1, "a", &removed) && removed.material == "effects/Obfuscate_overlay");
    CHECK(!l.remove(1, "a"));
    CHECK(l.ids(2).size() == 1 && l.ids(1).empty());
    // 0.7.2: remove_from_link only removes link-origin overlays.
    ScreenOverlay loc = o; loc.owner = 2; loc.id = "local"; loc.from_link = false;
    ScreenOverlay lnk = o; lnk.owner = 2; lnk.id = "remote"; lnk.from_link = true;
    CHECK(l.set(loc) == OverlayResult::ok && l.set(lnk) == OverlayResult::ok);
    auto dropped = l.remove_from_link();
    CHECK(dropped.size() == 1 && dropped[0].id == "remote");
    CHECK(l.find(2, "local") != nullptr && l.find(2, "remote") == nullptr);
}

void split_link_records() {
    struct ResolvedFake : Fake {
        bool last_resolved = false;
        int last_index = 0;
        int last_point = -1;
        FxMake make(FxRecord& r) override {
            last_resolved = r.resolved;
            last_index = r.client_index;
            last_point = r.point;
            return Fake::make(r);
        }
    } b;
    FxManager m(b);
    // Resolved link record passes resolved index & bone point to backend without server lookup.
    CHECK(m.start_from_link(10, "e1", "fire", entity(7, FxAttach::bone, "Bip01 Head"), FxOptions(), true, 7, 14) == FxResult::ok);
    CHECK(b.last_resolved && b.last_index == 7 && b.last_point == 14);
    CHECK(b.count("make e1") == 1);
    // Identical link start is ignored (no restart, no kill), but refreshes lifetime on an existing link record.
    FxOptions timed; timed.life = 2.0f;
    CHECK(m.start_from_link(10, "e_life", "fire", entity(7, FxAttach::bone, "Bip01 Head"), timed, true, 7, 14) == FxResult::ok);
    m.tick(0.75f); m.tick(0.75f); // 1.5s elapsed (dt > 1.0 is treated as a hitch)
    FxStateInfo life_info;
    CHECK(m.state(10, "e_life", life_info) && life_info.age > 1.4f);
    CHECK(m.start_from_link(10, "e_life", "fire", entity(7, FxAttach::bone, "Bip01 Head"), timed, true, 7, 14) == FxResult::ok);
    CHECK(b.count("make e_life") == 1 && !b.called("kill e_life"));
    CHECK(m.state(10, "e_life", life_info) && life_info.age == 0.0f);
    m.tick(0.75f); m.tick(0.75f); // 1.5s after refresh < 2.0s life: still alive (would have expired at 3.0s without the refresh)
    CHECK(m.state(10, "e_life", life_info));
    m.tick(0.6f); // 2.1s after refresh: now expires
    CHECK(!m.state(10, "e_life", life_info));

    CHECK(m.start_from_link(10, "e1", "fire", entity(7, FxAttach::bone, "Bip01 Head"), FxOptions(), true, 7, 14) == FxResult::ok);
    CHECK(b.count("make e1") == 1 && !b.called("kill e1"));
    // Different options or definition on link start still replaces.
    FxOptions o; o.alpha = 0.5f; o.alpha_set = true;
    CHECK(m.start_from_link(10, "e1", "fire", entity(7, FxAttach::bone, "Bip01 Head"), o, true, 7, 14) == FxResult::ok);
    CHECK(b.count("make e1") == 2 && b.called("kill e1"));
    // Local identical start still replaces (single player / local unchanged).
    CHECK(m.start(20, "loc", "fire", world(1, 2, 3), FxOptions()) == FxResult::ok);
    CHECK(m.start(20, "loc", "fire", world(1, 2, 3), FxOptions()) == FxResult::ok);
    CHECK(b.count("make loc") == 2 && b.called("kill loc"));
    // remove_from_link removes only link records, keeping local ones.
    m.remove_from_link();
    FxStateInfo info;
    CHECK(!m.state(10, "e1", info) && m.state(20, "loc", info));
}
}

int main() {
    names();
    start_stop();
    limits();
    expanded_client_pool();
    pending_and_life();
    screen_effects_across_levels();
    restart_and_options();
    overlays();
    split_link_records();
    if (failures) { std::printf("fx tests: %d failure(s)\n", failures); return 1; }
    std::puts("Effects tests passed");
    return 0;
}
