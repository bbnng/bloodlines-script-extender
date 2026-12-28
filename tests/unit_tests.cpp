// BLSE unit tests: one executable, no game required. Fixture plugin DLLs are expected next to it.
#include "build_profile.h"
#include "player_trait.h"
#include "fake_python.h"
#include "log.h"
#include "message_bus.h"
#include "plugin_manager.h"
#include "python_module.h"
#include "save_store.h"
#include "script_loader.h"
#include "entity_outputs.h"
#include "inline_hook.h"
#include "stats.h"
#include "plugin_guard.h"
#include "crash_report.h"
#include "game_events.h"
#include "dialog.h"
#include "game_entities.h"
#include "inventory.h"
#include "entity_events.h"
#include "hud_text.h"
#include "menus.h"
#include "console_ui.h"
#include "terminal.h"
#include "hud_overlay.h"
#include "hud_d3d9.h"
#include "scene_view.h"
#include "fx.h"
#include "fx_screen.h"
#include "disciplines.h"
#include "dialog_control.h"
#include "dialog_content.h"
#include "input.h"
#include "plugin_info.h"
#include "saveload.h"
#include "patch_registry.h"
#include "gameplay_events.h"
#include "cvars.h"
#include "items.h"
#include "game_files.h"
#include "ini_files.h"
#include "plugin_guard.h"
#include "menu_contents.h"
#include "camera_sound.h"
#include "models.h"
#include "python_strings.h"
#include "npc_ai.h"
#include "animation.h"
#include "anim_events.h"
#include "model_anims.h"
#include "item_classes.h"
#include "outfits.h"
#include "skill_attempts.h"
#include "time_scale.h"
#include "game_hud.h"
#include "weapon_select.h"
#include "dialog_hud.h"
#include "screen_backdrop.h"
#include "world.h"
#include "companions.h"
#include "translations.h"
#include "frame_stats.h"
#include "entity_data.h"
#include "json_files.h"
#include "shared_db.h"
#include "damage.h"
#include "appearance.h"
#include "split_link.h"
#include "split_bridge.h"
#include "chargen.h"
#include "menu_sounds.h"
#include "main_menu_press.h"
#include "draw_callbacks.h"
#include <d3d9.h>
#include <cmath>
#include <limits>
#include <cstdarg>
#include <cstdint>
#include <map>
#include <memory>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <thread>

static int failures = 0, checks = 0;
#define CHECK(cond) do { ++checks; if (!(cond)) { ++failures; std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define SECTION(name) std::printf("[%s]\n", name)

using namespace blse;
using fake::Object;

// ---------------------------------------------------------------- message bus
struct Ctx { MessageBus* bus; Subscription other; int first = 0, second = 0, third = 0; };
static void cb_last(const char*, const void*, std::size_t, void* p) { ++static_cast<Ctx*>(p)->third; }
static void cb_first(const char* topic, const void* payload, std::size_t size, void* p) {
    auto& c = *static_cast<Ctx*>(p); ++c.first;
    if (std::strcmp(topic, "test") || size != 1 || *static_cast<const char*>(payload) != 'x') c.first = -100;
    c.bus->unsubscribe(2, c.other);
    if (c.first == 1) c.bus->subscribe(3, "test", cb_last, &c);
}
static void cb_second(const char*, const void*, std::size_t, void* p) { ++static_cast<Ctx*>(p)->second; }
struct Rec { MessageBus* bus; int calls = 0, blocked = 0; };
static void cb_recurse(const char*, const void*, std::size_t, void* p) {
    auto& r = *static_cast<Rec*>(p); ++r.calls;
    if (!r.bus->publish("recursive", nullptr, 0)) ++r.blocked;
}
static void cb_throw(const char*, const void*, std::size_t, void*) { throw 7; }

static void test_message_bus() {
    SECTION("message bus");
    MessageBus bus; Ctx c; c.bus = &bus;
    CHECK(!bus.subscribe(0, "test", cb_first, &c));
    CHECK(!bus.subscribe(1, "", cb_first, &c));
    CHECK(!bus.subscribe(1, "test", nullptr, &c));
    auto a = bus.subscribe(1, "test", cb_first, &c);
    c.other = bus.subscribe(2, "test", cb_second, &c);
    CHECK(a && c.other && !bus.unsubscribe(3, a));
    CHECK(bus.subscriber_count("test") == 2);
    const char x = 'x';
    // first removes second before it runs and adds a third that must not see this dispatch
    CHECK(bus.publish("test", &x, 1) && c.first == 1 && c.second == 0 && c.third == 0);
    CHECK(bus.publish("test", &x, 1) && c.first == 2 && c.third == 1);
    bus.remove_owner(1); bus.remove_owner(3);
    CHECK(bus.publish("test", &x, 1) && c.first == 2 && c.third == 1);
    CHECK(!bus.publish("test", nullptr, 1) && !bus.publish("", nullptr, 0) && !bus.publish(nullptr, nullptr, 0));
    const std::string max_topic(128, 'x'), too_long(129, 'x');
    CHECK(valid_topic(max_topic.c_str()) && !valid_topic(too_long.c_str()));
    CHECK(reserved_topic("blse.x") && !reserved_topic("blsex") && !reserved_topic("mod.blse."));
    Rec r; r.bus = &bus;
    CHECK(bus.subscribe(4, "recursive", cb_recurse, &r) && bus.publish("recursive", nullptr, 0));
    CHECK(r.calls == static_cast<int>(max_publish_depth) && r.blocked == 1);
    bus.remove_owner(4);
    auto t = bus.subscribe(5, "throw", cb_throw, nullptr);
    bool caught = false;
    try { bus.publish("throw", nullptr, 0); } catch (int) { caught = true; }
    CHECK(caught && bus.unsubscribe(5, t) && bus.publish("throw", nullptr, 0)); // depth restored after throw
    // Overflow past the 16-entry inline snapshot buffer + re-entrant remove_owner/subscribe + caller topic mutation.
    {
        struct ManyCtx { MessageBus* bus; std::vector<int> order; char* topic_buf; int added_calls = 0; };
        ManyCtx mc{&bus, {}, nullptr, 0};
        char mutable_topic[32] = "many.subs";
        mc.topic_buf = mutable_topic;
        for (int i = 0; i < 24; ++i) {
            const Owner owner = static_cast<Owner>(100 + (i == 5 || i == 10 ? 999 : i));
            bus.subscribe(owner, "many.subs", [](const char* top, const void*, std::size_t, void* p) {
                auto* m = static_cast<ManyCtx*>(p);
                const int idx = static_cast<int>(m->order.size());
                if (std::strcmp(top, "many.subs") != 0) m->order.push_back(-1);
                else m->order.push_back(idx);
                if (idx == 0) {
                    std::strcpy(m->topic_buf, "corrupted");
                    m->bus->remove_owner(1099); // removes subscribers 5 and 10 before they run
                    m->bus->subscribe(200, "many.subs", [](const char*, const void*, std::size_t, void* q) {
                        ++static_cast<ManyCtx*>(q)->added_calls;
                    }, m);
                }
            }, &mc);
        }
        CHECK(bus.subscriber_count("many.subs") == 24);
        CHECK(bus.publish(mutable_topic, nullptr, 0));
        // 24 original minus 2 removed (owner 1099) = 22 delivered; newly subscribed owner 200 did not run yet
        CHECK(mc.order.size() == 22 && mc.added_calls == 0);
        for (std::size_t i = 0; i < mc.order.size(); ++i) CHECK(mc.order[i] == static_cast<int>(i));
        CHECK(bus.publish("many.subs", nullptr, 0) && mc.added_calls == 1);
    }
}

// ---------------------------------------------------------------- build profile
static void test_build_profile() {
    SECTION("build profile");
    Sha256 out{};
    CHECK(sha256_bytes("abc", 3, out));
    CHECK(to_hex(out) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    Sha256 known[module_count] = {};
    PeLayout layouts[module_count] = {};
    BuildProfile profiles[] = {{"one", {}, {}}, {"two", {}, {}}};
    for (int m = 0; m < module_count; ++m) { profiles[1].hashes[m][0] = static_cast<std::uint8_t>(m + 1); known[m][0] = static_cast<std::uint8_t>(m + 1); }
    profiles[0].hashes[0][0] = 9;
    CHECK(identify_build(known, layouts, profiles, 2).profile == &profiles[1]);
    known[module_exe][31] = 7; // another launcher (Steam's Vampire.exe): the same build
    BuildMatch exact = identify_build(known, layouts, profiles, 2);
    CHECK(exact.profile == &profiles[1] && !exact.edited[module_vampire] && !exact.edited[module_exe]);
    known[module_vampire][31] = 1;
    CHECK(identify_build(known, layouts, profiles, 2).profile == nullptr); // a different file, no layout known
    CHECK(identify_build(known, layouts).profile == nullptr);

    // A DLL edited in place (0.6.3; the Unofficial Patch 12.0 changed 10 bytes of vampire.dll): the
    // same link time and sections, so the same build.
    unsigned char pe[0x200] = {};
    pe[0] = 'M'; pe[1] = 'Z'; pe[0x3c] = 0x80;
    std::memcpy(pe + 0x80, "PE\0\0", 4);
    pe[0x84] = 0x4c; pe[0x85] = 0x01;                                        // i386
    pe[0x86] = 2;                                                            // two sections
    pe[0x88] = 0xae; pe[0x89] = 0xaf; pe[0x8a] = 0xaf; pe[0x8b] = 0x41;      // link time 0x41afafae
    pe[0x94] = 0xe0;                                                         // optional header size
    pe[0x98] = 0x0b; pe[0x99] = 0x01;                                        // PE32
    unsigned char* sec = pe + 0x98 + 0xe0;
    std::memcpy(sec, ".text", 5);
    sec[9] = 0x10; sec[13] = 0x10; sec[17] = 0x10; sec[21] = 0x10;           // size, address, raw size, raw offset 0x1000
    std::memcpy(sec + 40, ".data", 5);
    sec[49] = 0x20; sec[53] = 0x20; sec[57] = 0x08; sec[61] = 0x20;
    PeLayout read;
    CHECK(read_pe_layout(pe, sizeof(pe), read) && read.timestamp == 0x41afafae && read.count == 2 &&
          read.sections[0].address == 0x1000 && read.sections[1].raw_size == 0x800 && !std::strcmp(read.sections[1].name, ".data"));
    PeLayout bad;
    CHECK(!read_pe_layout(pe, 0x100, bad) && bad.timestamp == 0 && !read_pe_layout(nullptr, 0, bad));
    CHECK(!read_pe_layout(pe, 0x98 + 0xe0 + 40, bad));                       // the second section cut off
    CHECK(read_pe_layout(pe, 0x98 + 0xe0 + 80, bad) && bad.count == 2);      // exactly enough
    {
        struct Patch { std::size_t at; unsigned char value; const char* what; };
        const Patch broken[] = {{0x84, 0x64, "machine x64"}, {0x98, 0x0b, "PE32+ (0x20b)"},
                                {0x86, 0, "no sections"}, {0x86, 9, "more sections than kept"}, {0x3c, 0xf0, "e_lfanew not at a PE header"},
                                {0x95, 0x01, "optional header past the data"}, {0x80, 'X', "no PE signature"}, {0x00, 'X', "no MZ"}};
        for (const auto& b : broken) {
            unsigned char copy[sizeof(pe)];
            std::memcpy(copy, pe, sizeof(pe));
            copy[b.at] = b.value;
            if (!std::strcmp(b.what, "machine x64")) { copy[0x84] = 0x64; copy[0x85] = 0x86; }
            if (!std::strcmp(b.what, "PE32+ (0x20b)")) copy[0x99] = 0x02;
            if (read_pe_layout(copy, sizeof(copy), bad)) { std::printf("  read_pe_layout accepted: %s\n", b.what); CHECK(false); }
        }
        unsigned char copy[sizeof(pe)];
        std::memcpy(copy, pe, sizeof(pe));
        copy[0x3c] = 0xff; copy[0x3d] = 0xff; copy[0x3e] = 0xff; copy[0x3f] = 0xff; // e_lfanew 0xffffffff
        CHECK(!read_pe_layout(copy, sizeof(copy), bad));
        std::memcpy(copy, pe, sizeof(pe));
        copy[0x88] = copy[0x89] = copy[0x8a] = copy[0x8b] = 0;               // no link time
        CHECK(!read_pe_layout(copy, sizeof(copy), bad));
    }
    profiles[1].layouts[module_vampire] = read;
    layouts[module_vampire] = read;
    BuildMatch edited = identify_build(known, layouts, profiles, 2);
    CHECK(edited.profile == &profiles[1] && edited.edited[module_vampire] && !edited.edited[module_engine]);
    CHECK(same_build_layout(read, read));
    PeLayout grown = read;
    grown.sections[0].size += 0x40;                                          // a section grown
    PeLayout added = read;
    added.sections[added.count++] = added.sections[1];                       // a section added (as copy protection does)
    CHECK(!same_build_layout(read, grown) && !same_build_layout(read, added) && !same_build_layout(added, read));
    PeLayout moved = read;
    moved.sections[1].raw_offset += 0x200;
    CHECK(!same_build_layout(read, moved));
    PeLayout relinked = read;
    relinked.timestamp += 1;
    CHECK(!same_build_layout(read, relinked) && !same_build_layout(PeLayout(), PeLayout()));
    layouts[module_vampire] = relinked;
    CHECK(identify_build(known, layouts, profiles, 2).profile == nullptr);
    // An exact match wins over a match by layout.
    layouts[module_vampire] = read;
    profiles[0] = profiles[1];
    profiles[0].id = "one";
    profiles[1].hashes[module_vampire] = known[module_vampire];
    BuildMatch prefer = identify_build(known, layouts, profiles, 2);
    CHECK(prefer.profile == &profiles[1] && !prefer.edited[module_vampire]);
    // Two DLLs edited at once: both flagged, the exact one not.
    profiles[1].hashes[module_vampire][0] ^= 0xff;
    profiles[1].hashes[module_engine][0] ^= 0xff;
    profiles[1].layouts[module_engine] = read;
    layouts[module_engine] = read;
    BuildMatch both = identify_build(known, layouts, profiles + 1, 1);
    CHECK(both.profile && both.edited[module_engine] && both.edited[module_vampire] && !both.edited[module_python] && !both.edited[module_exe]);

    // Blocks: which changed, whether the edit is small, and where (0.6.3).
    {
        const std::uint32_t analyzed_hashes[] = {1, 2, 3, 4};
        const BlockTable table = {analyzed_hashes, 4};
        CHECK(changed_blocks(table, {1, 2, 3, 4}).empty());
        CHECK((changed_blocks(table, {1, 9, 3, 4}) == std::vector<std::size_t>{1}));
        CHECK((changed_blocks(table, {1, 2}) == std::vector<std::size_t>{2, 3}));          // shorter file
        CHECK((changed_blocks(table, {1, 2, 3, 4, 5}) == std::vector<std::size_t>{4}));    // longer file
        CHECK(small_edit(0, 1920) && small_edit(192, 1920) && !small_edit(193, 1920) && !small_edit(0, 0) && !small_edit(1, 5));
        PeLayout l;
        l.timestamp = 1;
        l.count = 2;
        l.sections[0] = {{'.', 't', 'e', 'x', 't'}, 0x1000, 0x3000, 0x1000, 0x3000};
        l.sections[1] = {{'.', 'd', 'a', 't', 'a'}, 0x9000, 0x1000, 0x4000, 0x1000};
        CHECK(describe_blocks(l, {0, 1, 2, 4, 6}, 10) == "file 0x0-0xfff, .text 0x1000-0x2fff, .data 0x9000-0x9fff, file 0x6000-0x6fff");
        CHECK(describe_blocks(l, {1, 3}, 10) == ".text 0x1000-0x1fff, .text 0x3000-0x3fff");
        CHECK(describe_blocks(l, {0, 1, 4}, 2) == "file 0x0-0xfff, .text 0x1000-0x1fff, ..." && describe_blocks(l, {}, 4).empty());
    }

    // Reading files: the head while hashing, and the blocks.
    {
        wchar_t dir[MAX_PATH];
        const DWORD n = GetTempPathW(MAX_PATH, dir);
        const std::wstring path = std::wstring(dir, n) + L"blse-unit-build-profile.bin";
        std::vector<std::uint8_t> data(build_block_size * 2 + 100);
        for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<std::uint8_t>(i * 7 + 3);
        HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        DWORD wrote = 0;
        CHECK(f != INVALID_HANDLE_VALUE && WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &wrote, nullptr) && wrote == data.size());
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        Sha256 whole{}, expected{};
        std::vector<std::uint8_t> head;
        CHECK(sha256_file(path, whole, &head, 16) && sha256_bytes(data.data(), data.size(), expected) && whole == expected);
        CHECK(head.size() == 16 && std::equal(head.begin(), head.end(), data.begin()));
        CHECK(sha256_file(path, whole, &head, 1 << 20) && head == data);                  // shorter than asked: all of it
        CHECK(sha256_file(path, whole) && whole == expected);
        std::vector<std::uint32_t> blocks;
        CHECK(block_hashes_file(path, blocks) && blocks.size() == 3);
        bool same = blocks.size() == 3;
        for (std::size_t i = 0; same && i < 3; ++i) {
            Sha256 b{};
            const std::size_t at = i * build_block_size, size = (std::min)(build_block_size, data.size() - at);
            same = sha256_bytes(data.data() + at, size, b) &&
                   blocks[i] == (static_cast<std::uint32_t>(b[0] | b[1] << 8 | b[2] << 16) | static_cast<std::uint32_t>(b[3]) << 24);
        }
        CHECK(same);
        DeleteFileW(path.c_str());
        CHECK(!block_hashes_file(path, blocks) && blocks.empty());
    }

    // The built-in profile against the analyzed DLLs, where a copy of them is at hand (a game
    // folder named test-game in the checkout; skipped elsewhere).
    {
        const wchar_t* files[module_count] = {nullptr, L"test-game\\Bin\\engine.dll", L"test-game\\Bin\\vampire_python21.dll",
                                              L"test-game\\Vampire\\dlls\\vampire.dll"};
        Sha256 real[module_count] = {};
        PeLayout real_layouts[module_count] = {};
        std::vector<std::uint32_t> real_blocks[module_count];
        bool present = true;
        for (int m = module_engine; m < module_count && present; ++m) {
            std::vector<std::uint8_t> head;
            present = sha256_file(files[m], real[m], &head, 4096) && read_pe_layout(head.data(), head.size(), real_layouts[m]) &&
                      block_hashes_file(files[m], real_blocks[m]);
        }
        if (!present) {
            std::printf("  (the analyzed DLLs are not in test-game: built-in profile not compared with them)\n");
        } else {
            const BuildMatch m = identify_build(real, real_layouts);
            CHECK(m.profile && !std::strcmp(m.profile->id, "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd") && !m.edited[module_vampire]);
            for (int i = module_engine; m.profile && i < module_count; ++i) {
                CHECK(same_build_layout(m.profile->layouts[i], real_layouts[i]));
                CHECK(changed_blocks(m.profile->blocks[i], real_blocks[i]).empty());
            }
            // The same files with a byte changed: recognized by layout, and the block found.
            Sha256 other[module_count];
            std::copy(real, real + module_count, other);
            other[module_vampire][0] ^= 1;
            const BuildMatch e = identify_build(other, real_layouts);
            CHECK(e.profile && e.edited[module_vampire] && !e.edited[module_engine]);
            std::vector<std::uint32_t> edited_blocks = real_blocks[module_vampire];
            edited_blocks[0x1f4] ^= 1; // the block with 0x1f463c
            if (e.profile) CHECK(describe_blocks(real_layouts[module_vampire], changed_blocks(e.profile->blocks[module_vampire], edited_blocks), 4) ==
                                 ".text 0x1f4000-0x1f4fff");
            // Unofficial Patch 12.0's vampire.dll is known by its hash.
            const char up12[] = "996e024577290cf0c91d74fcccd144089f1db2a1f8ef207844d1fa078939c3c8";
            for (std::size_t i = 0; i < 32; ++i) {
                auto nibble = [](char c) { return static_cast<std::uint8_t>(c <= '9' ? c - '0' : c - 'a' + 10); };
                other[module_vampire][i] = static_cast<std::uint8_t>(nibble(up12[2 * i]) << 4 | nibble(up12[2 * i + 1]));
            }
            const BuildMatch k = identify_build(other, real_layouts);
            CHECK(k.profile && !k.edited[module_vampire]);
        }
    }

    CHECK(!sha256_file(L"C:\\this-file-should-not-exist-blse.bin", out));
    std::vector<std::uint8_t> head;
    CHECK(!sha256_file(L"C:\\this-file-should-not-exist-blse.bin", out, &head, 16) && head.empty());
}

// ---------------------------------------------------------------- python module
static std::vector<std::string> logged;
static void capture(const char* m) { logged.push_back(m); }
static bool logged_contains(const char* s) { for (auto& l : logged) if (l.find(s) != std::string::npos) return true; return false; }
static long as_int(Object* o) { return o && fake::as(o)->kind == fake::k_int ? fake::as(o)->i : -999; }

struct NativeSeen { int count = 0; std::string topic, data; };
static void native_listener(const char* topic, const void* payload, std::size_t size, void* user) {
    auto* s = static_cast<NativeSeen*>(user); ++s->count; s->topic = topic; s->data.assign(static_cast<const char*>(payload), size);
}

static void test_python_module() {
    SECTION("python module");
    fake::reset(); logged.clear();
    const int live_before = fake::live;
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"0.2.0", nullptr}, capture);
        CHECK(mod.install());
        CHECK(fake::methods != nullptr);
        CHECK(!mod.install() && logged_contains("already exists")); // never replaces an existing module

        Object* v = fake::call("version", {});
        CHECK(v && fake::as(v)->s == "0.2.0"); py::decref(v);
        CHECK(!fake::call("version", {fake::integer(1)}) && fake::error == fake::p_type_error); fake::ErrClear();
        Object* b = fake::call("build_id", {});
        CHECK(b == &fake::none_obj); py::decref(b);
        Object* e = fake::call("build_edited", {});
        CHECK(e == &fake::none_obj); py::decref(e);
        Object* l = fake::call("log", {fake::str("hello")});
        CHECK(l == &fake::none_obj && logged_contains("[python] hello")); py::decref(l);

        // Python subscriber receives native publishes; argument and topic validation
        std::vector<std::string> got;
        Object* fn = fake::func([&](Object* args) -> Object* {
            got.push_back(fake::as(fake::as(args)->items[0])->s + "=" + fake::as(fake::as(args)->items[1])->s);
            py::incref(&fake::none_obj); return &fake::none_obj;
        });
        Object* token = fake::call("subscribe", {fake::str("mod.topic"), (py::incref(fn), fn)});
        CHECK(as_int(token) > 0);
        CHECK(fn->refcnt == 2); // ours + the module's
        CHECK(mod.python_subscriptions() == 1);
        CHECK(!fake::call("subscribe", {fake::str("mod.topic"), fake::str("not callable")}) && fake::error == fake::p_type_error); fake::ErrClear();
        CHECK(!fake::call("subscribe", {fake::str(""), (py::incref(fn), fn)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(bus.publish("mod.topic", "a\0b", 3));
        CHECK(got.size() == 1 && got[0] == std::string("mod.topic=a\0b", 13));

        // Python publish reaches native subscribers, binary-safe; reserved topics are refused
        NativeSeen seen;
        bus.subscribe(7, "mod.native", native_listener, &seen);
        Object* r = fake::call("publish", {fake::str("mod.native"), fake::str(std::string("x\0y", 3))});
        CHECK(as_int(r) == 1 && seen.count == 1 && seen.data == std::string("x\0y", 3)); py::decref(r);
        r = fake::call("publish", {fake::str("mod.native")});
        CHECK(as_int(r) == 1 && seen.count == 2 && seen.data.empty()); py::decref(r);
        CHECK(!fake::call("publish", {fake::str("blse.post_load")}) && fake::error == fake::p_value_error); fake::ErrClear();

        // A raising subscriber is reported and cleared; SystemExit never reaches PyErr_Print
        Object* bad = fake::func([](Object*) -> Object* { fake::ErrSetString(fake::p_value_error, "boom"); return nullptr; });
        Object* t2 = fake::call("subscribe", {fake::str("mod.bad"), (py::incref(bad), bad)});
        CHECK(bus.publish("mod.bad", nullptr, 0) && fake::printed == 1 && !fake::error);
        Object* quit = fake::func([](Object*) -> Object* { fake::ErrSetString(fake::p_system_exit, "bye"); return nullptr; });
        Object* t3 = fake::call("subscribe", {fake::str("mod.quit"), (py::incref(quit), quit)});
        CHECK(bus.publish("mod.quit", nullptr, 0) && fake::printed == 1 && !fake::error && logged_contains("SystemExit"));

        // A subscriber that unsubscribes itself while running is safe
        Object* self_token = nullptr;
        Object* once = fake::func([&](Object*) -> Object* {
            Object* res = fake::call("unsubscribe", {(py::incref(self_token), self_token)});
            py::decref(res); py::incref(&fake::none_obj); return &fake::none_obj;
        });
        self_token = fake::call("subscribe", {fake::str("mod.once"), (py::incref(once), once)});
        CHECK(bus.publish("mod.once", nullptr, 0) && bus.subscriber_count("mod.once") == 0);
        CHECK(once->refcnt == 1);

        // unsubscribe
        r = fake::call("unsubscribe", {(py::incref(token), token)});
        CHECK(as_int(r) == 1 && fn->refcnt == 1); py::decref(r);
        r = fake::call("unsubscribe", {(py::incref(token), token)});
        CHECK(as_int(r) == 0); py::decref(r);
        CHECK(bus.publish("mod.topic", "z", 1) && got.size() == 1);

        // audit-core: many subscriptions are logged (a script subscribing again at every load)
        {
            const std::size_t before = mod.python_subscriptions();
            std::vector<Object*> many;
            while (mod.python_subscriptions() < 256) many.push_back(fake::call("subscribe", {fake::str("mod.many"), (py::incref(fn), fn)}));
            CHECK(before < 256 && logged_contains("256 subscriptions now") && logged_contains("'mod.many'"));
            for (Object* t : many) { Object* res = fake::call("unsubscribe", {t}); CHECK(as_int(res) == 1); py::decref(res); }
            CHECK(mod.python_subscriptions() == before && fn->refcnt == 1);
        }

        // engine restart: subscriptions dropped (callables leaked on purpose), module re-registered
        fake::modules.clear();
        CHECK(mod.reinstall_after_restart() && mod.python_subscriptions() == 0);
        CHECK(bus.subscriber_count("mod.bad") == 0 && bad->refcnt == 2 && quit->refcnt == 2);
        py::decref(bad); py::decref(quit); // the intentionally leaked references
        py::decref(bad); py::decref(quit);
        for (Object* o : {token, t2, t3, self_token, fn, once}) py::decref(o);
    }
    fake::clear_created_modules(); // blse_native belongs to the interpreter (sys.modules)
    CHECK(fake::live == live_before);

    // install() failure modes leave no partial state
    fake::reset(); logged.clear();
    {
        PythonModule mod(api, bus, {"0.2.0", "profile", "vampire.dll"}, capture);
        fake::error = fake::p_type_error;
        CHECK(!mod.install() && fake::error == fake::p_type_error && fake::modules.empty()); // existing error untouched
        fake::ErrClear();
        fake::initialized = 0;
        CHECK(!mod.install()); fake::initialized = 1;
        fake::fail_init = 1;
        CHECK(!mod.install() && fake::modules.empty() && !fake::error);
        fake::fail_init = 0;
        CHECK(mod.install());
        Object* b = fake::call("build_id", {});
        CHECK(b && fake::as(b)->s == "profile"); py::decref(b);
        Object* e = fake::call("build_edited", {});
        CHECK(e && fake::as(e)->s == "vampire.dll"); py::decref(e);
    }
    fake::clear_created_modules();
    CHECK(fake::live == live_before);
}

// ---------------------------------------------------------------- save store (G.blse_data)
static Object* g_data() { auto it = fake::g_obj.dict.find("blse_data"); return it == fake::g_obj.dict.end() ? nullptr : it->second; }
static void test_save_store() {
    SECTION("save store");
    fake::reset();
    const int live_before = fake::live;
    const py::Api api = fake::api();
    {
        GameSaveStore store(api);
        std::string v = "unchanged";
        CHECK(!store.get("mod.k", v) && v == "unchanged");      // nothing stored yet
        CHECK(store.set("mod.k", nullptr, 0));                   // removing nothing succeeds ...
        CHECK(!g_data());                                        // ... without creating G.blse_data
        CHECK(store.set("mod.k", "a\0b", 3));
        CHECK(g_data() && g_data()->type == &fake::dict_type);
        CHECK(store.get("mod.k", v) && v == std::string("a\0b", 3));
        CHECK(store.set("mod.k", "zz", 2) && store.get("mod.k", v) && v == "zz"); // overwrite
        // b0.5.40: a long value goes into G as a list of short strings (the game reads long lines badly).
        std::string long_value;
        for (int i = 0; i < 300; ++i) long_value += static_cast<char>(i % 7 == 0 ? '\n' : 'a' + i % 26);
        CHECK(store.set("mod.long", long_value.data(), long_value.size()) && store.get("mod.long", v) && v == long_value);
        Object* stored = fake::DictGetItemString(g_data(), "mod.long");
        CHECK(stored && stored->type == &fake::list_type && fake::as(stored)->items.size() > 2);
        bool short_pieces = true;
        for (auto* piece : fake::as(stored)->items) if (fake::as(piece)->s.size() > 96) short_pieces = false;
        CHECK(short_pieces);
        CHECK(split_for_pickle(std::string(96, 'x')).empty() && split_for_pickle(std::string(97, 'x')).size() == 2 &&
              split_for_pickle(std::string(30, '\x01')).size() == 2); // 4 characters each when quoted
        CHECK(store.set("mod.long", "short", 5) && store.get("mod.long", v) && v == "short");
        CHECK(store.set("mod.empty", "", 0) && store.get("mod.empty", v) && v.empty()); // empty value, not removal
        CHECK(store.set("mod.k", nullptr, 0) && !store.get("mod.k", v));
        CHECK(!store.set("blse.k", "1", 1) && !store.set("", "1", 1) && !store.set(nullptr, "1", 1));
        CHECK(!store.set("mod.k", nullptr, 1));                  // null data with a size
        CHECK(!store.set("mod.big", "x", max_save_value + 1));
        CHECK(!fake::error);
        // BLSE's own entries (b0.5.25): only under "blse.", and invisible to mods.
        CHECK(store.set_reserved(session_key, "1", 1) && store.get_reserved(session_key, v) && v == "1");
        CHECK(!store.get(session_key, v) && !store.set_reserved("mod.k", "1", 1) && !store.get_reserved("mod.k", v));
        CHECK(version_key("mod.rec") == "blse.ver/mod.rec" && version_key("blse.x").empty() && version_key("").empty());
        CHECK(version_key(std::string(119, 'k').c_str()).size() == 128 && version_key(std::string(120, 'k').c_str()).empty());
        // A key is one line of the pickled G, read back by the game's own reader when BLSE is
        // removed: at most 117 plain characters (S'<key>' within 120), also with BLSE's reader.
        CHECK(save_key_fits_line(std::string(117, 'k').c_str()) && !save_key_fits_line(std::string(118, 'k').c_str()) &&
              !save_key_fits_line((std::string(112, 'k') + "\"\"\"").c_str()) && !save_key_fits_line(nullptr));
        CHECK(store.set(std::string(117, 'k').c_str(), "1", 1) && !store.set(std::string(118, 'k').c_str(), "1", 1));
        CHECK(store.set(std::string(117, 'k').c_str(), nullptr, 0)); // removing needs no line
        CHECK(store.set_reserved(version_key("mod.rec").c_str(), "\x02\0\0\0", 4) && store.get_reserved(version_key("mod.rec").c_str(), v) && v.size() == 4);
        CHECK(store.set_reserved(session_key, nullptr, 0) && !store.get_reserved(session_key, v));

        // The game replaces G's dict on load; the store must follow it, not cache it.
        fake::clear_g();
        CHECK(!store.get("mod.empty", v));
        // Unknown G attributes answered with None or 0 count as unset.
        fake::g_unknown = fake::answer_none;
        CHECK(store.set("mod.n", "1", 1) && store.get("mod.n", v) && v == "1");
        fake::clear_g(); fake::g_unknown = fake::answer_zero;
        CHECK(store.set("mod.n", "2", 1) && store.get("mod.n", v) && v == "2");
        fake::clear_g(); fake::g_unknown = fake::raise_error;

        // Something else owns G.blse_data: never overwrite it.
        Object* foreign = fake::str("foreign");
        fake::ObjectSetAttrString(&fake::g_obj, "blse_data", foreign); py::decref(foreign);
        CHECK(!store.set("mod.k", "1", 1) && !store.get("mod.k", v));
        CHECK(fake::as(g_data())->s == "foreign" && !fake::error);
        fake::clear_g();
        // A non-string value under a key is not returned.
        CHECK(store.set("mod.k", "1", 1));
        Object* number = fake::integer(5);
        fake::DictSetItemString(g_data(), "mod.k", number); py::decref(number);
        CHECK(!store.get("mod.k", v));
        fake::clear_g();

        fake::fail_setattr = true;                               // G refuses the attribute
        CHECK(!store.set("mod.k", "1", 1) && !fake::error);
        fake::fail_setattr = false;
        fake::g_exists = false;                                  // scripts not initialized yet
        CHECK(!store.set("mod.k", "1", 1) && !store.get("mod.k", v) && !fake::error);
        fake::g_exists = true;
        fake::ErrSetString(fake::p_value_error, "pending");      // never clobber a pending exception
        CHECK(!store.set("mod.k", "1", 1) && fake::error == fake::p_value_error);
        fake::ErrClear();
        fake::initialized = 0;
        CHECK(!store.set("mod.k", "1", 1));
        fake::initialized = 1;
    }
    fake::clear_g();
    CHECK(fake::live == live_before);
    fake::reset();
}

// ---------------------------------------------------------------- console
struct FakeConsole : ConsoleEngine {
    std::vector<EngineCommand*> list;
    std::vector<std::string> game_names, argv_store;
    std::string args, printed;
    bool refuse = false;
    bool contains(const EngineCommand* c) override { for (auto* x : list) if (x == c) return true; return false; }
    bool name_taken(const char* n) override {
        for (auto& g : game_names) if (!_stricmp(g.c_str(), n)) return true;
        for (auto* c : list) if (!_stricmp(c->parent->name, n)) return true;
        return false;
    }
    bool add(EngineCommand* c) override {
        // Mirrors the engine's RegisterConCommandBase preconditions (next must be null, not registered).
        if (refuse || c->next || c->parent->registered) return false;
        list.push_back(c);
        return true;
    }
    void arguments(std::vector<const char*>& v, const char*& a) override { for (auto& s : argv_store) v.push_back(s.c_str()); a = args.c_str(); }
    void print(const char* t) override { printed += t; }
};
// Calls a command the way engine.dll does: through vtable slots on the raw object.
static void engine_dispatch(EngineCommand* c) {
    void** vt = *reinterpret_cast<void***>(c);
    reinterpret_cast<void (__fastcall*)(void*, void*)>(vt[6])(c, nullptr);
}
struct Calls { int count = 0; std::string last; };
static void record_command(void* user, const CommandArgs& a) {
    auto& c = *static_cast<Calls*>(user);
    ++c.count;
    c.last = std::to_string(a.argc) + "|" + a.argv[0] + "|" + (a.argc > 1 ? a.argv[1] : "") + "|" + a.args;
}
static void throwing_command(void*, const CommandArgs&) { throw 1; }

static void test_console() {
    SECTION("console");
    CHECK(valid_command_name("mymod_cmd", 1) && valid_command_name("a", 1) && valid_command_name(std::string(63, 'x').c_str(), 1));
    CHECK(!valid_command_name("", 1) && !valid_command_name(nullptr, 1) && !valid_command_name("has space", 1) && !valid_command_name("dot.ted", 1));
    CHECK(!valid_command_name(std::string(64, 'x').c_str(), 1) && !valid_command_name("BLSE_x", 1) && valid_command_name("blse_x", 0));

    logged.clear();
    ConsoleRegistry reg(GetCurrentThreadId(), capture);
    Calls calls;
    // Commands added before the engine console is ready are registered on attach.
    CHECK(reg.add(1, "mod_early", "Early.", record_command, &calls) == AddCommand::ok);
    FakeConsole engine;
    engine.game_names = {"map", "god"};
    reg.attach(&engine);
    CHECK(engine.list.size() == 1);
    EngineCommand* early = engine.list[0];
    // Engine-visible layout (ConCommandBase/ConCommand, verified against engine.dll).
    auto* raw = reinterpret_cast<unsigned char*>(early);
    CHECK(*reinterpret_cast<void**>(raw + 4) == early);                 // parent
    CHECK(raw[0xc] == 1);                                               // registered
    CHECK(!std::strcmp(*reinterpret_cast<const char**>(raw + 0x10), "mod_early"));
    CHECK(!std::strcmp(*reinterpret_cast<const char**>(raw + 0x14), "Early."));
    CHECK(*reinterpret_cast<int*>(raw + 0x18) == 0);                    // flags
    CHECK(*reinterpret_cast<void**>(raw + 0x1c) == nullptr && *reinterpret_cast<void**>(raw + 0x20) == nullptr && raw[0x24] == 0);
    void** vt = *reinterpret_cast<void***>(early);
    CHECK(reinterpret_cast<bool (__fastcall*)(void*, void*)>(vt[1])(early, nullptr));        // IsCommand
    CHECK(reinterpret_cast<int (__fastcall*)(void*, void*, const char*, void*)>(vt[4])(early, nullptr, "m", nullptr) == 0);
    CHECK(!reinterpret_cast<bool (__fastcall*)(void*, void*)>(vt[5])(early, nullptr));       // CanAutoComplete
    CHECK(reinterpret_cast<void* (__fastcall*)(void*, void*, unsigned)>(vt[0])(early, nullptr, 1) == early); // never frees

    engine.argv_store = {"mod_early", "one", "two"};
    engine.args = "one two";
    engine_dispatch(early);
    CHECK(calls.count == 1 && calls.last == "3|mod_early|one|one two");

    // Names: game commands, other owners, invalid names; the same owner replaces its handler.
    CHECK(reg.add(1, "GOD", "", record_command, &calls) == AddCommand::name_taken);
    CHECK(reg.add(2, "MOD_EARLY", "", record_command, &calls) == AddCommand::owned_by_other);
    CHECK(reg.add(2, "bad name", "", record_command, &calls) == AddCommand::invalid_name);
    CHECK(reg.add(2, "mod_x", "", nullptr, &calls) == AddCommand::invalid_name);
    Calls second;
    CHECK(reg.add(1, "mod_early", "New help.", record_command, &second) == AddCommand::ok && engine.list.size() == 1);
    CHECK(!std::strcmp(early->help, "New help."));
    engine_dispatch(early);
    CHECK(calls.count == 1 && second.count == 1);
    // Added while attached: registered immediately. A refusing engine is reported.
    CHECK(reg.add(2, "mod_late", "", throwing_command, nullptr) == AddCommand::ok && engine.list.size() == 2);
    engine.argv_store = {"mod_late"}; engine.args = "";
    engine_dispatch(engine.list[1]);                                    // a throwing handler never unwinds into the engine
    CHECK(engine.printed.find("mod_late: the command failed") != std::string::npos);
    engine.refuse = true;
    CHECK(reg.add(2, "mod_refused", "", record_command, &calls) == AddCommand::name_taken && reg.size() == 2);
    engine.refuse = false;

    // Handlers cleared (plugin rejected / Python after restart): the command reports it.
    reg.clear_handlers(1);
    engine.printed.clear();
    engine_dispatch(early);
    CHECK(second.count == 1 && engine.printed.find("mod_early: not available") != std::string::npos);
    CHECK(reg.add(1, "mod_early", "", record_command, &second) == AddCommand::ok);
    engine_dispatch(early);
    CHECK(second.count == 2);

    // Engine restart with a fresh engine list: every command is registered again (next reset).
    FakeConsole fresh;
    reg.attach(&fresh);
    CHECK(fresh.list.size() == 2 && early->next == nullptr && early->registered);
    // Engine restart where the engine kept its list: nothing is added twice.
    reg.attach(&fresh);
    CHECK(fresh.list.size() == 2);
    // A name the game took meanwhile is skipped and logged.
    FakeConsole taken; taken.game_names = {"mod_late"};
    reg.attach(&taken);
    CHECK(taken.list.size() == 1 && logged_contains("'mod_late' is now taken"));
    // Calls from another thread are ignored.
    struct Arg { EngineCommand* c; } arg{early};
    HANDLE t = CreateThread(nullptr, 0, [](void* p) -> DWORD { engine_dispatch(static_cast<Arg*>(p)->c); return 0; }, &arg, 0, nullptr);
    WaitForSingleObject(t, INFINITE); CloseHandle(t);
    CHECK(second.count == 2);
    reg.attach(nullptr);
    engine_dispatch(early);                                             // detached: ignored
    CHECK(second.count == 2);
}

static void test_python_commands() {
    SECTION("python commands");
    fake::reset(); logged.clear();
    const int live_before = fake::live;
    py::Api api = fake::api();
    MessageBus bus;
    ConsoleRegistry reg(GetCurrentThreadId(), capture);
    FakeConsole engine;
    reg.attach(&engine);
    {
        PythonModule mod(api, bus, {"0.4.0", nullptr}, capture, &reg);
        CHECK(mod.install());
        std::vector<std::string> got;
        Object* fn = fake::func([&](Object* args) -> Object* {
            got.push_back(fake::as(fake::as(args)->items[0])->s + "/" + fake::as(fake::as(args)->items[1])->s);
            py::incref(&fake::none_obj); return &fake::none_obj;
        });
        Object* r = fake::call("add_command", {fake::str("py_cmd"), (py::incref(fn), fn), fake::str("Help.")});
        CHECK(as_int(r) == 1 && engine.list.size() == 1 && fn->refcnt == 2); py::decref(r);
        engine.argv_store = {"py_cmd", "a"}; engine.args = "a b";
        engine_dispatch(engine.list[0]);
        CHECK(got.size() == 1 && got[0] == "py_cmd/a b");
        r = fake::call("console_print", {fake::str("hi")});
        CHECK(r == &fake::none_obj && engine.printed == "hi\n"); py::decref(r);
        // Re-adding replaces the callable and releases the old one.
        Object* fn2 = fake::func([&](Object*) -> Object* { got.push_back("second"); py::incref(&fake::none_obj); return &fake::none_obj; });
        r = fake::call("add_command", {fake::str("PY_CMD"), (py::incref(fn2), fn2)});
        CHECK(as_int(r) == 1 && fn->refcnt == 1 && fn2->refcnt == 2 && engine.list.size() == 1); py::decref(r);
        engine_dispatch(engine.list[0]);
        CHECK(got.size() == 2 && got[1] == "second");
        CHECK(!fake::call("add_command", {fake::str("bad name"), (py::incref(fn), fn)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("add_command", {fake::str("py_x"), fake::str("no")}) && fake::error == fake::p_type_error); fake::ErrClear();
        engine.game_names = {"god"};
        CHECK(!fake::call("add_command", {fake::str("god"), (py::incref(fn), fn)}) && fake::error == fake::p_runtime_error); fake::ErrClear();
        // An exception in the command is printed, not propagated; SystemExit is ignored.
        Object* bad = fake::func([&](Object*) -> Object* { fake::ErrSetString(fake::p_system_exit, "quit"); return nullptr; });
        r = fake::call("add_command", {fake::str("py_quit"), bad}); py::decref(r);
        engine.argv_store = {"py_quit"}; engine.args = "";
        engine_dispatch(engine.list[1]);
        CHECK(!fake::error && logged_contains("SystemExit from a console command was ignored"));
        // Engine restart: Python commands stay registered but lose their handlers.
        fake::modules.erase("blse"); // the game's _vtmb_reset discards non-builtin modules
        CHECK(mod.reinstall_after_restart());
        engine.printed.clear();
        engine_dispatch(engine.list[0]);
        CHECK(got.size() == 2 && engine.printed.find("not available") != std::string::npos);
        py::decref(fn); py::decref(fn2);
    }
    // Callables leaked deliberately on restart (they belong to the discarded interpreter state).
    CHECK(fake::live >= live_before);
    fake::reset();
}

// ---------------------------------------------------------------- script loader
static void write_file(const std::wstring& path, const std::string& bytes) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD n = 0;
    if (f != INVALID_HANDLE_VALUE) { WriteFile(f, bytes.data(), static_cast<DWORD>(bytes.size()), &n, nullptr); CloseHandle(f); }
}
static std::wstring exe_dir() {
    wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s(p); return s.substr(0, s.find_last_of(L"\\/") + 1);
}
static void test_script_loader() {
    SECTION("script loader");
    std::string s = "\xEF\xBB\xBF" "a\r\nb\rc";
    CHECK(normalize_source(s) && s == "a\nb\nc\n");
    s = "";
    CHECK(normalize_source(s) && s == "\n");
    s = std::string("a\0b", 3);
    CHECK(!normalize_source(s));
    CHECK(valid_script_name(L"my_mod2") && valid_script_name(L"_x") && !valid_script_name(L"2mod") &&
          !valid_script_name(L"my-mod") && !valid_script_name(L"") && !valid_script_name(std::wstring(65, L'a')));

    const std::wstring dir = exe_dir() + L"scripts-test\\";
    CreateDirectoryW(dir.c_str(), nullptr);
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) { do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((dir + fd.cFileName).c_str()); } while (FindNextFileW(h, &fd)); FindClose(h); }
    write_file(dir + L"b_fail.py", "raise\n");
    write_file(dir + L"A_first.py", "x = 1\r\n");
    write_file(dir + L"c_quit.py", "raise SystemExit\n");
    write_file(dir + L"d_syntax.py", "syntax error\n");
    write_file(dir + L"9bad.py", "x = 1\n");
    write_file(dir + L"e_bom.py", "\xEF\xBB\xBF" "y = 2");
    write_file(dir + L"f_nul.py", std::string("x\0", 2));
    write_file(dir + L"g.pyc", "compiled");
    write_file(dir + L"notes.txt", "not a script");

    fake::reset(); logged.clear();
    const int live_before = fake::live;
    const py::Api api = fake::api();
    const ScriptRun r = run_scripts(api, dir, capture);
    CHECK(r.run == 2 && r.failed == 4 && r.skipped == 1);
    CHECK(fake::executed.size() == 2);
    CHECK(fake::executed[0].size() > 10 && fake::executed[0].substr(fake::executed[0].size() - 10) == "A_first.py");
    CHECK(fake::executed[1].substr(fake::executed[1].size() - 8) == "e_bom.py");
    // Successful scripts stay importable as blsemod_<name>; failed ones are removed like a failed import.
    Object* first = fake::DictGetItemString(&fake::modules_dict, "blsemod_A_first");
    CHECK(first && fake::as(fake::as(first)->items[0])->dict.count("x") && fake::as(fake::as(fake::as(first)->items[0])->dict["x"])->s == "1");
    CHECK(fake::as(fake::as(first)->items[0])->dict.count("__builtins__") && fake::as(fake::as(first)->items[0])->dict.count("__file__"));
    CHECK(!fake::DictGetItemString(&fake::modules_dict, "blsemod_b_fail") && !fake::DictGetItemString(&fake::modules_dict, "blsemod_c_quit"));
    CHECK(fake::DictGetItemString(&fake::modules_dict, "blsemod_e_bom"));
    CHECK(fake::printed == 2 && !fake::error);                  // tracebacks for b and d; SystemExit never printed (it would quit)
    CHECK(logged_contains("SystemExit from a script was ignored") && logged_contains("script 9bad.py: skipped"));
    CHECK(logged_contains("script f_nul.py: contains NUL bytes") && logged_contains("script d_syntax.py: compiling failed"));
    CHECK(logged_contains("script b_fail.py: running failed") && logged_contains("script A_first.py: ok"));
    // A pending error stops the run instead of being clobbered.
    fake::clear_created_modules(); logged.clear();
    fake::ErrSetString(fake::p_value_error, "pending");
    const ScriptRun r2 = run_scripts(api, dir, capture);
    CHECK(r2.run == 0 && fake::error == fake::p_value_error && logged_contains("remaining scripts skipped"));
    fake::ErrClear();
    CHECK(run_scripts(api, dir + L"missing\\", capture).run == 0);
    fake::reset();
    CHECK(fake::live == live_before);
}

// ---------------------------------------------------------------- deferred Python delivery
static void test_python_deferred() {
    SECTION("python deferred delivery");
    fake::reset(); logged.clear();
    const int live_before = fake::live;
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.1", nullptr}, capture);
        CHECK(mod.install());
        CHECK(deferred_for_python(BLSE_MSG_ENTITY_OUTPUT) && !deferred_for_python(BLSE_MSG_LEVEL_INIT) && !deferred_for_python(nullptr));
        std::vector<std::string> got;
        bool republish = false;
        Object* fn = fake::func([&](Object* args) -> Object* {
            got.push_back(fake::as(fake::as(args)->items[1])->s);
            if (republish) { republish = false; bus.publish(BLSE_MSG_ENTITY_OUTPUT, "again", 5); }
            py::incref(&fake::none_obj); return &fake::none_obj;
        });
        Object* token = fake::call("subscribe", {fake::str(BLSE_MSG_ENTITY_OUTPUT), (py::incref(fn), fn)});
        const int t = as_int(token);
        py::decref(token);
        CHECK(bus.publish(BLSE_MSG_ENTITY_OUTPUT, "OnDeath\0npc", 11));
        CHECK(got.empty() && mod.deferred_count() == 1 && fn->refcnt == 3); // queued, holding its own reference
        mod.flush_deferred();
        CHECK(got.size() == 1 && got[0] == std::string("OnDeath\0npc", 11) && mod.deferred_count() == 0 && fn->refcnt == 2);
        // A message published while flushing waits for the next safe point.
        republish = true;
        bus.publish(BLSE_MSG_ENTITY_OUTPUT, "x", 1);
        mod.flush_deferred();
        CHECK(got.size() == 2 && mod.deferred_count() == 1);
        mod.flush_deferred();
        CHECK(got.size() == 3 && got[2] == "again");
        // Unsubscribed before the safe point: not delivered, reference released.
        bus.publish(BLSE_MSG_ENTITY_OUTPUT, "late", 4);
        Object* r = fake::call("unsubscribe", {fake::integer(t)}); py::decref(r);
        mod.flush_deferred();
        CHECK(got.size() == 3 && fn->refcnt == 1);
        // Flood: at most max_deferred are kept, the rest dropped and reported once.
        token = fake::call("subscribe", {fake::str(BLSE_MSG_ENTITY_OUTPUT), (py::incref(fn), fn)}); py::decref(token);
        for (std::size_t i = 0; i < max_deferred + 5; ++i) bus.publish(BLSE_MSG_ENTITY_OUTPUT, "f", 1);
        CHECK(mod.deferred_count() == max_deferred);
        mod.flush_deferred();
        CHECK(got.size() == 3 + max_deferred && logged_contains("5 queued message(s) dropped"));
        // Other topics are still delivered immediately.
        Object* tok2 = fake::call("subscribe", {fake::str("mod.now"), (py::incref(fn), fn)}); py::decref(tok2);
        bus.publish("mod.now", "n", 1);
        CHECK(got.size() == 4 + max_deferred && mod.deferred_count() == 0);
        // Anything published from inside game internals (e.g. a native entity_output handler
        // publishing its own topic) is deferred too; outside, the same topic is immediate.
        const std::size_t before_internal = got.size();
        {
            InternalsScope internals;
            CHECK(in_game_internals());
            bus.publish("mod.now", "i", 1);
            CHECK(got.size() == before_internal && mod.deferred_count() == 1);
        }
        CHECK(!in_game_internals());
        // A pending Python exception at the safe point: the queue waits (reported once), nothing is clobbered.
        fake::ErrSetString(fake::p_value_error, "pending");
        mod.flush_deferred();
        mod.flush_deferred();
        CHECK(mod.deferred_count() == 1 && fake::error == fake::p_value_error && got.size() == before_internal);
        int reports = 0;
        for (auto& line : logged) if (line.find("pending at a safe point") != std::string::npos) ++reports;
        CHECK(reports == 1);
        fake::ErrClear();
        mod.flush_deferred();
        CHECK(got.size() == before_internal + 1 && got.back() == "i" && mod.deferred_count() == 0);
        // Queued messages at destruction are released.
        bus.publish(BLSE_MSG_ENTITY_OUTPUT, "q", 1);
        py::decref(token);
        py::decref(fn);
    }
    fake::reset();
    CHECK(fake::live == live_before);
}

// ---------------------------------------------------------------- python_exec / python_eval
static void test_script_host() {
    SECTION("python exec/eval");
    fake::reset(); logged.clear();
    const int live_before = fake::live;
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.2", nullptr}, capture);
        CHECK(mod.install());
        CHECK(mod.exec("x = 5\r\n") == ExecResult::ran && fake::main_dict.dict.count("x"));
        std::string v;
        CHECK(mod.eval("x", v) && v == "5");
        CHECK(mod.eval("x\n", v) && v == "5");                  // trailing newline is fine
        const int printed = fake::printed;
        CHECK(mod.exec("raise") == ExecResult::failed && fake::printed == printed + 1 && !fake::error);
        CHECK(!mod.eval("raise", v) && fake::printed == printed + 2 && !fake::error);
        CHECK(mod.exec("raise SystemExit") == ExecResult::failed && fake::printed == printed + 2 && !fake::error); // never printed (would quit)
        CHECK(mod.exec(nullptr) == ExecResult::failed && !mod.eval(nullptr, v));
        CHECK(mod.exec(std::string("a\0b", 3).c_str()) == ExecResult::ran); // stops at NUL like any C string
        // Inside game internals: exec waits for the safe point, eval refuses.
        {
            InternalsScope internals;
            CHECK(mod.exec("y = 1") == ExecResult::queued && mod.queued_exec_count() == 1);
            CHECK(!mod.eval("x", v));
        }
        CHECK(!fake::main_dict.dict.count("y"));
        mod.flush_deferred();
        CHECK(fake::main_dict.dict.count("y") && mod.queued_exec_count() == 0);
        // A pending exception is never clobbered.
        fake::ErrSetString(fake::p_value_error, "pending");
        CHECK(mod.exec("z = 1") == ExecResult::failed && !mod.eval("x", v) && fake::error == fake::p_value_error);
        fake::ErrClear();
        // Other threads are refused.
        struct T { PythonModule* m; ExecResult r; bool e; } t{&mod, ExecResult::ran, true};
        HANDLE h = CreateThread(nullptr, 0, [](void* p) -> DWORD {
            auto& t = *static_cast<T*>(p); std::string s; t.r = t.m->exec("w = 1"); t.e = t.m->eval("x", s); return 0;
        }, &t, 0, nullptr);
        WaitForSingleObject(h, INFINITE); CloseHandle(h);
        CHECK(t.r == ExecResult::failed && !t.e);

        // blse.set_damage_multiplier / clear_damage_multipliers
        CHECK(!fake::call("set_damage_multiplier", {fake::str("player"), fake::integer(0)}) && fake::error == fake::p_runtime_error);
        fake::ErrClear();                                       // no damage hooks on this build
        DamageRules rules;
        mod.set_damage_rules(&rules);
        Object* r = fake::call("set_damage_multiplier", {fake::str("player"), fake::integer(0)});
        CHECK(as_int(r) == 1 && rules.factor("player", "", "npc_x", "") == 0.0f); py::decref(r);
        r = fake::call("set_damage_multiplier", {fake::str("*"), fake::integer(2), fake::str("player")});
        CHECK(as_int(r) == 1 && rules.factor("npc_x", "", "player", "") == 2.0f && rules.size() == 2); py::decref(r);
        CHECK(!fake::call("set_damage_multiplier", {fake::str(""), fake::integer(2)}) && fake::error == fake::p_value_error);
        fake::ErrClear();
        CHECK(!fake::call("set_damage_multiplier", {fake::str("player")}) && fake::error == fake::p_type_error);
        fake::ErrClear();
        rules.set(5, "native", "*", 3.0f);                      // someone else's rule survives
        r = fake::call("clear_damage_multipliers", {});
        CHECK(r == &fake::none_obj && rules.size() == 1); py::decref(r);
        r = fake::call("set_damage_multiplier", {fake::str("player"), fake::integer(0)}); py::decref(r);
        fake::modules.erase("blse");
        CHECK(mod.reinstall_after_restart() && rules.size() == 1); // Python's rules are dropped on engine restart
        mod.set_damage_rules(nullptr);
    }
    fake::reset();
    CHECK(fake::live == live_before);
}

// ---------------------------------------------------------------- blse_native functions
static bool native_sum(void* user, const std::vector<ScriptValue>& args, ScriptValue& result, std::string& error) {
    ++*static_cast<int*>(user);
    double total = 0;
    bool real = false;
    for (auto& a : args) {
        if (a.type == ScriptValue::integer) total += a.i;
        else if (a.type == ScriptValue::real) { total += a.f; real = true; }
        else { error = "numbers only"; return false; }
    }
    if (real) { result.type = ScriptValue::real; result.f = total; }
    else { result.type = ScriptValue::integer; result.i = static_cast<long>(total); }
    return true;
}
static bool native_echo(void*, const std::vector<ScriptValue>& args, ScriptValue& result, std::string&) {
    result.type = ScriptValue::string;
    for (auto& a : args) result.s += a.type == ScriptValue::string ? a.s : a.type == ScriptValue::none ? "None" : "?";
    return true;
}
static bool native_nothing(void*, const std::vector<ScriptValue>&, ScriptValue&, std::string&) { return true; }
static bool native_throws(void*, const std::vector<ScriptValue>&, ScriptValue&, std::string&) { throw 3; }
static Object* native_function(const char* name) {
    auto it = fake::created_modules.find("blse_native");
    if (it == fake::created_modules.end()) return nullptr;
    return fake::DictGetItemString(it->second->items[0], name);
}
static Object* call_native(Object* f, std::vector<Object*> args) {
    Object* t = fake::tuple(std::move(args));
    Object* r = fake::Call(f, t, nullptr);
    py::decref(t);
    return r;
}
static void test_native_functions() {
    SECTION("python native functions");
    fake::reset(); logged.clear();
    const int live_before = fake::live;
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.7", nullptr}, capture);
        int calls = 0;
        CHECK(mod.add_function(1, "early_sum", "", native_sum, &calls) == AddFunction::ok); // before install: published by it
        CHECK(mod.install());
        CHECK(fake::created_modules.count("blse_native") && native_function("early_sum"));
        CHECK(fake::main_dict.dict.count("blse_native") && fake::main_dict.dict["blse_native"] == fake::created_modules["blse_native"]);
        // Names
        for (const char* bad : {"", "1abc", "__x", "a-b", "a b"}) CHECK(mod.add_function(1, bad, "", native_sum, &calls) == AddFunction::invalid_name);
        CHECK(mod.add_function(1, std::string(64, 'a').c_str(), "", native_sum, &calls) == AddFunction::invalid_name);
        CHECK(mod.add_function(1, std::string(63, 'a').c_str(), "", native_sum, &calls) == AddFunction::ok);
        CHECK(mod.add_function(1, "mod_sum", "mod_sum(*numbers) -> number", native_sum, &calls) == AddFunction::ok);
        CHECK(mod.add_function(2, "mod_sum", "", native_echo, nullptr) == AddFunction::owned_by_other);
        CHECK(mod.add_function(2, "mod_echo", nullptr, native_echo, nullptr) == AddFunction::ok);
        CHECK(mod.add_function(1, "mod_none", "", native_nothing, nullptr) == AddFunction::ok);
        CHECK(mod.add_function(1, "mod_throws", "", native_throws, nullptr) == AddFunction::ok);
        CHECK(mod.add_function(1, "mod_null", "", nullptr, nullptr) == AddFunction::invalid_name);
        // Calls and conversions
        Object* sum = native_function("mod_sum");
        CHECK(sum != nullptr);
        Object* r = call_native(sum, {fake::integer(2), fake::integer(40)});
        CHECK(r && r->type == &fake::int_type && as_int(r) == 42 && calls == 1); py::decref(r);
        r = call_native(sum, {fake::integer(1), fake::real(0.5), fake::long_int(2)});
        CHECK(r && r->type == &fake::float_type && fake::as(r)->f == 3.5); py::decref(r);
        r = call_native(sum, {});
        CHECK(as_int(r) == 0); py::decref(r);
        r = call_native(sum, {fake::str("x")});                        // the function refuses: RuntimeError with its message
        CHECK(!r && fake::error == fake::p_runtime_error && fake::error_message == "mod_sum: numbers only"); fake::ErrClear();
        r = call_native(sum, {fake::integer(1), fake::new_dict()});    // unsupported type: TypeError, not called
        CHECK(!r && fake::error == fake::p_type_error && fake::error_message.find("argument 2") != std::string::npos && calls == 4);
        fake::ErrClear();
        r = call_native(sum, {fake::long_int(0, true)});               // long overflow: OverflowError from Python
        CHECK(!r && fake::error == &fake::exc_overflow_error); fake::ErrClear();
        std::vector<Object*> many;
        for (int i = 0; i < 33; ++i) many.push_back(fake::integer(i));
        r = call_native(sum, std::move(many));
        CHECK(!r && fake::error == fake::p_type_error); fake::ErrClear();
        r = call_native(native_function("mod_echo"), {fake::str(std::string("a\0b", 3)), &fake::none_obj});
        py::incref(&fake::none_obj);                                    // the tuple released one reference
        CHECK(r && fake::as(r)->s == std::string("a\0bNone", 7)); py::decref(r);
        r = call_native(native_function("mod_none"), {});
        CHECK(r == &fake::none_obj); py::decref(r);
        r = call_native(native_function("mod_throws"), {});
        CHECK(!r && fake::error == fake::p_runtime_error && fake::error_message.find("C++ exception") != std::string::npos); fake::ErrClear();
        // Replacing keeps the same name; removing makes old references raise instead of calling.
        CHECK(mod.add_function(1, "mod_sum", "new help", native_echo, nullptr) == AddFunction::ok);
        r = call_native(sum, {fake::str("k")});
        CHECK(r && fake::as(r)->s == "k"); py::decref(r);
        py::incref(sum);                                                // a script keeps a reference
        CHECK(mod.function_count() == 6);
        mod.remove_functions(1);
        CHECK(mod.function_count() == 1 && !native_function("mod_sum") && native_function("mod_echo"));
        r = call_native(sum, {});
        CHECK(!r && fake::error == fake::p_runtime_error && fake::error_message.find("not available") != std::string::npos); fake::ErrClear();
        py::decref(sum);
        // __main__.blse_native is restored at safe points if the game rebuilt __main__.
        fake::DictDelItemString(&fake::main_dict, "blse_native");
        mod.flush_deferred();
        CHECK(fake::main_dict.dict.count("blse_native"));
        // Engine restart: a new module with the remaining functions.
        fake::clear_created_modules();
        fake::modules.erase("blse");
        CHECK(mod.reinstall_after_restart() && native_function("mod_echo") && !native_function("mod_sum"));
        // Other threads are refused.
        struct T { PythonModule* m; AddFunction r; } t{&mod, AddFunction::ok};
        HANDLE h = CreateThread(nullptr, 0, [](void* p) -> DWORD {
            auto& t = *static_cast<T*>(p); t.r = t.m->add_function(1, "thread_fn", "", native_nothing, nullptr); return 0;
        }, &t, 0, nullptr);
        WaitForSingleObject(h, INFINITE); CloseHandle(h);
        CHECK(t.r == AddFunction::unavailable);
    }
    fake::reset();
    CHECK(fake::live == live_before);
    // Fast DictGetItem path for ensure_main_reference(): zero string allocations when present,
    // still restores blse_native if deleted from __main__ or if __main__ is absent from sys.modules.
    {
        py::Api fast_api = fake::api();
        fast_api.DictGetItem = fake::DictGetItem;
        fake::modules["__main__"] = &fake::main_obj;
        PythonModule mod(fast_api, bus, {"0.8.0", nullptr}, capture);
        CHECK(mod.install());
        const int live_steady = fake::live;
        mod.flush_deferred();
        CHECK(fake::live == live_steady); // no temporary Python strings allocated on steady-state frame
        fake::DictDelItemString(&fake::main_dict, "blse_native");
        mod.flush_deferred();
        CHECK(fake::main_dict.dict.count("blse_native") && fake::main_dict.dict["blse_native"] == fake::created_modules["blse_native"]);
        fake::modules.erase("__main__");
        fake::DictDelItemString(&fake::main_dict, "blse_native");
        mod.flush_deferred();
        CHECK(fake::main_dict.dict.count("blse_native") && fake::main_dict.dict["blse_native"] == fake::created_modules["blse_native"]);
    }
    fake::reset();
    CHECK(fake::live == live_before);
}

// ---------------------------------------------------------------- damage
static Owner seen_filter_owner = 0;
static void BLSE_CALL add_one(BLSE_Damage* d, void*) { d->damage += 1.0f; seen_filter_owner = current_owner(); }
static void BLSE_CALL make_negative(BLSE_Damage* d, void*) { d->damage = -5.0f; }

static void test_damage() {
    SECTION("damage");
    DamageRules rules;
    CHECK(rules.factor("player", "", "npc_VVampire", "thug_1") == 1.0f);
    CHECK(rules.set(9, "player", "*", 0.5f) && rules.size() == 1);
    CHECK(rules.factor("player", "", "npc_VVampire", "thug_1") == 0.5f);
    CHECK(rules.factor("PLAYER", "", "x", "") == 0.5f);                       // case-insensitive
    CHECK(rules.factor("npc_VVampire", "thug_1", "player", "") == 1.0f);
    CHECK(rules.set(9, "thug_1", "player", 3.0f));                             // targetname match
    CHECK(rules.factor("npc_VVampire", "thug_1", "player", "") == 3.0f);
    CHECK(rules.factor("npc_VVampire", "thug_2", "player", "") == 1.0f);
    CHECK(rules.set(9, "*", "player", 2.0f));                                  // rules multiply
    CHECK(rules.factor("npc_VVampire", "thug_1", "player", "") == 6.0f);
    // One entity by its handle (b0.5.48): only that handle, never a missing one.
    CHECK(!rules.uses_handles() && rules.set(1, "#40961", "npc_x", 0.0f) && rules.uses_handles());
    CHECK(rules.factor("npc_VHumanCombatant", "", "npc_x", "", 40961, 5) == 0.0f);
    CHECK(rules.factor("npc_VHumanCombatant", "", "npc_x", "", 40962, 5) == 1.0f);
    CHECK(rules.factor("npc_VHumanCombatant", "", "npc_x", "") == 1.0f);
    CHECK(rules.set(1, "#40961", "npc_x", 1.0f)); // removed
    CHECK(rules.set(9, "PLAYER", "*", 0.25f) && rules.size() == 3);            // same keys: replaced
    CHECK(rules.factor("player", "", "npc_x", "") == 0.25f);
    CHECK(rules.set(9, "player", "*", 1.0f) && rules.size() == 2);             // factor 1 removes
    CHECK(!rules.set(9, "", "*", 1.0f) && !rules.set(9, "a", nullptr, 1.0f) && !rules.set(9, "a", "*", -1.0f));
    CHECK(!rules.set(9, std::string(64, 'a').c_str(), "*", 2.0f) && !rules.set(9, "a", "*", std::nanf("")));
    CHECK(rules.set(8, "player", "*", 0.0f) && rules.factor("player", "", "npc_x", "") == 0.0f);
    rules.clear(9);
    CHECK(rules.size() == 1);
    rules.clear(8);

    DamageFilters filters;
    CHECK(!filters.add(0, add_one, nullptr) && !filters.add(3, nullptr, nullptr));
    CHECK(filters.add(3, add_one, nullptr) && filters.size() == 1);

    // process_damage on fake entities with the profile's field offsets.
    const EntityLayout* layout = entity_layout_for("vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd");
    CHECK(layout != nullptr);
    if (!layout) return;
    alignas(4) unsigned char victim[0x300] = {}, attacker[0x300] = {}, weapon[0x300] = {};
    auto set_names = [&](unsigned char* e, const char* cls, const char* name) {
        std::memcpy(e + layout->classname_offset, &cls, 4); std::memcpy(e + layout->name_offset, &name, 4);
    };
    set_names(victim, "player", "");
    set_names(attacker, "npc_VVampire", "thug_1");
    set_names(weapon, "weapon_fists", "");
    alignas(4) unsigned char info[damage_info_size] = {};
    void* a = attacker; void* w = weapon; float amount = 10.0f; std::uint32_t bits = 4;
    std::memcpy(info + damage_attacker, &a, 4); std::memcpy(info + damage_inflictor, &w, 4);
    std::memcpy(info + damage_amount, &amount, 4); std::memcpy(info + damage_type_bits, &bits, 4);
    rules.set(1, "player", "npc_VVampire", 0.5f);
    std::string report;
    CHECK(process_damage(victim, info, *layout, rules, filters, report));       // 10 * 0.5 + 1
    float after = 0; std::memcpy(&after, info + damage_amount, 4);
    CHECK(after == 6.0f && seen_filter_owner == 3);
    CHECK(report == std::string("player\0\0npc_VVampire\0thug_1\0weapon_fists\0\0" "6\0" "10\0" "4", 48));
    // Nothing to change: the info is left alone.
    rules.clear(1); filters.remove_owner(3);
    amount = 7.5f; std::memcpy(info + damage_amount, &amount, 4);
    CHECK(!process_damage(victim, info, *layout, rules, filters, report));
    std::memcpy(&after, info + damage_amount, 4);
    CHECK(after == 7.5f && report.find("7.5") != std::string::npos);
    // Filters cannot make damage negative or NaN.
    filters.add(4, make_negative, nullptr);
    CHECK(process_damage(victim, info, *layout, rules, filters, report));
    std::memcpy(&after, info + damage_amount, 4);
    CHECK(after == 0.0f);
    // An attacker pointer that cannot be read gives empty names, not a crash.
    void* bad = reinterpret_cast<void*>(0x10);
    std::memcpy(info + damage_attacker, &bad, 4);
    std::memcpy(info + damage_amount, &amount, 4);
    CHECK(process_damage(victim, info, *layout, rules, filters, report) && report.compare(0, 10, std::string("player\0\0\0\0", 10)) == 0);
    // 0.7.1: damage_position, damage_force and handles are passed to damage filters.
    filters.remove_owner(4);
    float in_pos[3] = {12.5f, -34.0f, 56.25f}, in_force[3] = {100.0f, 200.0f, -50.0f};
    std::memcpy(info + damage_attacker, &a, 4);
    std::memcpy(info + damage_position, in_pos, sizeof(in_pos));
    std::memcpy(info + damage_force, in_force, sizeof(in_force));
    struct SeenDamage { uint32_t size = 0; float pos[3] = {}, force[3] = {}; uint32_t vh = 0, ah = 0; } seen_vec;
    filters.add(5, [](BLSE_Damage* d, void* u) {
        auto* s = static_cast<SeenDamage*>(u);
        s->size = d->struct_size;
        std::memcpy(s->pos, d->damage_position, sizeof(s->pos));
        std::memcpy(s->force, d->damage_force, sizeof(s->force));
        s->vh = d->victim_handle;
        s->ah = d->attacker_handle;
    }, &seen_vec);
    CHECK(!process_damage(victim, info, *layout, rules, filters, report));
    CHECK(seen_vec.size == sizeof(BLSE_Damage) &&
          seen_vec.pos[0] == 12.5f && seen_vec.pos[1] == -34.0f && seen_vec.pos[2] == 56.25f &&
          seen_vec.force[0] == 100.0f && seen_vec.force[1] == 200.0f && seen_vec.force[2] == -50.0f &&
          seen_vec.vh == BLSE_NO_ENTITY && seen_vec.ah == BLSE_NO_ENTITY);
    // Non-finite position/force components are sanitized to 0.
    const float nan_val = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(info + damage_position, &nan_val, sizeof(nan_val));
    std::memcpy(info + damage_force + 4, &nan_val, sizeof(nan_val));
    CHECK(!process_damage(victim, info, *layout, rules, filters, report));
    CHECK(seen_vec.pos[0] == 0.0f && seen_vec.pos[1] == -34.0f && seen_vec.force[0] == 100.0f && seen_vec.force[1] == 0.0f);
    filters.remove_owner(5);
}

// ---------------------------------------------------------------- stats
static void test_stats() {
    SECTION("stats");
    // Scope-trace stack: innermost entry last; read_cause lists innermost first.
    ScopeEntry stack[4] = {{"CGameRules::Think", "", ""}, {"CBaseCombatCharacter::Feed", "", ""},
                           {"CBaseCombatCharacter::IncBloodPool", "", ""}, {nullptr, nullptr, nullptr}};
    stack[2].entity = "Jack";
    int depth = 3;
    std::string cause, entity;
    read_cause(stack, &depth, 2, cause, entity);
    CHECK(cause == "CBaseCombatCharacter::IncBloodPool < CBaseCombatCharacter::Feed" && entity == "Jack");
    read_cause(stack, &depth, 8, cause, entity);
    CHECK(cause == "CBaseCombatCharacter::IncBloodPool < CBaseCombatCharacter::Feed < CGameRules::Think");
    depth = 4;                                                  // a null name is skipped, not a crash
    read_cause(stack, &depth, 2, cause, entity);
    CHECK(cause == "CBaseCombatCharacter::IncBloodPool" && entity.empty());
    depth = 0;
    read_cause(stack, &depth, 4, cause, entity);
    CHECK(cause.empty() && entity.empty());
    depth = -5;
    read_cause(stack, &depth, 4, cause, entity);
    CHECK(cause.empty());
    read_cause(nullptr, &depth, 4, cause, entity);
    CHECK(cause.empty());
    depth = 2;
    read_cause(reinterpret_cast<const ScopeEntry*>(0x10), &depth, 4, cause, entity);  // unreadable: empty
    CHECK(cause.empty());

    // CVStatList_t view: +0 owner (entity index at +0x1c), +4 count, +8 -> pointer to the values.
    int values[3] = {5, 10, 7};
    int* values_ptr = values;
    alignas(4) unsigned char owner[0x40] = {};
    int index = 1;
    std::memcpy(owner + 0x1c, &index, 4);
    struct { void* owner; int count; int** values; } list = {owner, 3, &values_ptr};
    int v = 0;
    CHECK(read_stat(&list, 1, v) && v == 10 && read_stat(&list, 2, v) && v == 7);
    CHECK(!read_stat(&list, 3, v) && !read_stat(&list, -1, v) && !read_stat(nullptr, 0, v));
    CHECK(stat_owner_index(&list) == 1 && stat_owner_index(nullptr) == -1);
    struct { void* owner; int count; int** values; } broken = {reinterpret_cast<void*>(0x10), 3, reinterpret_cast<int**>(0x20)};
    CHECK(!read_stat(&broken, 0, v) && stat_owner_index(&broken) == -1);

    // Stat names: +0xc -> info list {?, count, entries}, entries 0x13c bytes with the name pointer at +0x18.
    static unsigned char entries[3 * 0x13c] = {};
    const char* names[3] = {"Attrib_Order", "Strength", nullptr};
    for (int i = 0; i < 3; ++i) std::memcpy(entries + i * 0x13c + 0x18, &names[i], 4);
    struct { void* vtable; int count; unsigned char* entries; } info = {nullptr, 3, entries};
    struct { void* owner; int count; int** values; void* info; } named = {owner, 3, &values_ptr, &info};
    char name[64];
    CHECK(read_stat_name(&named, 1, name) && std::strcmp(name, "Strength") == 0);
    CHECK(!read_stat_name(&named, 2, name) && name[0] == 0);       // null name
    CHECK(!read_stat_name(&named, 3, name) && !read_stat_name(&named, -1, name) && !read_stat_name(nullptr, 0, name));
    struct { void* owner; int count; int** values; void* info; } no_info = {owner, 3, &values_ptr, reinterpret_cast<void*>(0x10)};
    CHECK(!read_stat_name(&no_info, 0, name));
    static char long_name[100];
    std::memset(long_name, 'a', 99);
    const char* long_ptr = long_name;
    std::memcpy(entries + 2 * 0x13c + 0x18, &long_ptr, 4);
    CHECK(read_stat_name(&named, 2, name) && std::strlen(name) == 63);

    // Discipline events from the ActiveDisciplines stats.
    {
        const char* topic = nullptr; std::string d; int level = 0;
        CHECK(discipline_event("active_potence", 0, 2, topic, d, level) && !std::strcmp(topic, BLSE_MSG_DISCIPLINE_ACTIVATED) && d == "potence" && level == 2);
        CHECK(discipline_event("active_blood_healing", 3, 0, topic, d, level) && !std::strcmp(topic, BLSE_MSG_DISCIPLINE_ENDED) && d == "blood_healing" && level == 3);
        CHECK(!discipline_event("active_potence", 2, 3, topic, d, level));   // level change while active
        CHECK(!discipline_event("active_potence", 0, 0, topic, d, level) && !discipline_event("potence", 0, 2, topic, d, level));
        CHECK(!discipline_event("active_", 0, 1, topic, d, level) && !discipline_event(nullptr, 0, 1, topic, d, level));
    }
    // Initialization filter: only the innermost entry counts, and only an exact match.
    ScopeEntry init_stack[2] = {{"CVStatList_t::Bind", "", ""}, {"CVStatList_t::Init", "", ""}};
    depth = 2;
    CHECK(innermost_is(init_stack, &depth, "CVStatList_t::Init"));
    depth = 1;
    CHECK(!innermost_is(init_stack, &depth, "CVStatList_t::Init"));
    CHECK(!innermost_is(init_stack, &depth, "CVStatList_t::Bin") && innermost_is(init_stack, &depth, "CVStatList_t::Bind"));
    depth = 0;
    CHECK(!innermost_is(init_stack, &depth, "CVStatList_t::Bind") && !innermost_is(nullptr, &depth, "x"));
    depth = 1;
    CHECK(!innermost_is(reinterpret_cast<const ScopeEntry*>(0x10), &depth, "x"));
}

// ---------------------------------------------------------------- inline hook + entity outputs
typedef int (__cdecl* IntFn)();
static InlineHook test_hook;
static int __cdecl detour_plus_one() { return reinterpret_cast<IntFn>(test_hook.original())() + 1; }

struct FakeMap { const unsigned char* desc; int count; const char* class_name; const FakeMap* base; };
static FakeMap fake_base_map, fake_map;
static const void* __fastcall fake_get_map(const void*, void*) { return &fake_map; }

static void test_entity_outputs() {
    SECTION("inline hook + entity outputs");
    // A function with the same prologue as FireOutput: sub esp,1Ch; push ebx; push ebp; push esi; ...; return 42
    const unsigned char body[] = {0x83, 0xEC, 0x1C, 0x53, 0x55, 0x56, 0x5E, 0x5D, 0x5B, 0x83, 0xC4, 0x1C, 0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3};
    auto* code = static_cast<unsigned char*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    std::memcpy(code, body, sizeof(body));
    CHECK(reinterpret_cast<IntFn>(code)() == 42);
    const unsigned char wrong[] = {0x83, 0xEC, 0x20, 0x53, 0x55, 0x56};
    InlineHook other;
    CHECK(other.install(code, wrong, 6, reinterpret_cast<void*>(detour_plus_one)) == HookResult::bytes_differ && code[2] == 0x1C);
    CHECK(other.install(code, body, 4, reinterpret_cast<void*>(detour_plus_one)) == HookResult::bad_arguments); // shorter than a jmp
    CHECK(test_hook.install(code, body, 6, reinterpret_cast<void*>(detour_plus_one)) == HookResult::installed);
    CHECK(code[0] == 0xE9 && reinterpret_cast<IntFn>(code)() == 43);   // detour runs and calls the original
    CHECK(test_hook.install(code, body, 6, reinterpret_cast<void*>(detour_plus_one)) == HookResult::already_installed);
    CHECK(reinterpret_cast<IntFn>(code)() == 43);
    // prerelease-a: hooks reinstalled after an engine restart look at the code, not at the address.
    CHECK(jumps_to(code, reinterpret_cast<void*>(detour_plus_one)) && !jumps_to(code, reinterpret_cast<void*>(fake_get_map)));
    CHECK(!jumps_to(body, reinterpret_cast<void*>(detour_plus_one)) && !jumps_to(nullptr, code));
    CHECK(!jumps_to(reinterpret_cast<const void*>(0x10), code)); // unreadable: no crash

    // prerelease-a: a hook whose code was replaced (its DLL loaded again) is not written back on
    // uninstall; only its patch record goes. A record knows the module it was made in.
    {
        auto* again = static_cast<unsigned char*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        std::memcpy(again, body, sizeof(body));
        InlineHook h;
        CHECK(h.install(again, body, 6, reinterpret_cast<void*>(detour_plus_one)) == HookResult::installed && h.in_place());
        std::memcpy(again, body, sizeof(body));               // "loaded again": the original bytes are back
        again[6] = 0xCC;                                       // and something else after them
        CHECK(!h.in_place() && !h.uninstall() && again[6] == 0xCC && !patch_registry().overlapping(reinterpret_cast<std::uintptr_t>(again), 6));
        CHECK(h.install(again, body, 6, reinterpret_cast<void*>(detour_plus_one)) == HookResult::installed && h.in_place());
        CHECK(h.uninstall() && !h.in_place() && std::memcmp(again, body, 6) == 0);
        CHECK(h.install(again, body, 6, reinterpret_cast<void*>(detour_plus_one)) == HookResult::installed);
        again[5] = 0xCC; // another patch changed the stolen tail, leaving our jump intact
        CHECK(!h.uninstall() && again[0] == 0xE9 && again[5] == 0xCC);
        static int marker = 0;
        Patch p;
        p.address = reinterpret_cast<std::uintptr_t>(&marker);
        p.size = sizeof(marker);
        p.owner = 0x5151;
        p.label = "test";
        CHECK(patch_registry().claim(p));
        const Patch* rec = patch_registry().overlapping(p.address, 1);
        CHECK(rec && rec->module == reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) && patch_module_unchanged(*rec));
        if (rec) {
            Patch other = *rec;
            other.module_stamp ^= 1;                           // another DLL at the same base
            CHECK(!patch_module_unchanged(other));
            other = *rec;
            other.module += 0x10000;                           // the address is now inside another module's image
            CHECK(!patch_module_unchanged(other));
        }
        p.address = reinterpret_cast<std::uintptr_t>(again);   // not in any module
        CHECK(!patch_module_unchanged(p));
        CHECK(patch_registry().release(reinterpret_cast<std::uintptr_t>(&marker), 0x5151));
        {
            // Review: a DLL loaded again at the same address keeps its base and header; its patches are
            // forgotten because their bytes are gone (the original back, or the written bytes missing).
            static unsigned char code[3][4] = {{1, 2, 3, 4}, {5, 6, 7, 8}, {9, 9, 9, 9}};
            PatchRegistry r;
            Patch back; back.address = reinterpret_cast<std::uintptr_t>(code[0]); back.size = 4; back.owner = 1;
            back.original.assign(code[0], code[0] + 4);                     // the original is there again
            Patch kept = back; kept.address = reinterpret_cast<std::uintptr_t>(code[1]); kept.original = {0, 0, 0, 0};
            kept.patched.assign(code[1], code[1] + 4);                      // still the patch
            Patch lost = back; lost.address = reinterpret_cast<std::uintptr_t>(code[2]); lost.original.clear();
            lost.patched = {0xE8, 0, 0, 0};                                 // what was written is not there
            CHECK(r.claim(back) && r.claim(kept) && r.claim(lost) && r.size() == 3);
            CHECK(r.forget_unloaded() == 2 && r.size() == 1 && r.overlapping(kept.address, 1));
        }
        {
            // fix-reload: was a DLL loaded again at an engine restart? Another address (or none), or a
            // patch in it with its original bytes back (the same address).
            static unsigned char slots[4][4] = {{1, 2, 3, 4}, {5, 6, 7, 8}, {1, 1, 1, 1}, {7, 7, 7, 7}};
            const auto exe = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
            PatchRegistry r;
            Patch hook; hook.address = reinterpret_cast<std::uintptr_t>(slots[0]); hook.size = 4; hook.owner = 1;
            hook.original = {9, 9, 9, 9};                                   // the code is still the patch
            CHECK(r.claim(hook));
            CHECK(!r.module_loaded_again(exe, exe) && r.module_loaded_again(exe, exe + 0x10000) && r.module_loaded_again(exe, 0));
            CHECK(!r.module_loaded_again(0, exe) && !r.module_loaded_again(0, 0));
            std::memset(slots[0], 9, 4);                                     // the same address, the original back
            CHECK(r.module_loaded_again(exe, exe) && !r.module_loaded_again(exe + 0x10000, exe + 0x10000));
            // audit5 finding 10: a pointer patch another mod chained over is kept; the original back drops it.
            Patch ptr = hook; ptr.address = reinterpret_cast<std::uintptr_t>(slots[1]); ptr.kind = PatchKind::pointer;
            ptr.original = {0xA, 0xB, 0xC, 0xD}; ptr.patched.assign(slots[1], slots[1] + 4);
            Patch legacy = ptr; legacy.address = reinterpret_cast<std::uintptr_t>(slots[2]); legacy.original.clear();
            legacy.patched = {2, 2, 2, 2};                                  // no original known: the old rule
            CHECK(r.claim(ptr) && r.claim(legacy) && r.size() == 3);
            std::memset(slots[1], 0x77, 4);                                  // another mod's pointer, chaining to ours
            CHECK(r.forget_unloaded() == 2 && r.size() == 1 && r.overlapping(ptr.address, 1));
            const unsigned char back[4] = {0xA, 0xB, 0xC, 0xD};
            std::memcpy(slots[1], back, 4);
            CHECK(r.forget_unloaded() == 1 && r.size() == 0);
            // forget_moved: only records outside the module they were made in; bytes do not count.
            auto* heap = static_cast<unsigned char*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
            Patch same = hook; same.address = reinterpret_cast<std::uintptr_t>(slots[3]); same.original.assign(slots[3], slots[3] + 4);
            Patch gone = hook; gone.address = reinterpret_cast<std::uintptr_t>(heap);
            CHECK(heap && r.claim(same) && r.claim(gone) && r.forget_moved() == 1 && r.size() == 1 && r.overlapping(same.address, 1));
            CHECK(r.module_loaded_again(exe, exe)); // kept for the restart's check
            if (heap) VirtualFree(heap, 0, MEM_RELEASE);
        }
    }

    // Output name lookup through GetDataDescMap (vtable slot) and the base-class chain.
    const EntityLayout* layout = entity_layout_for("vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd");
    CHECK(layout && layout->datadesc_slot == 82 && !entity_layout_for("unknown") && !entity_layout_for(nullptr));
    if (!layout) return;
    unsigned char base_desc[2 * 0x2c] = {}, own_desc[0x2c] = {};
    auto set_desc = [](unsigned char* d, int offset, unsigned short flags, const char* external) {
        std::memcpy(d + 0x08, &offset, 4); std::memcpy(d + 0x12, &flags, 2); std::memcpy(d + 0x14, &external, 4);
    };
    set_desc(base_desc, 0x100, 0x02, "NotAnOutput");                    // same offset, but not an output field
    set_desc(base_desc + 0x2c, 0x100, 0x16, "OnDeath");
    set_desc(own_desc, 0x180, 0x16, "OnOpen");
    fake_base_map = {base_desc, 2, "CBase", nullptr};
    fake_map = {own_desc, 1, "CDerived", &fake_base_map};
    void* vtable[83] = {};
    vtable[82] = reinterpret_cast<void*>(fake_get_map);
    alignas(4) unsigned char entity[0x300] = {};
    void** vt_ptr = vtable;
    std::memcpy(entity, &vt_ptr, 4);
    const char* cls = "npc_vhuman"; const char* name = "guard_1";
    std::memcpy(entity + layout->classname_offset, &cls, 4);
    std::memcpy(entity + layout->name_offset, &name, 4);
    const void* any_begin = nullptr; const void* any_end = reinterpret_cast<const void*>(~static_cast<std::uintptr_t>(0));
    CHECK(!std::strcmp(find_output_name(entity, entity + 0x100, *layout, any_begin, any_end), "OnDeath"));   // from the base map
    CHECK(!std::strcmp(find_output_name(entity, entity + 0x180, *layout, any_begin, any_end), "OnOpen"));
    CHECK(!find_output_name(entity, entity + 0x104, *layout, any_begin, any_end));   // no such field
    CHECK(!find_output_name(entity, entity + 0x100, *layout, any_begin, any_begin)); // method outside game code: never called
    CHECK(!find_output_name(nullptr, entity, *layout, any_begin, any_end));
    alignas(4) unsigned char broken[0x300] = {};
    void* bad_vtable = reinterpret_cast<void*>(0x10);
    std::memcpy(broken, &bad_vtable, 4);
    CHECK(!find_output_name(broken, broken + 0x100, *layout, any_begin, any_end));  // a fault is contained

    const std::string p = output_payload("OnDeath", entity, nullptr, *layout);
    CHECK(p == std::string("OnDeath\0npc_vhuman\0guard_1\0\0", 28));
    const std::string q = output_payload("", broken, entity, *layout);              // unreadable names become empty
    CHECK(q == std::string("\0\0\0npc_vhuman\0guard_1", 21));
}

// ---------------------------------------------------------------- plugin manager
static int plugin_logs = 0;
static std::vector<std::string> plugin_lines;
static void __cdecl count_log(const char* m) { if (m) { ++plugin_logs; plugin_lines.push_back(m); } }
static std::wstring dir_of_exe() {
    wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s(p); return s.substr(0, s.find_last_of(L"\\/") + 1);
}
static int raise_and_see(DWORD code) { // 1 = the guard caught it, 2 = it passed through, 0 = neither
    Fault f;
    static DWORD raised;
    raised = code;
    auto raise = [] { RaiseException(raised, 0, 0, nullptr); };
    __try {
        return guarded(raise, f) ? 0 : 1;
    } __except (GetExceptionCode() == code ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return 2;
    }
}
// A crash inside nested BLSE scopes, as if game or Python code called from a plugin crashed.
static void crash_inside_scopes(const char*, const void*, std::size_t, void*) {
    InternalsScope internals;
    *static_cast<volatile int*>(nullptr) = 1;
}
static bool reserved_code_passes() {
    Fault f;
    auto raise = [] { RaiseException(uncaught_test_exception, 0, 0, nullptr); };
    __try {
        guarded(raise, f);
    } __except (GetExceptionCode() == uncaught_test_exception ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return true;
    }
    return false;
}
static bool has_line(const char* a, const char* b) {
    for (auto& l : plugin_lines) if (l.find(a) != std::string::npos && l.find(b) != std::string::npos) return true;
    return false;
}
// The one table that ends a plugin's registrations (declined, crashed, shutdown).
static void test_cleanup_plan() {
    SECTION("plugin cleanup table");
    const auto plan = PluginManager::cleanup_plan();
    CHECK(plan.size() >= 20);
    std::vector<std::string> kept_on_crash;
    bool every_step_on_decline = true, reasons_match = true, named = true;
    for (const auto& step : plan) {
        named = named && step.what && *step.what;
        // Declining unloads the DLL: nothing of the plugin may be left.
        every_step_on_decline = every_step_on_decline && (step.endings & PluginManager::ending_declined);
        // A step either runs or says why not, for both other endings.
        const bool on_crash = (step.endings & PluginManager::ending_crashed) != 0;
        const bool at_shutdown = (step.endings & PluginManager::ending_shutdown) != 0;
        reasons_match = reasons_match && (on_crash == (step.kept_on_crash == nullptr)) &&
                        (at_shutdown == (step.kept_at_shutdown == nullptr));
        if (step.kept_on_crash && *step.kept_on_crash) kept_on_crash.push_back(step.what);
        else if (!on_crash) reasons_match = false; // an empty reason
        if (!at_shutdown && !(step.kept_at_shutdown && *step.kept_at_shutdown)) reasons_match = false;
    }
    CHECK(named && every_step_on_decline && reasons_match);
    // What a crash keeps is a decision: changing this list needs a reason in the table.
    const std::vector<std::string> expected = {"item classes", "outfits", "trampoline records", "game patches", "queued tasks"};
    CHECK(kept_on_crash == expected);
}

static void test_plugin_manager() {
    SECTION("plugin manager");
    const std::wstring d = dir_of_exe();
    MessageBus bus;
    PluginManager m(bus, count_log, {"0.2.0", nullptr});
    CHECK(m.load(L"relative.dll") == LoadResult::invalid_path);
    CHECK(m.load(L"C:\\this-file-should-not-exist-blse.dll") == LoadResult::open_failed);
    const std::size_t clan_entries = chargen_clan_entries();
    CHECK(m.load(d + L"reject_plugin.dll") == LoadResult::rejected);
    CHECK(bus.subscriber_count("test.message") == 0); // a rejected plugin's subscription is removed
    CHECK(chargen_clan_entries() == clan_entries);    // audit-core: and its clan rule and filter (the filter record is freed)
    CHECK(m.load(d + L"no_entry_plugin.dll") == LoadResult::entry_missing);
    CHECK(m.load(d + L"hello_plugin.dll") == LoadResult::loaded && plugin_logs == 1);
    CHECK(plugin_lines.back() == "[hello_plugin] Example plugin initialized");                 // attributed while loading
    CHECK(PluginManager::plugin_name(current_owner()) == nullptr && current_owner() == 0);      // scope ended
    CHECK(m.load(d + L"HELLO_PLUGIN.DLL") == LoadResult::already_loaded && plugin_logs == 1);
    CHECK(m.load(d + L"receiver_plugin.dll") == LoadResult::loaded);
    CHECK(m.load(d + L"sender_plugin.dll") == LoadResult::loaded && plugin_logs == 2); // receiver logged receipt
    CHECK(plugin_lines.back().rfind("[receiver_plugin] ", 0) == 0);                            // attributed in a callback
    CHECK(m.load(d + L"legacy_plugin.dll") == LoadResult::loaded && plugin_logs == 3);
    CHECK(m.load(d + L"c_plugin.dll") == LoadResult::loaded && plugin_logs == 4);
    CHECK(m.load(d + L"info_plugin.dll") == LoadResult::loaded && plugin_logs == 5);
    CHECK(m.loaded_count() == 6);
    // save data through the host API
    typedef int (__cdecl* ResultFn)();
    CHECK(m.load(d + L"save_plugin.dll") == LoadResult::loaded); // no store: calls fail cleanly
    auto result = reinterpret_cast<ResultFn>(GetProcAddress(GetModuleHandleW(L"save_plugin.dll"), "save_plugin_result"));
    CHECK(result && result() == 2);
    struct MemoryStore : SaveStore {
        std::map<std::string, std::string> values;
        bool set(const char* key, const void* data, std::size_t size) override {
            if (!valid_save_key(key) || (!data && size)) return false;
            if (!data) values.erase(key); else values[key].assign(static_cast<const char*>(data), size);
            return true;
        }
        bool get(const char* key, std::string& out) override {
            auto it = values.find(key ? key : ""); if (it == values.end()) return false; out = it->second; return true;
        }
    } memory;
    {
        MessageBus bus2;
        PluginManager with_store(bus2, count_log, {"0.3.0", nullptr}, &memory);
        CHECK(with_store.load(d + L"save_plugin.dll") == LoadResult::loaded);
        CHECK(result && result() == 1 && memory.values.count("fixture.kept") && !memory.values.count("fixture.a"));
    }
    // console commands through the host API
    CHECK(m.load(d + L"command_plugin.dll") == LoadResult::rejected); // no console: add_command fails, plugin declines
    {
        MessageBus bus3;
        ConsoleRegistry reg(GetCurrentThreadId(), count_log);
        FakeConsole engine;
        reg.attach(&engine);
        PluginManager with_console(bus3, count_log, {"0.4.0", nullptr}, nullptr, &reg);
        CHECK(with_console.load(d + L"command_plugin.dll") == LoadResult::loaded && engine.list.size() == 1);
        typedef const char* (__cdecl* LastFn)();
        auto last = reinterpret_cast<LastFn>(GetProcAddress(GetModuleHandleW(L"command_plugin.dll"), "command_plugin_last"));
        engine.argv_store = {"fixture_echo", "hi"};
        engine.args = "hi there";
        engine_dispatch(engine.list[0]);
        CHECK(last && std::string(last()) == "2|fixture_echo|hi|hi there|user");
        CHECK(engine.printed == "fixture_echo ran\n");
        reg.attach(nullptr);
    }
    // python_exec / python_eval through the host API
    CHECK(m.load(d + L"python_plugin.dll") == LoadResult::loaded);              // no Python host: fails cleanly
    typedef int (__cdecl* PyResultFn)();
    auto py_result = reinterpret_cast<PyResultFn>(GetProcAddress(GetModuleHandleW(L"python_plugin.dll"), "python_plugin_result"));
    CHECK(py_result && py_result() == 2);
    {
        fake::reset();
        py::Api api = fake::api();
        MessageBus bus5;
        PythonModule mod(api, bus5, {"b0.5.2", nullptr}, count_log);
        CHECK(mod.install());
        PluginManager with_python(bus5, count_log, {"b0.5.2", nullptr}, nullptr, nullptr, &mod);
        CHECK(with_python.load(d + L"python_plugin.dll") == LoadResult::loaded && py_result() == 1);
    }
    fake::reset();
    // Python functions through the host API
    {
        MessageBus b;
        PluginManager no_python(b, count_log, {"b0.5.7", nullptr});
        CHECK(no_python.load(d + L"pyfunc_plugin.dll") == LoadResult::rejected);  // no Python: declines
    }
    for (int round = 0; round < 2; ++round) {
        fake::reset();
        py::Api api = fake::api();
        MessageBus b;
        PythonModule mod(api, b, {"b0.5.7", nullptr}, count_log);
        CHECK(mod.install());
        PluginManager pm(b, count_log, {"b0.5.7", nullptr}, nullptr, nullptr, &mod);
        CHECK(pm.load(d + L"pyfunc_plugin.dll") == LoadResult::loaded && mod.function_count() == 5);
        if (round == 0) {
            Object* r = call_native(native_function("fixture_add"), {fake::integer(40), fake::integer(2)});
            CHECK(as_int(r) == 42 && plugin_lines.back() == "[pyfunc_plugin] add called"); py::decref(r);
            r = call_native(native_function("fixture_upper"), {fake::str("jack")});
            CHECK(r && fake::as(r)->s == "JACK"); py::decref(r);
            r = call_native(native_function("fixture_add"), {fake::str("x")});
            CHECK(!r && fake::error_message == "fixture_add: expects two ints"); fake::ErrClear();
            r = call_native(native_function("fixture_fail"), {});
            CHECK(!r && fake::error_message == "fixture_fail: deliberate failure"); fake::ErrClear();
            Object* add = native_function("fixture_add");
            py::incref(add);
            r = call_native(native_function("fixture_crash"), {});    // crash: RuntimeError, plugin disabled
            CHECK(!r && fake::error == fake::p_runtime_error && fake::error_message.find("crashed") != std::string::npos); fake::ErrClear();
            CHECK(pm.crashed_count() == 1 && mod.function_count() == 0);
            CHECK(has_line("crashed in its Python function 'fixture_crash': access violation", "writing 0x00000000"));
            r = call_native(add, {fake::integer(1), fake::integer(2)});     // kept references raise, never call in
            CHECK(!r && fake::error_message.find("not available") != std::string::npos); fake::ErrClear();
            py::decref(add);
        } else {
            Object* r = call_native(native_function("fixture_bad"), {});  // invalid result string: contained too
            CHECK(!r && fake::error == fake::p_runtime_error && pm.crashed_count() == 1); fake::ErrClear();
            CHECK(has_line("crashed in its Python function 'fixture_bad': access violation", "reading 0x00000010"));
        }
    }
    fake::reset();
    // damage filters through the host API
    {
        MessageBus bus6;
        DamageFilters filters;
        PluginManager with_damage(bus6, count_log, {"b0.5.3", nullptr});
        CHECK(with_damage.load(d + L"damage_plugin.dll") == LoadResult::rejected);  // no filters available: declines
        with_damage.set_damage_filters(&filters);
        CHECK(with_damage.load(d + L"damage_plugin.dll") == LoadResult::loaded && filters.size() == 1);
        BLSE_Damage dmg = {sizeof(BLSE_Damage), 5.0f, 5.0f, 0, "player", "", "npc_VCop", "", "", ""};
        filters.run(dmg);
        CHECK(dmg.damage == 10.0f && plugin_lines.back() == "[damage_plugin] filter ran");
        BLSE_Damage other = {sizeof(BLSE_Damage), 5.0f, 5.0f, 0, "npc_VCop", "", "player", "", "", ""};
        filters.run(other);
        CHECK(other.damage == 5.0f);
    }
    // The savenotes example mod, end to end (commands + save data + game_loaded).
    {
        MessageBus bus4;
        ConsoleRegistry reg(GetCurrentThreadId(), count_log);
        FakeConsole engine;
        reg.attach(&engine);
        memory.values.clear();
        PluginManager mods(bus4, count_log, {"0.4.0", nullptr}, &memory, &reg);
        CHECK(mods.load(d + L"savenotes_plugin.dll") == LoadResult::loaded && engine.list.size() == 4);
        CHECK(plugin_lines.back().rfind("[savenotes_plugin] ready", 0) == 0);
        auto run = [&](const char* name, std::vector<std::string> argv, const char* args) {
            engine.printed.clear();
            engine.argv_store = std::move(argv);
            engine.args = args;
            for (auto* c : engine.list) if (!std::strcmp(c->name, name)) engine_dispatch(c);
            return engine.printed;
        };
        CHECK(run("savenotes_list", {"savenotes_list"}, "") == "savenotes: no notes in this save\n");
        CHECK(run("savenotes_add", {"savenotes_add"}, "") == "usage: savenotes_add <text>\n");
        CHECK(run("savenotes_add", {"savenotes_add", "\"find", "Jack\""}, "\"find Jack\"").find("note 1 added") != std::string::npos);
        CHECK(run("savenotes_add", {"savenotes_add", "buy", "blood"}, "buy blood  ").find("note 2 added") != std::string::npos);
        CHECK(memory.values["savenotes.notes"] == "find Jack\nbuy blood");
        CHECK(run("savenotes_list", {"savenotes_list"}, "") == "  1. find Jack\n  2. buy blood\n");
        bus4.publish(BLSE_MSG_GAME_LOADED, "sp_tutorial_1", 13);
        CHECK(engine.printed.find("has 2 note(s)") != std::string::npos);
        CHECK(run("savenotes_remove", {"savenotes_remove", "3"}, "3").rfind("usage:", 0) == 0);
        CHECK(run("savenotes_remove", {"savenotes_remove", "1x"}, "1x").rfind("usage:", 0) == 0);
        CHECK(run("savenotes_remove", {"savenotes_remove", "1"}, "1") == "savenotes: note removed\n" && memory.values["savenotes.notes"] == "buy blood");
        CHECK(run("savenotes_clear", {"savenotes_clear"}, "") == "savenotes: all notes removed\n" && !memory.values.count("savenotes.notes"));
        engine.printed.clear();
        bus4.publish(BLSE_MSG_GAME_LOADED, "x", 1);
        CHECK(engine.printed.empty()); // nothing to report
        reg.attach(nullptr);
    }
    // Crash isolation: a crashing plugin is disabled, BLSE and the other subscribers carry on.
    {

        typedef int (__cdecl* CountFn)();
        MessageBus b;
        ConsoleRegistry reg(GetCurrentThreadId(), count_log);
        FakeConsole engine;
        reg.attach(&engine);
        DamageFilters filters;
        PluginManager pm(b, count_log, {"b0.5.6", nullptr}, nullptr, &reg);
        pm.set_damage_filters(&filters);
        CHECK(pm.load(d + L"crash_load_plugin.dll") == LoadResult::crashed && pm.crashed_count() == 1 && pm.loaded_count() == 0);
        CHECK(b.subscriber_count("test.count") == 0);                                      // its subscription is gone
        CHECK(has_line("plugin crash_load_plugin crashed in BLSE_PluginLoad: access violation", "executing 0x00000000"));
        CHECK(engine.printed.find("crash_load_plugin crashed") != std::string::npos);
        CHECK(pm.load(d + L"crash_load_plugin.dll") == LoadResult::already_loaded);       // not retried
        CHECK(pm.load(d + L"crash_plugin.dll") == LoadResult::loaded && pm.loaded_count() == 1);
        auto count = reinterpret_cast<CountFn>(GetProcAddress(GetModuleHandleW(L"crash_plugin.dll"), "crash_plugin_count"));
        CHECK(count && filters.size() == 1 && engine.list.size() == 1);
        int others = 0;
        b.subscribe(99, "test.crash", [](const char*, const void*, std::size_t, void* u) { ++*static_cast<int*>(u); }, &others);
        const int start = count ? count() : 0;
        b.publish("test.count", "x", 1);
        CHECK(count && count() == start + 1);
        CHECK(plugin_lines.back() == "[crash_plugin] count");                             // the kept host pointer still works
        CHECK(b.publish("test.crash", "x", 1));                                             // survives the crash...
        CHECK(others == 1 && pm.crashed_count() == 2);                                      // ...later subscribers still run
        CHECK(has_line("plugin crash_plugin crashed in its handler for 'test.crash': access violation", "writing 0x00000000 at crash_plugin.dll+0x"));
        b.publish("test.count", "x", 1);
        CHECK(count && count() == start + 1 && b.subscriber_count("test.count") == 0);     // disabled
        CHECK(filters.size() == 0);
        engine.printed.clear();
        engine.argv_store = {"fixture_crash"};
        engine_dispatch(engine.list[0]);
        CHECK(engine.printed.find("fixture_crash: not available") != std::string::npos);
        b.publish("test.crash", "x", 1);
        CHECK(others == 2 && pm.crashed_count() == 2);                                      // reported once
        reg.attach(nullptr);
    }
    {
        // A crash in a console command, then one in a damage filter (separate managers, same DLL).
        MessageBus b;
        ConsoleRegistry reg(GetCurrentThreadId(), count_log);
        FakeConsole engine;
        reg.attach(&engine);
        PluginManager pm(b, count_log, {"b0.5.6", nullptr}, nullptr, &reg);
        CHECK(pm.load(d + L"crash_plugin.dll") == LoadResult::loaded && engine.list.size() == 1);
        engine.argv_store = {"fixture_crash"};
        engine_dispatch(engine.list[0]);
        CHECK(pm.crashed_count() == 1 && b.subscriber_count("test.count") == 0);
        CHECK(has_line("crashed in its console command 'fixture_crash': access violation", "reading 0x00000000"));
        reg.attach(nullptr);
        MessageBus b2;
        DamageFilters filters;
        PluginManager pm2(b2, count_log, {"b0.5.6", nullptr});
        pm2.set_damage_filters(&filters);
        CHECK(pm2.load(d + L"crash_plugin.dll") == LoadResult::loaded && filters.size() == 1);
        BLSE_Damage dmg = {sizeof(BLSE_Damage), 5.0f, 5.0f, 0, "player", "", "", "", "", ""};
        filters.run(dmg);
        CHECK(pm2.crashed_count() == 1 && filters.size() == 0 && dmg.damage == 5.0f);
        CHECK(has_line("crashed in its damage filter: integer division by zero", "crash_plugin.dll+0x"));
        filters.run(dmg);                                                                   // nothing left to run
        CHECK(pm2.crashed_count() == 1);
    }
    // A crash that unwinds through BLSE's own scopes: their state is restored, not left open.
    {
        MessageBus b;
        PluginManager pm(b, count_log, {"b0.5.10", nullptr});
        CHECK(pm.load(d + L"crash_plugin.dll") == LoadResult::loaded);
        b.subscribe(99, "test.inner", crash_inside_scopes, nullptr);
        CHECK(b.publish("test.relay", "", 0) && pm.crashed_count() == 1);
        CHECK(has_line("crashed in its handler for 'test.relay'", "writing 0x00000000"));
        const char* topics[16];
        CHECK(!in_game_internals() && current_owner() == 0 && delivering_topics(topics, 16) == 0 && b.depth() == 0);
        int nested_ok = 0;
        b.subscribe(98, "test.after", [](const char*, const void*, std::size_t, void* u) { ++*static_cast<int*>(u); }, &nested_ok);
        CHECK(b.publish("test.after", "", 0) && nested_ok == 1);                           // the bus still works
    }
    // Guard details: a C++ exception leaving the plugin's code is its crash; describe_fault formats unknown addresses.
    {
        Fault f;
        bool caught = false, returned = true;
        try {
            static volatile bool do_throw = true;
            auto thrower = [] { if (do_throw) throw 5; };
            returned = guarded(thrower, f);
        } catch (int) { caught = true; }
        CHECK(!caught && !returned && f.code == cpp_exception_code);
        CHECK(reserved_code_passes()); // the reserved test code reaches outer handlers, like an unguarded crash
        CHECK(raise_and_see(0x40010006) == 2 && raise_and_see(0x406D1388) == 2);   // informational: not faults
        CHECK(raise_and_see(EXCEPTION_BREAKPOINT) == 1 && raise_and_see(0xC0000409) == 1);
        f.code = EXCEPTION_ACCESS_VIOLATION; f.address = reinterpret_cast<const void*>(0x10); f.access = 0; f.target = 0x20;
        char text[200];
        describe_fault(f, text, sizeof(text));
        CHECK(std::strstr(text, "access violation (0xc0000005) reading 0x00000020 at 0x") != nullptr);
        char tiny[8];
        describe_fault(f, tiny, sizeof(tiny));
        CHECK(std::strlen(tiny) == 7);
    }
    // load_directory: logs one line per DLL, skips ones already loaded
    const int before = plugin_logs;
    m.load_directory(d + L"plugin-dir");
    CHECK(plugin_logs > before);
}

// ---------------------------------------------------------------- game function recognition
static const char save_name[] = "CServerGameDLL::Save";
static void test_function_recognition() {
    SECTION("game function recognition");
    HMODULE self = GetModuleHandleW(nullptr);
    // A body that loads the scope-trace name, like the game's methods do (mov [x], offset name).
    static unsigned char body[32] = {0x83, 0xEC, 0x28, 0xC7, 0x05};
    const char* name = save_name;
    std::memcpy(body + 9, &name, 4);
    CHECK(mentions_string(body, sizeof(body), "CServerGameDLL::Save", self));
    CHECK(!mentions_string(body, sizeof(body), "CServerGameDLL::Restore", self));
    CHECK(!mentions_string(body, sizeof(body), "CServerGameDLL::Sav", self));       // exact match only
    CHECK(!mentions_string(body, 12, "CServerGameDLL::Save", self));                // outside the scanned length
    CHECK(!mentions_string(body, sizeof(body), "CServerGameDLL::Save", nullptr) && !mentions_string(nullptr, 8, "x", self));
    CHECK(!mentions_string(body, sizeof(body), "CServerGameDLL::Save", GetModuleHandleW(L"kernel32.dll"))); // must be in the module
    // Thunks: jmp rel32 chains are followed; unreadable code gives null.
    static unsigned char thunks[16] = {};
    thunks[0] = 0xE9;
    std::int32_t rel = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(thunks + 8) - reinterpret_cast<std::intptr_t>(thunks + 5));
    std::memcpy(thunks + 1, &rel, 4);
    thunks[8] = 0xE9;
    rel = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(body) - reinterpret_cast<std::intptr_t>(thunks + 13));
    std::memcpy(thunks + 9, &rel, 4);
    CHECK(follow_jumps(thunks) == body && follow_jumps(body) == body);
    CHECK(follow_jumps(reinterpret_cast<const void*>(0x10)) == nullptr);

    // engine.dll's ChangeLevel, analyzed build (0x108a50, loaded at its preferred base).
    unsigned char change[0x40] = {
        0xA1, 0xD0, 0xF1, 0x2A, 0x21, 0x3B, 0x05, 0x20, 0xF5, 0x38, 0x21, 0x74, 0x41, 0xA3, 0x20, 0xF5,
        0x38, 0x21, 0x8B, 0x44, 0x24, 0x08, 0x85, 0xC0, 0x75, 0x1B, 0x8B, 0x44, 0x24, 0x04, 0x50, 0x68,
        0xD0, 0xE4, 0x1A, 0x20, 0xE8, 0x97, 0x40, 0xF3, 0xFF, 0x50, 0xE8, 0x41, 0x52, 0xF2, 0xFF, 0x83,
        0xC4, 0x0C, 0xC2, 0x08, 0x00, 0x8B, 0x4C, 0x24, 0x04, 0x50, 0x51, 0x68, 0xBC, 0xE4, 0x1A, 0x20};
    ChangeLevelLayout layout;
    CHECK(change_level_layout(change, layout) && layout.frame == 0x212AF1D0 && layout.last == 0x2138F520 &&
          layout.text1 == 0x201AE4D0 && layout.text2 == 0x201AE4BC);
    unsigned char moved[0x40];
    std::memcpy(moved, change, sizeof(moved));
    moved[3] = 0x7A; moved[9] = 0x7A; moved[16] = 0x7A; moved[34] = 0x7A; moved[62] = 0x7A; // loaded elsewhere
    CHECK(change_level_layout(moved, layout) && layout.last == 0x217AF520);
    moved[16] = 0x38; // compares one variable, writes another
    CHECK(!change_level_layout(moved, layout));
    std::memcpy(moved, change, sizeof(moved));
    moved[0] = 0xE9; // another mod's jump at the entry
    CHECK(!change_level_layout(moved, layout) && !change_level_layout(nullptr, layout));
}

// ---------------------------------------------------------------- dialog
static void test_dialog() {
    SECTION("dialog");
    static unsigned char dialog[0x2848 + 0x228 * 4] = {};
    // File data: name, then the line table (count +0x104, entries +0x10c; 0x34 bytes per line).
    static unsigned char data[0x110] = {};
    strcpy_s(reinterpret_cast<char*>(data), sizeof(data), "dlg/main characters/jack_tutorial.dlg");
    static std::uint32_t entries[3][13] = {};
    static const char* const texts[] = {"What a scene, man!", "Who are you?", "Who are you, honey?"};
    entries[0][0] = 11; entries[0][1] = reinterpret_cast<std::uint32_t>(texts[0]);
    entries[1][0] = 12; entries[1][1] = reinterpret_cast<std::uint32_t>(texts[1]); entries[1][2] = reinterpret_cast<std::uint32_t>(texts[2]);
    entries[2][0] = 13; entries[2][1] = 0x10;                          // unreadable text pointer
    const int count = 3;
    std::memcpy(data + 0x104, &count, 4);
    const void* table = entries;
    std::memcpy(data + 0x10c, &table, 4);
    const void* data_ptr = data;
    std::memcpy(dialog + 8, &data_ptr, 4);
    const int line = 11, replies = 2, lines[2] = {12, 13};
    std::memcpy(dialog + 0x2830, &line, 4);
    std::memcpy(dialog + 0x2834, &replies, 4);
    std::memcpy(dialog + 0x2838, lines, 8);
    DialogView v;
    CHECK(read_dialog(dialog, v) && v.file == "dlg/main characters/jack_tutorial.dlg" && v.line == 11 && v.replies == 2);
    int l = 0;
    CHECK(read_reply(dialog, 0, l) && l == 12 && read_reply(dialog, 1, l) && l == 13);
    CHECK(!read_reply(dialog, -1, l) && !read_reply(dialog, 8, l) && !read_dialog(nullptr, v));
    std::string male, female;
    CHECK(read_line_text(dialog, 11, male, female) && male == "What a scene, man!" && female.empty());
    CHECK(read_line_text(dialog, 12, male, female) && male == "Who are you?" && female == "Who are you, honey?");
    CHECK(!read_line_text(dialog, 13, male, female) && male.empty());   // fault contained
    CHECK(!read_line_text(dialog, 99, male, female) && !read_line_text(dialog, 0, male, female));
    const int bogus = -5;
    std::memcpy(data + 0x104, &bogus, 4);
    CHECK(!read_line_text(dialog, 11, male, female));                   // implausible count
    std::memcpy(dialog + 0x2834, &bogus, 4);
    CHECK(read_dialog(dialog, v) && v.replies == 0);                    // implausible reply count
    std::memset(dialog + 8, 0, 4);
    CHECK(read_dialog(dialog, v) && v.file.empty() && !read_line_text(dialog, 11, male, female));
    CHECK(!read_dialog(reinterpret_cast<const void*>(0x10), v) && !read_reply(reinterpret_cast<const void*>(0x10), 0, l));
}
// ---------------------------------------------------------------- game entities and inventory
// A fake entity list: entries {entity, serial, ?} 4 bytes into the structure the global points to.
struct FakeEntity { unsigned char bytes[inventory_offset + inventory_slots * 4] = {}; };
static unsigned char fake_list[4 + 12 * max_entities];
static std::uintptr_t fake_list_global = reinterpret_cast<std::uintptr_t>(fake_list);
static void put_entity(int index, std::uint32_t serial, FakeEntity* e, const char* cls, const char* name) {
    std::memcpy(fake_list + 4 + 12 * index, &e, 4);
    std::memcpy(fake_list + 8 + 12 * index, &serial, 4);
    std::memcpy(e->bytes + 0x11c, &cls, 4);
    std::memcpy(e->bytes + 0x26c, &name, 4);
}
struct FakeHandleEntity { void** vtable; std::uint32_t handle; };
static const std::uint32_t* __fastcall fake_get_handle(const FakeHandleEntity* self, void*) { return &self->handle; }
static void* fake_entity_vtable[2] = {nullptr, reinterpret_cast<void*>(fake_get_handle)};
// Gives a fake entity a vtable with GetRefEHandle (at +0, handle at +4); characters get a stat
// list manager at +0x13a8 (count 4 at +0x14, list array at +0x18, owner index at +0x1c) and four
// lists whose first field points back to it.
static void give_handle(FakeEntity* e, std::uint32_t handle) {
    void** vt = fake_entity_vtable;
    std::memcpy(e->bytes, &vt, 4);
    std::memcpy(e->bytes + 4, &handle, 4);
}
struct FakeLists { const void* lists[4]; unsigned char storage[4][16]; };
static FakeLists fake_lists[2];
static void make_character(FakeEntity* e, int index, FakeLists& l) {
    unsigned char* manager = e->bytes + stat_manager_offset;
    const int four = 4;
    std::memcpy(manager + 0x14, &four, 4);
    const void* array = l.lists;
    std::memcpy(manager + 0x18, &array, 4);
    std::memcpy(manager + 0x1c, &index, 4);
    for (int i = 0; i < 4; ++i) { l.lists[i] = l.storage[i]; std::memcpy(l.storage[i], &manager, 4); }
}
static std::uint32_t handle_of(int index, std::uint32_t serial) { return (serial << 13) | static_cast<std::uint32_t>(index); }
static bool fake_inventory(const char* name, std::vector<std::string>& items) {
    items.clear();
    if (name && !std::strcmp(name, "nobody")) return false;
    items = {"item_w_tire_iron", "item_g_bluebloodpack"};
    return true;
}
static void test_entity_clear_failures() {
    SECTION("entity clear persistence failure and retry");
    struct Store : SaveStore {
        std::map<std::string, std::string> values;
        int fault = 0, writes = 0;
        bool set(const char*, const void*, std::size_t) override { return false; }
        bool get(const char*, std::string&) override { return false; }
        bool get_reserved(const char* k, std::string& v) override {
            auto i = values.find(k); if (i == values.end()) return false; v = i->second; return true;
        }
        bool set_reserved(const char* k, const void* v, std::size_t n) override {
            ++writes;
            if (fault == 1) return false;
            if (fault == 2) throw std::bad_alloc();
            if (!v) values.erase(k); else values[k].assign(static_cast<const char*>(v), n);
            return true;
        }
    } store;
    static FakeEntity player, npc;
    static void* data_vtable[0x364 / 4 + 1] = {};
    data_vtable[1] = reinterpret_cast<void*>(fake_get_handle);
    void** vt = data_vtable; // null GetAbsOrigin is contained by the production fault guard
    std::memset(fake_list, 0, sizeof(fake_list));
    give_handle(&player, handle_of(1, 7)); give_handle(&npc, handle_of(50, 2));
    std::memcpy(player.bytes, &vt, sizeof(vt)); std::memcpy(npc.bytes, &vt, sizeof(vt));
    put_entity(1, 7, &player, "player", ""); put_entity(50, 2, &npc, "npc_VHuman", "clear_fixture");
    set_entity_list(&fake_list_global);
    set_entity_data_store(&store); set_entity_data_thread(GetCurrentThreadId());
    entity_data_test_level(true);
    const std::string value = "s:kept";
    // Player and map records, prefix and whole-entity clears, boolean and exceptional refusals.
    for (unsigned ref : {1u, 50u}) {
        CHECK(entity_data_set(ref, "mod.one", &value));
        CHECK(entity_data_set(ref, "mod.two", &value));
        CHECK(entity_data_set(ref, "other", &value));
        const auto saved = store.values;
        for (int fault : {1, 2}) {
            store.fault = fault;
            CHECK(!entity_data_set(ref, "mod.one", nullptr)); // existing native single-key removal contract
            CHECK(store.values == saved);
            for (const char* prefix : {"MOD.", ""}) {
                CHECK(entity_data_clear(ref, prefix) == -1);
                CHECK(store.values == saved);
                std::vector<std::string> keys;
                CHECK(entity_data_keys(ref, keys) && keys.size() == 3);
                std::string got;
                CHECK(entity_data_get(ref, "mod.one", got) && got == value);
            }
        }
        store.fault = 0;
        CHECK(entity_data_clear(ref, "mod.") == 2);
        std::string got;
        CHECK(!entity_data_get(ref, "mod.one", got) && entity_data_get(ref, "other", got));
        CHECK(entity_data_clear(ref, "") == 1);
        const int writes = store.writes;
        CHECK(entity_data_clear(ref, "") == 0 && store.writes == writes);
    }
    CHECK(store.values.empty());
    CHECK(entity_data_clear(8000, "") == -1);
    entity_data_test_level(false); set_entity_data_store(nullptr); set_entity_list(nullptr);
}
static void test_inventory() {
    SECTION("inventory slots in saves");
    {
        // The player: sections of 7/7/7/7/24/24/7 slots, each one's items together.
        const std::vector<int> p = game_inventory_layout({0, 1, 256, 1024, 1026, 1280, 1536}, true);
        CHECK((p == std::vector<int>{0, 1, 7, 28, 29, 52, 76}));
        // Nine items in a section of seven: the last two go behind the player's sections.
        std::vector<int> many;
        for (int i = 0; i < 9; ++i) many.push_back(i);
        many.push_back(256);
        const std::vector<int> q = game_inventory_layout(many, true);
        CHECK(q[6] == 6 && q[7] == 223 && q[8] == 222 && q[9] == 7);
        // Others: the first 32 of a section stay where they are, further ones take free slots.
        const std::vector<int> n = game_inventory_layout({0, 31, 32, 256 + 5, 6 * 256 + 31}, false);
        CHECK((n == std::vector<int>{0, 31, 222, 37, 223}));
        // Every slot is used once and nothing gets lost up to the game's 224 slots.
        for (const bool player : {false, true}) {
            std::vector<int> full;
            for (int s = 0; s < 7; ++s)
                for (int i = 0; i < 60; ++i) full.push_back(s * 256 + i);
            const std::vector<int> got = game_inventory_layout(full, player);
            std::vector<int> count(224, 0);
            int placed = 0;
            for (const int s : got)
                if (s >= 0) { CHECK(s < 224); ++count[static_cast<std::size_t>(s)]; ++placed; }
            CHECK(placed == 224 && *std::max_element(count.begin(), count.end()) == 1);
        }
    }
    CHECK(expanded_wield_slot(0) == 0 && expanded_wield_slot(31) == 31 && expanded_wield_slot(32) == 256 &&
          expanded_wield_slot(37) == 261 && expanded_wield_slot(223) == 6 * 256 + 31);
    CHECK(expanded_wield_slot(-1) == -1 && expanded_wield_slot(224) == 224 && expanded_wield_slot(256) == 256);
    SECTION("game entities and inventory");
    static FakeEntity player, sword, pack, npc;
    std::memset(fake_list, 0, sizeof(fake_list));
    for (auto* e : {&player, &npc}) std::memset(e->bytes + inventory_offset, 0xFF, inventory_slots * 4); // empty slots are -1
    give_handle(&player, (7u << 13) | 1); make_character(&player, 1, fake_lists[0]);
    give_handle(&npc, (2u << 13) | 50); make_character(&npc, 50, fake_lists[1]);
    give_handle(&sword, (3u << 13) | 40);
    put_entity(1, 7, &player, "player", "");
    put_entity(40, 3, &sword, "item_w_katana", "katana_1");
    put_entity(41, 9, &pack, "item_g_bluebloodpack", "");
    put_entity(50, 2, &npc, "npc_VHuman", "Bertram");
    const std::uint32_t h_sword = handle_of(40, 3), h_pack = handle_of(41, 9), stale = handle_of(41, 8);
    std::memcpy(player.bytes + inventory_offset + 4 * 0, &h_sword, 4);
    std::memcpy(player.bytes + inventory_offset + 4 * 5, &stale, 4);      // a stale handle is skipped
    std::memcpy(player.bytes + inventory_offset + 4 * 9, &h_pack, 4);
    CHECK(entity_from_handle(h_sword) == nullptr);                       // no list yet
    set_entity_list(&fake_list_global);
    CHECK(entity_from_handle(h_sword) == &sword && entity_from_handle(stale) == nullptr && entity_from_handle(0xFFFFFFFFu) == nullptr);
    CHECK(entity_by_index(1) == &player && entity_by_index(-1) == nullptr && entity_by_index(max_entities) == nullptr);
    CHECK(find_entity_by_name("bertram") == &npc && find_entity_by_name("nobody") == nullptr && find_entity_by_name("") == nullptr);
    static FakeEntity car;                                               // a prop with the same name, earlier in the list
    put_entity(30, 1, &car, "prop_vehicle", "Bertram");
    CHECK(entity_classname(&sword) == "item_w_katana" && entity_name(&sword) == "katana_1" && entity_classname(nullptr).empty());
    std::vector<InventoryItem> items;
    CHECK(read_inventory(&player, items) && items.size() == 2);
    CHECK(items.size() == 2 && items[0].slot == 0 && items[0].classname == "item_w_katana" && items[1].slot == 9 && items[1].name.empty());
    CHECK(read_inventory(&npc, items) && items.empty() && !read_inventory(nullptr, items));
    CHECK(inventory_slot(&player, &pack) == 9 && inventory_slot(&npc, &pack) == -1 && inventory_slot(&player, nullptr) == -1);
    CHECK(!read_inventory(reinterpret_cast<const void*>(0x10), items));
    // Only characters have inventories (a named prop must not be read as one).
    CHECK(is_character(&player) && is_character(&npc) && !is_character(&sword) && !is_character(nullptr));
    CHECK(!read_inventory(&sword, items) && inventory_slot(&sword, &pack) == -1);
    CHECK(find_entity_by_name("Bertram") == &car && find_entity_by_name("Bertram", true) == &npc); // the character, not the car
    // Stat list owners: the index must name the character that embeds the list.
    CHECK(stat_list_owner(fake_lists[0].lists[3], 1) == &player && stat_list_owner(fake_lists[0].lists[0], 1) == &player);
    CHECK(stat_list_owner(fake_lists[0].lists[3], 50) == nullptr);       // another character's list
    CHECK(stat_list_owner(fake_lists[1].lists[2], 40) == nullptr);       // index 40 is an item, not a character
    CHECK(stat_list_owner(fake_lists[1].lists[1], 50) == &npc && stat_list_owner(nullptr, 50) == nullptr);
    make_character(&npc, 51, fake_lists[1]);                             // the manager names another index
    CHECK(!is_character(&npc) && stat_list_owner(fake_lists[1].lists[3], 50) == nullptr);
    make_character(&npc, 50, fake_lists[1]);
    std::memset(fake_lists[1].storage[2], 0, 4);                         // a list that does not point back
    CHECK(!is_character(&npc));
    make_character(&npc, 50, fake_lists[1]);
    set_entity_list(nullptr);
    CHECK(entity_by_index(1) == nullptr && !init_game_entities(nullptr, "x"));

    // An entity's own handle comes from its vtable slot 1 (GetRefEHandle).
    {
        FakeHandleEntity e = {fake_entity_vtable, handle_of(40, 3)};
        CHECK(entity_handle(&e) == handle_of(40, 3) && entity_handle(nullptr) == 0xFFFFFFFFu);
        static void* bad_vt[2] = {nullptr, reinterpret_cast<void*>(0x10)};
        FakeHandleEntity broken = {bad_vt, 0};
        CHECK(entity_handle(&broken) == 0xFFFFFFFFu);                    // a bad vtable is contained
    }
    // blse.inventory()
    fake::reset();
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.12", nullptr}, capture);
        CHECK(mod.install());
        CHECK(!fake::call("inventory", {}) && fake::error == fake::p_runtime_error); fake::ErrClear(); // unrecognized build
        mod.set_inventory_source(fake_inventory);
        Object* list = fake::call("inventory", {});
        CHECK(list && fake::as(list)->items.size() == 2 && fake::as(fake::as(list)->items[1])->s == "item_g_bluebloodpack"); py::decref(list);
        CHECK(!fake::call("inventory", {fake::str("nobody")}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("inventory", {fake::integer(3)}) && fake::error == fake::p_type_error); fake::ErrClear();
    }
    fake::reset();
    // host->list_inventory
    {
        MessageBus b;
        PluginManager pm(b, count_log, {"b0.5.12", nullptr});
        CHECK(pm.load(dir_of_exe() + L"inventory_plugin.dll") == LoadResult::loaded);
        typedef const char* (__cdecl* ListFn)(const char*);
        auto list = reinterpret_cast<ListFn>(GetProcAddress(GetModuleHandleW(L"inventory_plugin.dll"), "inventory_plugin_list"));
        CHECK(list && std::string(list(nullptr)) == "(failed)");          // no source
        pm.set_inventory_source(fake_inventory);
        CHECK(list && std::string(list(nullptr)) == "item_w_tire_iron|item_g_bluebloodpack|");
        CHECK(list && std::string(list("nobody")) == "(failed)");
    }
}

// ---------------------------------------------------------------- on-screen text
static std::vector<std::pair<int, std::string>> shown;
static bool fake_text(TextKind kind, const char* text) {
    if (!std::strcmp(text, "fail")) return false;
    shown.push_back({static_cast<int>(kind), text});
    return true;
}
// Audit 5: a model of the MSVC printf state machine (output.c's __lookuptable: normal, percent,
// flag, width, dot, precision, size, type) for the pass vguimatsurface makes over the shown text
// with no arguments. True if that pass reaches a directive that reads memory (%s %S %Z %n).
static bool printf_pass_reads_memory(const std::string& s) {
    static const unsigned char next[9][8] = {
        {0, 0, 0, 0, 0, 0, 0, 0}, {1, 0, 0, 0, 0, 0, 0, 1}, {0, 4, 4, 4, 0, 0, 0, 0}, {0, 3, 3, 0, 5, 0, 0, 0},
        {0, 2, 2, 3, 5, 5, 0, 0}, {0, 3, 3, 3, 5, 5, 0, 0}, {0, 2, 2, 0, 0, 0, 0, 0}, {0, 6, 6, 6, 6, 6, 6, 0},
        {0, 7, 7, 7, 7, 7, 7, 0}};
    int state = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        int cls = 0;
        if (c == '%') cls = 1; else if (c == '.') cls = 2; else if (c == '*') cls = 3; else if (c == '0') cls = 4;
        else if (c >= '1' && c <= '9') cls = 5; else if (std::strchr(" #+-", c)) cls = 6;
        else if (std::strchr("hlLwFNI", c)) cls = 7; else if (std::strchr("cCdiouxXeEfgGnpsSZ", c)) cls = 8;
        state = next[cls][state];
        if (state == 6 && c == 'I') { // I64 / I32, or I before d i o u x X; anything else ends the directive
            if (s.compare(i + 1, 2, "64") == 0 || s.compare(i + 1, 2, "32") == 0) i += 2;
            else if (i + 1 >= s.size() || !std::strchr("diouxX", s[i + 1])) state = 0;
        }
        if (state == 7 && std::strchr("sSZn", c)) return true;
    }
    return false;
}
// The game's own printf passes before that one (the client's): every '%' must come as "%%".
static bool printf_pass_literal(std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '%') { out.push_back(s[i]); continue; }
        if (i + 1 >= s.size() || s[i + 1] != '%') return false;
        out.push_back('%');
        ++i;
    }
    s.swap(out);
    return true;
}
static bool shown_text_safe(const std::string& text, TextKind kind) {
    std::string s = escape_text(text.c_str(), kind);
    for (int pass = 0; pass < (kind == TextKind::center ? 3 : 1); ++pass)
        if (!printf_pass_literal(s)) return false;
    return !printf_pass_reads_memory(s);
}
static void test_hud_text() {
    SECTION("on-screen text");
    const TextKind c = TextKind::center, t = TextKind::top, con = TextKind::console;
    CHECK(escape_text("Hello", c) == "Hello" && escape_text(nullptr, c).empty() && escape_text("", t).empty());
    // On screen the game formats the shown text once more (crash found in game): only a directive
    // that reads memory there (%s %S %Z %n, with flags, width or size) gets 0xA0 after its '%'.
    CHECK(escape_text("100% done %s", t) == "100%% done %%\xA0s");               // top: one printf pass
    CHECK(escape_text("100% done %s", c) == "100%%%%%%%% done %%%%%%%%\xA0s");   // center: three passes
    CHECK(escape_text("50%, then 100%!", t) == "50%%, then 100%%!");
    CHECK(escape_text("100%", c) == "100%%%%%%%%" && escape_text("%%s", t) == "%%%%s");
    CHECK(escape_text("%n %d %5x %-s %.3s %ls %I64n % s %#S %Z %p", t) ==
          "%%\xA0n %%d %%5x %%\xA0-s %%\xA0.3s %%\xA0ls %%\xA0I64n %%\xA0s %%\xA0#S %%\xA0Z %%p");
    CHECK(escape_text("50% sure", c) == "50%%%%%%%%\xA0sure");  // "% s": the space becomes the guard
    CHECK(escape_text("100% %s", con) == "100%%%% %%%%s\n");            // two printf passes, and a newline
    CHECK(escape_text("#token", c) == "#token");
    const std::string long_text(500, 'x');
    CHECK(escape_text(long_text.c_str(), c).size() == max_text_bytes && escape_text(long_text.c_str(), con).size() == max_text_bytes);
    std::string percents(150, '%');
    const std::string pc = escape_text(percents.c_str(), c), pcon = escape_text(percents.c_str(), con);
    CHECK(pc.size() <= max_text_bytes && pc.size() % 8 == 0 && pcon.size() <= max_text_bytes && (pcon.size() - 1) % 4 == 0); // escapes stay whole
    std::string utf8(94, 'a');
    for (int i = 0; i < 40; ++i) utf8 += "\xC3\xA9";                      // e-acute, 2 bytes each
    const std::string cut = escape_text(utf8.c_str(), c);
    CHECK(cut.size() <= max_text_bytes && (static_cast<unsigned char>(cut.back()) == 0xA9 || cut.back() == 'a'));
    CHECK(escape_text("ab\xE2\x82", con) == "ab\n");                      // console (UTF-8): a truncated sequence is dropped
    // Audit 5: on screen the text is in the code page, where a last byte above 0x7F is a letter.
    CHECK(escape_text("ab\xE2\x82", c) == "ab\xE2\x82" && escape_text("Caf\xE9", t) == "Caf\xE9");
    CHECK(escape_text("\xEF\xF0\xE8\xE2\xE5\xF2", c) == "\xEF\xF0\xE8\xE2\xE5\xF2");   // a Cyrillic word (1251) keeps its last letter
    CHECK(escape_text("x\xF0%n", t) == "x\xF0%%\xA0n");                   // a cut lead byte never swallows the '%'
    // A malformed multibyte prefix must not swallow a '%' and bypass its escaping; bytes pass as they
    // are (the on-screen path is ANSI: a script may write the Windows code page).
    CHECK(escape_text("\xC3%n", t) == "\xC3%%\xA0n");
    CHECK(escape_text("\xE2\x82%n", con) == "\xE2\x82%%%%n\n");
    CHECK(escape_text("\xF0\x80\x80%n", c) == "\xF0\x80\x80%%%%%%%%\xA0n");
    CHECK(escape_text("caf\xE9 \xC3\xA9", t) == "caf\xE9 \xC3\xA9");
    // Audit 5: directives the guard missed. '*' followed by digits is still a width or precision;
    // a directive ending in '%' prints it and the next '%' starts a new one ("%5%" then "%s").
    CHECK(escape_text("%*5s %.*5s %*0n", t) == "%%\xA0*5s %%\xA0.*5s %%\xA0*0n");
    CHECK(escape_text("%5%%s", t) == "%%\xA0" "5%%%%s" && escape_text("% %%s", t) == "%%\xA0%%%%s");
    CHECK(escape_text("%-%n", c) == "%%%%%%%%\xA0-%%%%%%%%\xA0n");
    CHECK(escape_text("50% done %d 100%!", t) == "50%% done %%d 100%%!");   // still no separator where none is needed
    CHECK(shown_text_safe("%*5s", t) && shown_text_safe("%5%%s", c) && shown_text_safe("50% done", c));
    // Every short text from printf's own characters: the game's last pass never reads memory.
    {
        const char alphabet[] = "%% s5*.-0lIn6d4#SZ\xE9";
        std::uint32_t seed = 12345;
        bool all = true;
        for (int i = 0; i < 30000 && all; ++i) {
            std::string text;
            const int length = 1 + static_cast<int>((seed = seed * 1103515245u + 12345u) >> 16) % 10;
            for (int j = 0; j < length; ++j) text.push_back(alphabet[((seed = seed * 1103515245u + 12345u) >> 16) % (sizeof(alphabet) - 1)]);
            all = shown_text_safe(text, t) && shown_text_safe(text, c);
            if (!all) std::printf("  unsafe on screen: \"%s\"\n", text.c_str());
        }
        CHECK(all);
    }
    // On-screen text goes to the game in the Windows code page (1252 here, fixed for the test).
    CHECK(to_game_text("caf\xC3\xA9 50%", 1252) == "caf\xE9 50%");          // UTF-8: converted
    CHECK(to_game_text("caf\xE9 end", 1252) == "caf\xE9 end");              // already the code page
    CHECK(to_game_text("plain", 1252) == "plain" && to_game_text("", 1252).empty());
    CHECK(to_game_text("\xE2\x82\xAC \xC4\x83 \xEF\xBC\x85", 1252) == "\x80 ? ?"); // euro; missing: '?', never a look-alike
    TextKind kind;
    CHECK(text_kind_from_name("center", kind) && kind == TextKind::center && text_kind_from_name("TOP", kind) && kind == TextKind::top);
    CHECK(text_kind_from_name("console", kind) && kind == TextKind::console && !text_kind_from_name("chat", kind) && !text_kind_from_name(nullptr, kind));    CHECK(text_waits(TextKind::center, true) && text_waits(TextKind::top, true) && !text_waits(TextKind::console, true) && !text_waits(TextKind::top, false));
    CHECK(!show_text(TextKind::center, "x"));                            // not initialized: nothing sent
    // blse.show_text()
    fake::reset();
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.16", nullptr}, capture);
        CHECK(mod.install());
        CHECK(!fake::call("show_text", {fake::str("hi")}) && fake::error == fake::p_runtime_error); fake::ErrClear(); // no sink
        mod.set_text_sink(fake_text);
        shown.clear();
        Object* r = fake::call("show_text", {fake::str("hi")});
        CHECK(as_int(r) == 1 && shown.size() == 1 && shown[0].first == 4 && shown[0].second == "hi"); py::decref(r);
        r = fake::call("show_text", {fake::str("note"), fake::str("top")});
        CHECK(as_int(r) == 1 && shown.size() == 2 && shown[1].first == 3); py::decref(r);
        CHECK(!fake::call("show_text", {fake::str("x"), fake::str("banner")}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("show_text", {fake::str("fail")}) && fake::error == fake::p_runtime_error); fake::ErrClear();
        CHECK(!fake::call("show_text", {}) && fake::error == fake::p_type_error); fake::ErrClear();
    }
    fake::reset();
}

// ---------------------------------------------------------------- menus
class CharEditPanel { public: virtual ~CharEditPanel() = default; int x = 0; };   // named like a game screen
namespace vgui_test { class Frame { public: virtual ~Frame() = default; }; struct Plain { virtual ~Plain() = default; }; }
static void test_menus() {
    SECTION("menus");
    CHECK(class_from_type_name(".?AVCharEditPanel@@") == "CharEditPanel" && class_from_type_name(".?AVVPanel@vgui2@@") == "VPanel");
    CHECK(class_from_type_name(".?AUStruct@@") == "" && class_from_type_name("CharEditPanel") == "" && class_from_type_name(nullptr) == "");
    CHECK(class_from_type_name(".?AV@@") == "");
    CharEditPanel screen;
    vgui_test::Frame frame;
    vgui_test::Plain plain;
    CHECK(rtti_class_name(&screen) == "CharEditPanel" && rtti_class_name(&frame) == "Frame"); // namespace dropped
    CHECK(rtti_class_name(&plain) == "" && rtti_class_name(nullptr) == "");                   // structs use ".?AU"
    CHECK(rtti_class_name(reinterpret_cast<const void*>(0x10)) == "");  // unreadable: empty
    CHECK(screen_name("CharEditPanel") && !std::strcmp(screen_name("CharEditPanel"), "character") && !std::strcmp(screen_name("VBarterUI"), "inventory"));
    CHECK(!screen_name("CBasePanel") && !screen_name("VItemInfoUI") && !screen_name("Panel") && !screen_name(""));   // backdrop, sub-panel, controls
}

// ---------------------------------------------------------------- HUD overlay
static void test_hud_overlay() {
    SECTION("HUD overlay");
    std::uint32_t c = 0;
    CHECK(parse_color("#FF4020", c) && c == 0xFF4020FFu && parse_color("#ff402080", c) && c == 0xFF402080u);
    CHECK(!parse_color("FF4020", c) && !parse_color("#FF40", c) && !parse_color("#GG4020", c) && !parse_color(nullptr, c));
    HudOverlay hud;
    CHECK(hud.set(1, "status", "Blood: 10", 0.02f, 0.9f, 0xFFFFFFFFu, 24) == HudSet::ok && hud.elements().size() == 1);
    CHECK(hud.elements()[0].text == L"Blood: 10" && hud.elements()[0].x == 0.02f);
    CHECK(hud.set(1, "status", "Blood: 9", 0.5f, 0.5f, 0xFF0000FFu, 30) == HudSet::ok && hud.elements().size() == 1); // update in place
    CHECK(hud.elements()[0].text == L"Blood: 9" && hud.elements()[0].size == 30 && hud.elements()[0].color == 0xFF0000FFu);
    CHECK(hud.set(2, "status", "other mod", 0, 0, 0xFFFFFFFFu, 24) == HudSet::ok && hud.elements().size() == 2); // ids are per owner
    CHECK(hud.set(1, "u", "\xC3\xA9t\xC3\xA9", 0, 0, 0xFFFFFFFFu, 24) == HudSet::ok && hud.elements()[2].text == L"\u00e9t\u00e9"); // UTF-8
    for (const char* bad : {"", "\x01"}) CHECK(hud.set(1, bad, "x", 0, 0, 0, 24) == HudSet::invalid);
    CHECK(hud.set(1, std::string(64, 'a').c_str(), "x", 0, 0, 0, 24) == HudSet::invalid);
    CHECK(hud.set(1, "a", std::string(max_hud_text_bytes + 1, 'x').c_str(), 0, 0, 0, 24) == HudSet::invalid && hud.set(1, "a", nullptr, 0, 0, 0, 24) == HudSet::invalid);
    CHECK(hud.set(1, "a", "x", -0.1f, 0, 0, 24) == HudSet::invalid && hud.set(1, "a", "x", 0, 1.5f, 0, 24) == HudSet::invalid);
    CHECK(hud.set(1, "a", "x", 0, 0, 0, 7) == HudSet::invalid && hud.set(1, "a", "x", 0, 0, 0, 97) == HudSet::invalid);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(hud.set(1, "a", "x", nan, 0, 0, 24) == HudSet::invalid);
    CHECK(hud.remove(1, "u") && !hud.remove(1, "u") && !hud.remove(3, "status") && hud.elements().size() == 2);
    for (int i = 0; i < static_cast<int>(max_hud_elements) + 6; ++i) hud.set(5, std::to_string(i).c_str(), "x", 0, 0, 0, 24);
    CHECK(hud.elements().size() == max_hud_elements && hud.set(5, "more", "x", 0, 0, 0, 24) == HudSet::full);
    hud.remove_owner(5);
    CHECK(hud.elements().size() == 2);
    hud.remove_owner(1);
    CHECK(hud.elements().size() == 1 && hud.elements()[0].owner == 2);
    // blse.hud_set / hud_remove / hud_clear
    fake::reset();
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.18", nullptr}, capture);
        CHECK(mod.install());
        CHECK(!fake::call("hud_set", {fake::str("a"), fake::str("x"), fake::integer(0), fake::integer(0)}) && fake::error == fake::p_runtime_error); fake::ErrClear();
        HudOverlay ph;
        mod.set_hud(&ph);
        Object* r = fake::call("hud_set", {fake::str("a"), fake::str("hello"), fake::integer(0), fake::integer(1)});
        CHECK(as_int(r) == 1 && ph.elements().size() == 1 && ph.elements()[0].owner == python_owner && ph.elements()[0].color == 0xFFFFFFFFu); py::decref(r);
        r = fake::call("hud_set", {fake::str("a"), fake::str("hi"), fake::integer(0), fake::integer(0), fake::str("#00FF00"), fake::integer(40)});
        CHECK(as_int(r) == 1 && ph.elements()[0].color == 0x00FF00FFu && ph.elements()[0].size == 40); py::decref(r);
        CHECK(!fake::call("hud_set", {fake::str("a"), fake::str("x"), fake::integer(0), fake::integer(0), fake::str("red")}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("hud_set", {fake::str("a"), fake::str("x"), fake::integer(2), fake::integer(0)}) && fake::error == fake::p_value_error); fake::ErrClear();
        r = fake::call("hud_remove", {fake::str("a")}); CHECK(as_int(r) == 1); py::decref(r);
        r = fake::call("hud_remove", {fake::str("a")}); CHECK(as_int(r) == 0); py::decref(r);
        r = fake::call("hud_set", {fake::str("b"), fake::str("x"), fake::integer(0), fake::integer(0)}); py::decref(r);
        ph.set(9, "native", "y", 0, 0, 0, 24);
        r = fake::call("hud_clear", {}); py::decref(r);
        CHECK(ph.elements().size() == 1 && ph.elements()[0].owner == 9);                   // only Python's are cleared
        mod.set_hud(nullptr);
    }
    fake::reset();
}

// b0.5.49 (C29, C30): lines, polygons, strips, rotation, fonts; the geometry they use.
static void test_hud_shapes() {
    SECTION("HUD shapes, rotation and fonts");
    auto close_to = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    // Corners of a 4 x 2 rectangle centred on (10, 20): upright, then a quarter turn clockwise
    // (y down: the top-left corner goes to the top-right).
    float c[8];
    rotated_corners(10, 20, 4, 2, 0, c);
    CHECK(close_to(c[0], 8) && close_to(c[1], 19) && close_to(c[2], 12) && close_to(c[3], 19) && close_to(c[4], 12) && close_to(c[5], 21) && close_to(c[6], 8) && close_to(c[7], 21));
    rotated_corners(10, 20, 4, 2, 90, c);
    CHECK(close_to(c[0], 11) && close_to(c[1], 18) && close_to(c[2], 11) && close_to(c[3], 22) && close_to(c[4], 9) && close_to(c[5], 22) && close_to(c[6], 9) && close_to(c[7], 18));
    rotated_corners(0, 0, 2, 2, 45, c); // a diamond: the top-left corner on the -y axis... at (0, -1.414)
    CHECK(close_to(c[0], 0) && close_to(c[1], -1.41421f));
    // Point in polygon: a square, a triangle, a concave L (even-odd).
    const float square[8] = {0, 0, 10, 0, 10, 10, 0, 10};
    CHECK(point_in_polygon(square, 4, 5, 5) && !point_in_polygon(square, 4, 11, 5) && !point_in_polygon(square, 4, 5, -1));
    const float triangle[6] = {0, 0, 10, 0, 0, 10};
    CHECK(point_in_polygon(triangle, 3, 2, 2) && !point_in_polygon(triangle, 3, 8, 8));
    const float ell[12] = {0, 0, 10, 0, 10, 4, 4, 4, 4, 10, 0, 10};
    CHECK(point_in_polygon(ell, 6, 2, 8) && point_in_polygon(ell, 6, 8, 2) && !point_in_polygon(ell, 6, 8, 8));
    rotated_corners(5, 5, 4, 4, 45, c);
    CHECK(point_in_polygon(c, 4, 5, 2.5f) && !point_in_polygon(c, 4, 3.4f, 3.4f));
    // A thick line: its quad is `width` across, along the line.
    CHECK(line_quad(0, 0, 10, 0, 4, c) && close_to(c[0], 0) && close_to(c[1], 2) && close_to(c[2], 10) && close_to(c[3], 2) && close_to(c[4], 10) && close_to(c[5], -2) && close_to(c[6], 0) && close_to(c[7], -2));
    CHECK(!line_quad(3, 3, 3, 3, 4, c));
    CHECK(close_to(segment_distance(0, 0, 10, 0, 5, 3), 3) && close_to(segment_distance(0, 0, 10, 0, -4, 3), 5) && close_to(segment_distance(2, 2, 2, 2, 5, 6), 5));
    // A strip's outline: even points forward, odd points back.
    const float ring[12] = {0, 0, 1, 1, 2, 0, 3, 1, 4, 0, 5, 1};
    std::vector<float> o;
    strip_outline(ring, 6, o);
    CHECK(o == std::vector<float>({0, 0, 2, 0, 4, 0, 5, 1, 3, 1, 1, 1}));
    int flags = -1;
    CHECK(parse_font_options("", flags) && flags == 0 && parse_font_options(nullptr, flags) && flags == 0);
    CHECK(parse_font_options("Italic, underline strikeout", flags) && flags == 7 && parse_font_options(" italic ", flags) && flags == 1);
    CHECK(!parse_font_options("bold", flags));

    HudOverlay hud;
    hud.set_screen_size(1000, 500);
    // Lines.
    CHECK(hud.set_line(1, "l", 0.1f, 0.1f, 0.5f, 0.3f, 0xFF0000FFu, 3) == HudSet::ok && hud.elements().back().kind == HudKind::line);
    CHECK(hud.elements().back().thickness == 3 && hud.elements().back().points.size() == 4);
    float w = 0, h = 0;
    CHECK(hud.size_of(1, "l", w, h) && close_to(w, 0.4f) && close_to(h, 0.2f));
    CHECK(hud.set_line(1, "l", 0, 0, 1, 1, 0xFFu, 0) == HudSet::invalid && hud.set_line(1, "l", 0, 0, 1, 1, 0xFFu, 33) == HudSet::invalid);
    CHECK(hud.set_line(1, "l", -1.5f, 0, 1, 1, 0xFFu, 1) == HudSet::invalid && hud.set_line(1, "l", -0.5f, 0, 1.5f, 1, 0xFFu, 1) == HudSet::ok);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(hud.set_line(1, "l", nan, 0, 1, 1, 0xFFu, 1) == HudSet::invalid);
    // Polygons: 3..128 points; strips an even count 4..128.
    const float wedge[8] = {0.5f, 0.5f, 0.6f, 0.2f, 0.7f, 0.25f, 0.75f, 0.35f};
    CHECK(hud.set_polygon(1, "p", wedge, 4, 0x80808080u, 0xFFFFFFFFu, false) == HudSet::ok && hud.elements().back().kind == HudKind::polygon);
    CHECK(hud.size_of(1, "p", w, h) && close_to(w, 0.25f) && close_to(h, 0.3f) && close_to(hud.find(1, "p")->x, 0.5f) && close_to(hud.find(1, "p")->y, 0.2f));
    CHECK(hud.set_polygon(1, "p", wedge, 2, 0, 0, false) == HudSet::invalid && hud.set_polygon(1, "p", nullptr, 3, 0, 0, false) == HudSet::invalid);
    CHECK(hud.set_polygon(1, "s", wedge, 3, 0, 0, true) == HudSet::invalid && hud.set_polygon(1, "s", wedge, 4, 0xFFu, 0, true) == HudSet::ok);
    std::vector<float> many(2 * 129, 0.5f);
    CHECK(hud.set_polygon(1, "big", many.data(), 129, 0xFFu, 0, false) == HudSet::invalid && hud.set_polygon(1, "big", many.data(), 128, 0xFFu, 0, false) == HudSet::ok);
    CHECK(hud.remove(1, "big"));
    // Clicks hit the shape, not its bounding box.
    std::string id;
    Owner owner = 0;
    CHECK(hud.set_clickable(1, "p", true) && hud.set_clickable(1, "l", true));
    CHECK(hud.set_line(1, "l", 0.1f, 0.1f, 0.5f, 0.1f, 0xFFu, 1) == HudSet::ok);
    CHECK(hud.hit_test(0.3f, 0.104f, id, owner) && id == "l" && !hud.hit_test(0.3f, 0.12f, id, owner)); // 2 pixels away; 10 away
    CHECK(hud.hit_test(0.6f, 0.3f, id, owner) && id == "p" && owner == 1);    // inside the wedge
    CHECK(!hud.hit_test(0.52f, 0.22f, id, owner));                           // inside its box, outside the wedge
    // Rotation: boxes and images only; clicks follow the turned shape.
    CHECK(hud.set_box(1, "b", 0.4f, 0.4f, 0.2f, 0.02f, 0xFFFFFFFFu, 0) == HudSet::ok && hud.set_clickable(1, "b", true));
    CHECK(hud.hit_test(0.42f, 0.41f, id, owner) && id == "b");                // upright: 200 x 10 pixels
    CHECK(hud.set_rotation(1, "b", 90) && close_to(hud.find(1, "b")->angle, 90));
    CHECK(!hud.hit_test(0.42f, 0.41f, id, owner) && hud.hit_test(0.5f, 0.6f, id, owner) && id == "b"); // now 10 wide, 200 tall
    CHECK(hud.set_box(1, "b", 0.4f, 0.4f, 0.2f, 0.02f, 0xFFFFFFFFu, 0) == HudSet::ok && close_to(hud.find(1, "b")->angle, 90)); // kept
    CHECK(hud.set_rotation(1, "b", 450) && close_to(hud.find(1, "b")->angle, 90) && !hud.set_rotation(1, "b", nan));
    CHECK(!hud.set_rotation(1, "p", 10) && !hud.set_rotation(1, "nothing", 10) && !hud.set_rotation(2, "b", 10));
    CHECK(hud.set_image(1, "i", "vgui/white", 0, 0, 0.1f, 0.1f, 0xFFFFFFFFu) == HudSet::ok && hud.set_rotation(1, "i", -30));
    // A kind change drops the points and the angle (shapes are never turned).
    CHECK(hud.set_polygon(1, "b", wedge, 3, 0xFFu, 0, false) == HudSet::ok && hud.find(1, "b")->angle == 0);
    CHECK(hud.set_box(1, "b", 0, 0, 0.1f, 0.1f, 0xFFu, 0) == HudSet::ok && hud.find(1, "b")->points.empty());
    // Fonts: text and inputs only; "" or null gives the default back.
    CHECK(hud.set(1, "t", "x", 0, 0, 0xFFFFFFFFu, 20) == HudSet::ok && hud.set_font(1, "t", "Georgia", 400, hud_font_italic));
    CHECK(hud.find(1, "t")->font_face == "Georgia" && hud.find(1, "t")->font_weight == 400 && hud.find(1, "t")->font_flags == 1);
    CHECK(hud.set(1, "t", "y", 0, 0, 0xFFFFFFFFu, 30) == HudSet::ok && hud.find(1, "t")->font_face == "Georgia"); // kept
    CHECK(!hud.set_font(1, "t", "Georgia", 99, 0) && !hud.set_font(1, "t", "Georgia", 400, 8) && !hud.set_font(1, "t", "a/b", 400, 0));
    CHECK(!hud.set_font(1, "p", "Georgia", 400, 0) && !hud.set_font(1, "none", "Georgia", 400, 0));
    CHECK(hud.set_font(1, "t", "", 400, 0) && hud.find(1, "t")->font_face.empty() && hud.find(1, "t")->font_weight == 700);
    CHECK(hud.set_input(1, "in", 0, 0, 0.2f, 0.05f, "", 20, 64, 0, 0, 0xFFFFFFFFu) == HudSet::ok && hud.set_font(1, "in", "Courier New", 700, 0));
    CHECK(hud.set_font(1, "in", nullptr, 400, 0) && hud.find(1, "in")->font_face.empty());
    // Without a drawing surface no font is made.
    CHECK(hud_font("Georgia", 20, 400, 1) == 0 && hud_font("Georgia", 20, 400, 8) == 0);
    hud.remove_owner(1);
    CHECK(hud.elements().empty());
    // From Python: blse.hud_line / hud_polygon / hud_strip / hud_rotate / hud_font.
    fake::reset();
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.49", nullptr}, capture);
        CHECK(mod.install());
        HudOverlay ph;
        mod.set_hud(&ph);
        using fake::real;
        Object* r = fake::call("hud_line", {fake::str("l"), real(0.1), real(0.1), real(0.9), fake::integer(1), fake::str("#FF0000"), fake::integer(4)});
        CHECK(as_int(r) == 1 && ph.elements().size() == 1 && ph.elements()[0].kind == HudKind::line && ph.elements()[0].thickness == 4 &&
              ph.elements()[0].color == 0xFF0000FFu); py::decref(r);
        CHECK(!fake::call("hud_line", {fake::str("l"), real(0), real(0), real(1), real(1), fake::str("#FFF"), fake::integer(1)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("hud_line", {fake::str("l"), real(0), real(0), real(1), real(1), fake::str("#FFFFFF"), fake::integer(40)}) && fake::error == fake::p_value_error); fake::ErrClear();
        auto pt = [](double x, double y) { return fake::tuple({real(x), real(y)}); };
        r = fake::call("hud_polygon", {fake::str("p"), fake::list({pt(0.5, 0.5), pt(0.6, 0.2), fake::list({real(0.7), fake::integer(0)})}), fake::str("#20202080"), fake::str("#FFFFFF")});
        CHECK(as_int(r) == 1 && ph.elements().size() == 2 && ph.elements()[1].points.size() == 6 && !ph.elements()[1].strip &&
              ph.elements()[1].color == 0x20202080u && ph.elements()[1].border == 0xFFFFFFFFu); py::decref(r);
        r = fake::call("hud_strip", {fake::str("s"), fake::tuple({pt(0, 0), pt(0, 0.1), pt(0.1, 0), pt(0.1, 0.1)})});
        CHECK(as_int(r) == 1 && ph.elements().size() == 3 && ph.elements()[2].strip && ph.elements()[2].color == 0xFFFFFFFFu && ph.elements()[2].border == 0); py::decref(r);
        CHECK(!fake::call("hud_strip", {fake::str("s"), fake::list({pt(0, 0), pt(0, 0.1), pt(0.1, 0)})}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("hud_polygon", {fake::str("p"), fake::list({pt(0, 0), fake::str("x"), pt(0.1, 0)})}) && fake::error == fake::p_type_error); fake::ErrClear();
        CHECK(!fake::call("hud_polygon", {fake::str("p"), fake::integer(3)}) && fake::error == fake::p_type_error); fake::ErrClear();
        r = fake::call("hud_box", {fake::str("b"), real(0.1), real(0.1), real(0.2), real(0.2)}); py::decref(r);
        r = fake::call("hud_rotate", {fake::str("b"), fake::integer(30)});
        CHECK(as_int(r) == 1 && ph.find(python_owner, "b")->angle == 30.0f); py::decref(r);
        r = fake::call("hud_rotate", {fake::str("p"), fake::integer(30)});
        CHECK(as_int(r) == 0); py::decref(r);
        r = fake::call("hud_set", {fake::str("t"), fake::str("x"), real(0), real(0)}); py::decref(r);
        r = fake::call("hud_font", {fake::str("t"), fake::str("Georgia"), fake::integer(700), fake::str("italic underline")});
        CHECK(as_int(r) == 1 && ph.find(python_owner, "t")->font_face == "Georgia" && ph.find(python_owner, "t")->font_flags == 3); py::decref(r);
        CHECK(!fake::call("hud_font", {fake::str("t"), fake::str("Georgia"), fake::integer(400), fake::str("bold")}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("hud_font", {fake::str("t"), fake::str("Georgia"), fake::integer(1000)}) && fake::error == fake::p_value_error); fake::ErrClear();
        py::incref(&fake::none_obj);
        r = fake::call("hud_font", {fake::str("t"), &fake::none_obj});
        CHECK(as_int(r) == 1 && ph.find(python_owner, "t")->font_face.empty()); py::decref(r);
        r = fake::call("hud_font", {fake::str("b"), fake::str("Georgia")});
        CHECK(as_int(r) == 0); py::decref(r);
        mod.set_hud(nullptr);
    }
    fake::reset();
    CHECK(offsetof(BLSE_HostAPI, hud_polygon) == offsetof(BLSE_HostAPI, hud_line) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_rotate) == offsetof(BLSE_HostAPI, hud_polygon) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_font) == offsetof(BLSE_HostAPI, hud_rotate) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, list_sequences) == offsetof(BLSE_HostAPI, hud_font) + sizeof(void*));
}

static void test_hud_d3d9_and_circles() {
    SECTION("HUD D3D9 anti-aliased shapes, circles, rings and 2x supersampled text");
    auto close_to = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    auto valid_aa_mesh = [](const std::vector<HudD3D9ColorVertex>& v, std::uint32_t expected_argb, bool expect_feather) {
        if (v.empty() || (v.size() % 3) != 0) return false;
        const std::uint32_t rgb = expected_argb & 0x00FFFFFFu;
        bool has_solid = false, has_clear = false;
        for (const auto& p : v) {
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || !std::isfinite(p.rhw)) return false;
            if ((p.color & 0x00FFFFFFu) != rgb) return false;
            const std::uint32_t a = p.color >> 24;
            if (a == (expected_argb >> 24)) has_solid = true;
            else if (a == 0) has_clear = true;
            else return false;
        }
        return has_solid && (!expect_feather || has_clear);
    };

    // Color conversion: 0xRRGGBBAA + opacity -> 0xAARRGGBB.
    CHECK(hud_d3d9_color(0x112233FFu, 255) == 0xFF112233u);
    CHECK(hud_d3d9_color(0xFF804080u, 255) == 0x80FF8040u);
    CHECK(hud_d3d9_color(0xAABBCCFFu, 0) == 0x00AABBCCu);
    CHECK((hud_d3d9_color(0xAABBCCFFu, 128) >> 24) == 128);

    // AA lines (1px hairline and thick), plus zero-length guard.
    std::vector<HudD3D9ColorVertex> v;
    const std::uint32_t red = hud_d3d9_color(0xE02020FFu, 255);
    hud_aa_line(v, 10, 20, 110, 70, 1.0f, red);
    CHECK(valid_aa_mesh(v, red, true));
    v.clear();
    hud_aa_line(v, 10, 20, 110, 70, 6.0f, red);
    CHECK(valid_aa_mesh(v, red, true));
    v.clear();
    hud_aa_line(v, 50, 50, 50, 50, 4.0f, red);
    CHECK(v.empty());

    // AA convex polygon (both CW and CCW winding) + tiny polygon safety.
    const float cw_tri[6] = {100, 100, 200, 120, 140, 220};
    const float ccw_tri[6] = {100, 100, 140, 220, 200, 120};
    v.clear(); hud_aa_polygon_fill(v, cw_tri, 3, red);
    CHECK(valid_aa_mesh(v, red, true));
    v.clear(); hud_aa_polygon_fill(v, ccw_tri, 3, red);
    CHECK(valid_aa_mesh(v, red, true));
    const float tiny_tri[6] = {10, 10, 10.4f, 10, 10, 10.4f};
    v.clear(); hud_aa_polygon_fill(v, tiny_tri, 3, red);
    CHECK(valid_aa_mesh(v, red, true));

    // AA polyline (closed and open).
    v.clear(); hud_aa_polyline(v, cw_tri, 3, 1.0f, red, true);
    CHECK(valid_aa_mesh(v, red, true));
    v.clear(); hud_aa_polyline(v, cw_tri, 3, 3.0f, red, false);
    CHECK(valid_aa_mesh(v, red, true));

    // AA quad strip: open arc wedge AND closed ring strip.
    const float open_strip[12] = {100, 100, 100, 120, 150, 105, 145, 125, 200, 120, 190, 140};
    v.clear(); hud_aa_strip_fill(v, open_strip, 6, red);
    CHECK(valid_aa_mesh(v, red, true));
    std::vector<float> closed_strip;
    for (int i = 0; i <= 16; ++i) {
        const float a = 6.2831853f * i / 16.0f;
        closed_strip.push_back(200 + 60 * std::cos(a)); closed_strip.push_back(200 + 60 * std::sin(a));
        closed_strip.push_back(200 + 40 * std::cos(a)); closed_strip.push_back(200 + 40 * std::sin(a));
    }
    v.clear(); hud_aa_strip_fill(v, closed_strip.data(), static_cast<int>(closed_strip.size() / 2), red);
    CHECK(valid_aa_mesh(v, red, true));

    // AA circles and rings (full closed ring, clockwise arc, counter-clockwise arc, zero-span arc).
    v.clear(); hud_aa_circle_fill(v, 300, 300, 40, red);
    CHECK(valid_aa_mesh(v, red, true));
    v.clear(); hud_aa_circle_border(v, 300, 300, 40, red);
    CHECK(valid_aa_mesh(v, red, true));
    v.clear(); hud_aa_ring_fill(v, 300, 300, 60, 40, 0, 360, red);
    CHECK(valid_aa_mesh(v, red, true));
    v.clear(); hud_aa_ring_border(v, 300, 300, 60, 40, 0, 360, red);
    CHECK(valid_aa_mesh(v, red, true));
    v.clear(); hud_aa_ring_fill(v, 300, 300, 60, 40, 0, 120, red);
    CHECK(valid_aa_mesh(v, red, true));
    v.clear(); hud_aa_ring_fill(v, 300, 300, 60, 40, 120, 0, red);
    CHECK(valid_aa_mesh(v, red, true));
    v.clear(); hud_aa_ring_border(v, 300, 300, 60, 40, 30, 150, red);
    CHECK(valid_aa_mesh(v, red, true));
    v.clear(); hud_aa_ring_fill(v, 300, 300, 60, 40, 45, 45, red);
    CHECK(v.empty());

    // 2x supersampled GDI text rasterization (default Tahoma, named italic face, Unicode).
    {
        int bw = 0, bh = 0, tw = 0, th = 0;
        std::vector<std::uint8_t> alpha;
        CHECK(hud_d3d9_rasterize_text_for_tests(L"Bloodlines", "", 24, 700, false, bw, bh, tw, th, alpha));
        CHECK(bw > 0 && bh > 0 && tw > 20 && th >= 16 && th <= 32 && alpha.size() == static_cast<std::size_t>(bw) * bh);
        bool has_aa_gray = false, has_strong = false;
        for (std::uint8_t a : alpha) {
            if (a > 10 && a < 245) has_aa_gray = true;
            if (a >= 200) has_strong = true;
        }
        CHECK(has_aa_gray && has_strong);
        CHECK(hud_d3d9_rasterize_text_for_tests(L"Elysium", "Georgia", 28, 400, true, bw, bh, tw, th, alpha));
        CHECK(tw > 20 && th >= 18 && th <= 38);
        CHECK(hud_d3d9_rasterize_text_for_tests(L"\u00C9lys\u00E9e \u2014 \u0422\u0435\u0441\u0442", "Tahoma", 20, 400, false, bw, bh, tw, th, alpha));
        CHECK(tw > 20 && th > 10);
        // Empty text produces nothing.
        CHECK(!hud_d3d9_rasterize_text_for_tests(L"", "", 24, 700, false, bw, bh, tw, th, alpha));
    }

    // Device-loss cleanup safety and resource count tracking.
    hud_d3d9_release_resources();
    {
        std::size_t d3d_tex = 99, d3d_fonts = 0;
        hud_d3d9_resource_counts(d3d_tex, d3d_fonts);
        CHECK(d3d_tex == 0 && d3d_fonts >= 1);
    }

    // HudOverlay circle & ring store, aspect-aware size_of, and exact hit-testing.
    HudOverlay hud;
    hud.set_screen_size(1000, 500); // 2:1 aspect: 0.2 of height = 100 px = 0.1 of width
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(hud.set_circle(1, "c", 0.5f, 0.5f, 0.2f, 0xFF0000FFu, 0xFFFFFFFFu) == HudSet::ok &&
          hud.find(1, "c")->kind == HudKind::circle);
    float w = 0, h = 0;
    CHECK(hud.size_of(1, "c", w, h) && close_to(w, 0.2f) && close_to(h, 0.4f));
    CHECK(hud.set_circle(1, "c", 0.5f, 0.5f, 0.0f, 0xFFu, 0) == HudSet::invalid);
    CHECK(hud.set_circle(1, "c", 0.5f, 0.5f, 2.5f, 0xFFu, 0) == HudSet::invalid);
    CHECK(hud.set_circle(1, "c", 0.5f, 0.5f, nan, 0xFFu, 0) == HudSet::invalid);
    CHECK(!hud.set_rotation(1, "c", 30.0f) && !hud.set_font(1, "c", "Georgia", 400, 0));

    std::string id;
    Owner owner = 0;
    CHECK(hud.set_clickable(1, "c", true));
    // Circle at (500, 250) with radius 100 px: (590, 250) -> x=0.59 hits; (610, 250) -> x=0.61 misses.
    CHECK(hud.hit_test(0.5f, 0.5f, id, owner) && id == "c" && owner == 1);
    CHECK(hud.hit_test(0.59f, 0.5f, id, owner) && id == "c");
    CHECK(!hud.hit_test(0.61f, 0.5f, id, owner));
    CHECK(hud.hit_test(0.5f, 0.69f, id, owner) && id == "c");
    CHECK(!hud.hit_test(0.5f, 0.71f, id, owner));
    CHECK(hud.remove(1, "c"));

    // Ring: center (500, 250), outer 100 px (0.2), inner 50 px (0.1).
    CHECK(hud.set_ring(1, "r", 0.5f, 0.5f, 0.2f, 0.1f, 0x00FF00FFu, 0xFFFFFFFFu, 0.0f, 360.0f) == HudSet::ok &&
          hud.find(1, "r")->kind == HudKind::ring);
    CHECK(hud.size_of(1, "r", w, h) && close_to(w, 0.2f) && close_to(h, 0.4f));
    CHECK(hud.set_ring(1, "r", 0.5f, 0.5f, 0.2f, 0.2f, 0xFFu, 0, 0, 360) == HudSet::invalid);
    CHECK(hud.set_ring(1, "r", 0.5f, 0.5f, 0.2f, 0.0f, 0xFFu, 0, 0, 360) == HudSet::invalid);
    CHECK(hud.set_ring(1, "r", 0.5f, 0.5f, 0.2f, 0.1f, 0xFFu, 0, nan, 360) == HudSet::invalid);
    CHECK(hud.set_clickable(1, "r", true));
    CHECK(!hud.hit_test(0.5f, 0.5f, id, owner));       // inside the hole
    CHECK(hud.hit_test(0.575f, 0.5f, id, owner) && id == "r"); // 75 px right (in [50, 100])
    CHECK(!hud.hit_test(0.61f, 0.5f, id, owner));      // 110 px right (outside)

    // Partial arc 0..90 deg (top-right quadrant): 45 deg = (+53, -53) px -> (0.553, 0.394) hits;
    // 135 deg = (+53, +53) px -> (0.553, 0.606) misses.
    CHECK(hud.set_ring(1, "r", 0.5f, 0.5f, 0.2f, 0.1f, 0x00FF00FFu, 0, 0.0f, 90.0f) == HudSet::ok);
    CHECK(hud.hit_test(0.553f, 0.394f, id, owner) && id == "r");
    CHECK(!hud.hit_test(0.553f, 0.606f, id, owner));
    CHECK(!hud.hit_test(0.447f, 0.394f, id, owner));
    // Counter-clockwise arc 90..0 covers the same top-right quadrant.
    CHECK(hud.set_ring(1, "r", 0.5f, 0.5f, 0.2f, 0.1f, 0x00FF00FFu, 0, 90.0f, 0.0f) == HudSet::ok);
    CHECK(hud.hit_test(0.553f, 0.394f, id, owner) && id == "r");
    CHECK(!hud.hit_test(0.553f, 0.606f, id, owner));
    // Zero-span arc is valid (for 0% progress rings) and never hits.
    CHECK(hud.set_ring(1, "r", 0.5f, 0.5f, 0.2f, 0.1f, 0x00FF00FFu, 0, 45.0f, 45.0f) == HudSet::ok);
    CHECK(!hud.hit_test(0.553f, 0.394f, id, owner));

    // Python bindings: blse.hud_circle and blse.hud_ring.
    fake::reset();
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"0.8", nullptr}, capture);
        CHECK(mod.install());
        HudOverlay ph;
        mod.set_hud(&ph);
        using fake::real;
        Object* r = fake::call("hud_circle", {fake::str("dot"), real(0.5), real(0.5), real(0.05), fake::str("#C02020E0"), fake::str("#FFFFFF")});
        CHECK(as_int(r) == 1 && ph.find(python_owner, "dot") && ph.find(python_owner, "dot")->kind == HudKind::circle &&
              close_to(ph.find(python_owner, "dot")->radius, 0.05f) && ph.find(python_owner, "dot")->color == 0xC02020E0u &&
              ph.find(python_owner, "dot")->border == 0xFFFFFFFFu);
        py::decref(r);
        CHECK(!fake::call("hud_circle", {fake::str("bad"), real(0.5), real(0.5), real(0.0)}) && fake::error == fake::p_value_error); fake::ErrClear();
        r = fake::call("hud_ring", {fake::str("arc"), real(0.5), real(0.5), real(0.15), real(0.1), fake::str("#303030A0"), fake::str("#FFFFFF80"), real(10.0), real(190.0)});
        CHECK(as_int(r) == 1 && ph.find(python_owner, "arc") && ph.find(python_owner, "arc")->kind == HudKind::ring &&
              close_to(ph.find(python_owner, "arc")->radius, 0.15f) && close_to(ph.find(python_owner, "arc")->inner_radius, 0.1f) &&
              close_to(ph.find(python_owner, "arc")->start_angle, 10.0f) && close_to(ph.find(python_owner, "arc")->end_angle, 190.0f));
        py::decref(r);
        r = fake::call("hud_ring", {fake::str("full"), real(0.5), real(0.5), real(0.15), real(0.1)});
        CHECK(as_int(r) == 1 && close_to(ph.find(python_owner, "full")->start_angle, 0.0f) && close_to(ph.find(python_owner, "full")->end_angle, 360.0f));
        py::decref(r);
        CHECK(!fake::call("hud_ring", {fake::str("bad"), real(0.5), real(0.5), real(0.1), real(0.15)}) && fake::error == fake::p_value_error); fake::ErrClear();
        mod.set_hud(nullptr);
    }
    fake::reset();

    // C plugin API layout: hud_circle and hud_ring appended after remove_client_bone_callback.
    CHECK(offsetof(BLSE_HostAPI, hud_circle) == offsetof(BLSE_HostAPI, remove_client_bone_callback) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_ring) == offsetof(BLSE_HostAPI, hud_circle) + sizeof(void*));
}

// ---------------------------------------------------------------- interface building blocks (0.8)
namespace uifw {
// Records what the glyph atlas asks of its textures.
struct FakeAtlasBackend : HudGlyphAtlasBackend {
    int pages = 0, uploads = 0, evict_calls = 0, clears = 0;
    bool fail_create = false;
    std::vector<std::vector<std::uint8_t>> texels; // page images (alpha), for checks
    int size = 0;
    bool create_page(int page, int page_size) override {
        if (fail_create || page != pages) return false;
        ++pages;
        size = page_size;
        texels.emplace_back(static_cast<std::size_t>(page_size) * page_size, static_cast<std::uint8_t>(0));
        for (int j = 0; j < 4; ++j) for (int i = 0; i < 4; ++i) texels.back()[static_cast<std::size_t>(j) * page_size + i] = 255;
        return true;
    }
    bool upload(int page, int x, int y, int w, int h, const std::uint8_t* alpha) override {
        ++uploads;
        if (page < 0 || page >= pages || x < 0 || y < 0 || x + w > size || y + h > size) return false;
        auto& t = texels[static_cast<std::size_t>(page)];
        for (int j = 0; j < h; ++j)
            for (int i = 0; i < w; ++i) {
                // Packed glyphs never overlap each other or the white block.
                if (t[static_cast<std::size_t>(y + j) * size + x + i] != 0) return false;
                t[static_cast<std::size_t>(y + j) * size + x + i] = alpha[static_cast<std::size_t>(j) * w + i] ? alpha[static_cast<std::size_t>(j) * w + i] : 1;
            }
        return true;
    }
    void before_evict(int) override { ++evict_calls; }
    void clear_page(int page) override {
        ++clears;
        auto& t = texels[static_cast<std::size_t>(page)];
        std::fill(t.begin(), t.end(), static_cast<std::uint8_t>(0));
        for (int j = 0; j < 4; ++j) for (int i = 0; i < 4; ++i) t[static_cast<std::size_t>(j) * size + i] = 255;
    }
};
// A binary file system for image files.
struct ImgFile { const char* name; std::vector<unsigned char> data; std::size_t at; };
std::vector<ImgFile> files;
int opens = 0;
void* open(const char* path) {
    for (auto& f : files) if (!_stricmp(f.name, path)) { f.at = 0; ++opens; return &f; }
    return nullptr;
}
void close(void*) {}
int read(void* buffer, int size, void* h) {
    auto* f = static_cast<ImgFile*>(h);
    const std::size_t left = f->data.size() - f->at;
    const int n = static_cast<int>(left < static_cast<std::size_t>(size) ? left : static_cast<std::size_t>(size));
    std::memcpy(buffer, f->data.data() + f->at, static_cast<std::size_t>(n));
    f->at += static_cast<std::size_t>(n);
    return n;
}
unsigned size(void* h) { return static_cast<unsigned>(static_cast<ImgFile*>(h)->data.size()); }
const char* find_first(const char*, int* handle) { *handle = 1; return nullptr; }
const char* find_next(int) { return nullptr; }
void find_close(int) {}
// A 3x2 RGBA PNG: red, half-transparent green, transparent blue / white, black, 0x102040C8.
const unsigned char png[] = {
    0x89,0x50,0x4E,0x47,0x0D,0x0A,0x1A,0x0A,0x00,0x00,0x00,0x0D,0x49,0x48,0x44,0x52,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x02,0x08,0x06,
    0x00,0x00,0x00,0x9D,0x74,0x66,0x1A,0x00,0x00,0x00,0x20,0x49,0x44,0x41,0x54,0x78,0x9C,0x63,0xF8,0xCF,0xC0,0xF0,0x9F,0xE1,0x3F,0x43,
    0x03,0x88,0x62,0xF8,0xFF,0xFF,0xFF,0x7F,0x06,0x06,0x86,0xFF,0x02,0x0A,0x0E,0x27,0x00,0x8B,0x81,0x0A,0xB0,0xA8,0xF1,0x23,0xCB,0x00,
    0x00,0x00,0x00,0x49,0x45,0x4E,0x44,0xAE,0x42,0x60,0x82};
// A 32-bit top-down BMP (BITMAPINFOHEADER, BI_RGB): w x h of `pixel(x, y)` (0xAARRGGBB).
std::vector<unsigned char> bmp(int w, int h, std::uint32_t (*pixel)(int, int)) {
    std::vector<unsigned char> b(54 + static_cast<std::size_t>(w) * h * 4, 0);
    auto put32 = [&](std::size_t at, std::uint32_t v) { for (int i = 0; i < 4; ++i) b[at + i] = static_cast<unsigned char>(v >> (8 * i)); };
    b[0] = 'B'; b[1] = 'M';
    put32(2, static_cast<std::uint32_t>(b.size())); put32(10, 54); put32(14, 40);
    put32(18, static_cast<std::uint32_t>(w)); put32(22, static_cast<std::uint32_t>(-h));
    b[26] = 1; b[28] = 24; // 24 bits (WIC reads 32-bit BI_RGB BMPs as opaque anyway)
    b.resize(54 + static_cast<std::size_t>(((w * 3 + 3) & ~3)) * h, 0);
    put32(2, static_cast<std::uint32_t>(b.size()));
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const std::uint32_t p = pixel(x, y);
            const std::size_t at = 54 + static_cast<std::size_t>(y) * ((w * 3 + 3) & ~3) + static_cast<std::size_t>(x) * 3;
            b[at] = static_cast<unsigned char>(p); b[at + 1] = static_cast<unsigned char>(p >> 8); b[at + 2] = static_cast<unsigned char>(p >> 16);
        }
    return b;
}
std::uint32_t bmp_pixel(int x, int y) { return 0xFF000000u | (static_cast<std::uint32_t>(x * 40) << 16) | (static_cast<std::uint32_t>(y * 40) << 8) | 0x11u; }
// TGA images: uncompressed 24-bit stored bottom row first, and RLE 32-bit top row first.
std::vector<unsigned char> tga24() {
    std::vector<unsigned char> t(18, 0);
    t[2] = 2; t[12] = 2; t[14] = 2; t[16] = 24; t[17] = 0; // 2 x 2, bottom-up
    const unsigned char rows[2][6] = {{0, 0, 255, 0, 255, 0}, {255, 0, 0, 255, 255, 255}}; // stored: bottom row (red, green), top row (blue, white)
    for (const auto& r : rows) t.insert(t.end(), r, r + 6);
    return t;
}
std::vector<unsigned char> tga32_rle() {
    std::vector<unsigned char> t(18, 0);
    t[2] = 10; t[12] = 3; t[14] = 1; t[16] = 32; t[17] = 0x28; // 3 x 1, top-down, 8 alpha bits
    const unsigned char run[] = {0x81, 10, 20, 30, 128};          // 2 pixels B=10 G=20 R=30 A=128
    const unsigned char raw[] = {0x00, 1, 2, 3, 255};              // 1 raw pixel
    t.insert(t.end(), run, run + sizeof(run));
    t.insert(t.end(), raw, raw + sizeof(raw));
    return t;
}
}

static void test_hud_ui_framework() {
    SECTION("UI framework: glyph atlas, text layout, layers, clipping, rounded and gradient boxes, sprites");
    // ---- Shelf packer: the white block first, rows, a full page.
    {
        HudAtlasPacker p(64);
        int x = -1, y = -1;
        CHECK(p.place(10, 8, x, y) && x == 5 && y == 0);       // after the 4x4 white block and a 1-pixel gap
        CHECK(p.place(40, 12, x, y) && x == 16 && y == 0);
        CHECK(p.place(20, 5, x, y) && x == 0 && y == 13);      // a new row below the tallest in the first
        CHECK(!p.place(65, 4, x, y) && !p.place(0, 4, x, y) && !p.place(4, -1, x, y));
        int placed = 0;
        while (p.place(10, 10, x, y)) ++placed;
        CHECK(placed > 10 && placed < 40);                     // until the page is full
        p.reset();
        CHECK(p.place(10, 8, x, y) && x == 5 && y == 0);
    }
    // ---- Glyph atlas through a recording backend.
    {
        uifw::FakeAtlasBackend backend;
        HudGlyphAtlas atlas(1024, 4);
        const int f = atlas.font("", 24, 700, false);
        CHECK(f >= 1 && atlas.font("", 24, 700, false) == f && atlas.font("TAHOMA", 24, 700, false) == f);
        const int fi = atlas.font("", 24, 700, true);
        CHECK(fi >= 1 && fi != f && atlas.font("Georgia", 28, 400, false) > 0);
        CHECK(!atlas.font("", 0, 700, false) && !atlas.font("", 24, 0, false) && !atlas.font(std::string(64, 'a'), 24, 400, false));
        CHECK(atlas.line_height(f) >= 20 && atlas.line_height(f) <= 30 && atlas.line_height(999) == 0);
        CHECK(atlas.advance2(f, 'A') > 10 && atlas.advance2(f, '\n') == 0 && atlas.advance2(f, 'i') < atlas.advance2(f, 'W'));
        CHECK(!atlas.glyph(f, 'A', 0)); // no backend: nothing drawn, no crash
        atlas.set_backend(&backend);
        const HudGlyph* a0 = atlas.glyph(f, 'A', 0);
        CHECK(a0 && a0->page == 0 && a0->w > 5 && a0->h > 5 && a0->adv2 == atlas.advance2(f, 'A') && backend.pages == 1 && backend.uploads == 1);
        CHECK(a0 && a0->x >= 5 && a0->oy >= 0 && a0->oy + a0->h <= atlas.line_height(f) + 2);
        const HudGlyph* again = atlas.glyph(f, 'A', 0);
        CHECK(again == a0 && backend.uploads == 1);            // cached: no GDI, no upload
        const HudGlyph* a1 = atlas.glyph(f, 'A', 1);
        CHECK(a1 && a1 != a0 && backend.uploads == 2);         // the half-pixel phase is its own glyph
        const HudGlyph* space = atlas.glyph(f, ' ', 0);
        CHECK(space && space->w == 0 && space->page == -1 && space->adv2 > 0 && backend.uploads == 2);
        CHECK(atlas.glyph(f, 0x0416, 0) && atlas.glyph(f, 0x00C9, 1) && atlas.glyph(f, 0x1F600, 0)); // Cyrillic, accents, a pair
        CHECK(atlas.glyph_count() == 6 && atlas.page_count() == 1 && atlas.evictions() == 0);
        // Many glyphs on tiny pages: pages are reused least recently used first, never more than 2.
        uifw::FakeAtlasBackend tiny_backend;
        HudGlyphAtlas tiny(64, 2);
        tiny.set_backend(&tiny_backend);
        const int big = tiny.font("", 40, 700, false);
        int drawn = 0;
        for (std::uint32_t c = 'A'; c <= 'Z'; ++c) {
            tiny.next_frame();
            if (tiny.glyph(big, c, 0)) ++drawn;
        }
        CHECK(drawn == 26 && tiny.page_count() == 2 && tiny_backend.pages == 2 && tiny.evictions() > 0 && tiny_backend.evict_calls == static_cast<int>(tiny.evictions()) &&
              tiny_backend.clears == static_cast<int>(tiny.evictions()));
        CHECK(tiny.glyph_count() < 26);                        // the evicted pages' glyphs are forgotten ...
        const std::size_t before = tiny.uploads();
        CHECK(tiny.glyph(big, 'A', 0) && tiny.uploads() == before + 1); // ... and made again when needed
        // The direct ASCII cache never hands out a glyph on an evicted or missing page.
        for (int round = 0; round < 3; ++round) {
            for (std::uint32_t c = 'A'; c <= 'Z'; ++c) {
                tiny.next_frame();
                const HudGlyph* g = tiny.glyph(big, c, round & 1);
                CHECK(g && g->page >= 0 && g->page < tiny.page_count());
            }
        }
        CHECK(tiny.glyph_count() <= 52 && tiny.page_count() == 2);
        tiny.drop_pages();
        CHECK(tiny.glyph_count() == 0 && tiny.page_count() == 0 && tiny.font_count() == 1);
        // A different backend forgets the cached ASCII glyphs (spaces included); advances stay.
        {
            uifw::FakeAtlasBackend first, second;
            HudGlyphAtlas sw(1024, 2);
            sw.set_backend(&first);
            const int sf = sw.font("", 20, 700, false);
            const int adv_a = sw.advance2(sf, 'a');
            CHECK(sw.glyph(sf, 'a', 0) && sw.glyph(sf, ' ', 0) && sw.glyph_count() == 2);
            sw.set_backend(&second);
            CHECK(sw.glyph_count() == 0 && sw.advance2(sf, 'a') == adv_a);
            const HudGlyph* g = sw.glyph(sf, 'a', 0);
            CHECK(g && g->page == 0 && second.uploads == 1 && sw.glyph_count() == 1);
            const std::uint32_t gen = sw.generation();
            sw.reset();
            CHECK(sw.generation() != gen && sw.glyph_count() == 0 && sw.font_count() == 0);
        }
        // A failing backend: no page, no glyph, no crash.
        uifw::FakeAtlasBackend broken;
        broken.fail_create = true;
        HudGlyphAtlas failing(256, 2);
        failing.set_backend(&broken);
        const int ff = failing.font("", 20, 400, false);
        CHECK(!failing.glyph(ff, 'x', 0) && !failing.ensure_page() && failing.page_count() == 0);
        atlas.reset();
        CHECK(atlas.font_count() == 0 && atlas.glyph_count() == 0);
    }
    // ---- Glyphs from the atlas line up as the whole line would: same width, nearly the same ink.
    {
        HudGlyph g;
        std::vector<std::uint8_t> alpha;
        CHECK(hud_rasterize_glyph_for_tests('B', "", 24, 700, false, 0, g, alpha) && g.w > 0 && alpha.size() == static_cast<std::size_t>(g.w) * g.h);
        CHECK(hud_rasterize_glyph_for_tests(' ', "", 24, 700, false, 0, g, alpha) && g.w == 0 && alpha.empty() && g.adv2 > 0);
        int bw = 0, bh = 0, tw = 0, th = 0;
        std::vector<std::uint8_t> line;
        const std::wstring word = L"Bloodlines";
        CHECK(hud_d3d9_rasterize_text_for_tests(word, "", 24, 700, false, bw, bh, tw, th, line));
        long line_ink = 0, glyph_ink = 0;
        for (const std::uint8_t a : line) line_ink += a;
        int pen2 = 2; // the line renderer's 2-half-pixel margin
        int sum2 = 0;
        for (const wchar_t c : word) {
            CHECK(hud_rasterize_glyph_for_tests(static_cast<std::uint32_t>(c), "", 24, 700, false, pen2 & 1, g, alpha));
            for (const std::uint8_t a : alpha) glyph_ink += a;
            pen2 += g.adv2;
            sum2 += g.adv2;
        }
        CHECK((sum2 + 1) / 2 == tw);                           // measuring and drawing agree with the old renderer
        CHECK(line_ink > 0 && std::labs(glyph_ink - line_ink) * 10 < line_ink);
    }
    // ---- Layout: line breaks, wrapping after spaces, long words, trailing spaces, pairs kept whole.
    {
        HudGlyphAtlas& atlas = hud_glyph_atlas();
        const int f = atlas.font("", 20, 700, false);
        std::vector<HudTextLine> lines;
        auto adv = [&](const std::wstring& s) { int w = 0; for (const wchar_t c : s) w += atlas.advance2(f, c); return w; };
        auto text_of = [&](const std::wstring& s, const HudTextLine& l) { return s.substr(static_cast<std::size_t>(l.start), static_cast<std::size_t>(l.end - l.start)); };
        const std::wstring hello = L"Hello world";
        CHECK(hud_layout_text(atlas, f, hello.c_str(), static_cast<int>(hello.size()), 0, lines) == adv(hello) && lines.size() == 1 &&
              lines[0].start == 0 && lines[0].end == 11);
        const std::wstring two = L"Blood\nPool  ";
        hud_layout_text(atlas, f, two.c_str(), static_cast<int>(two.size()), 0, lines);
        CHECK(lines.size() == 2 && text_of(two, lines[0]) == L"Blood" && text_of(two, lines[1]) == L"Pool" && lines[1].width2 == adv(L"Pool"));
        const std::wstring para = L"The Prince of Los Angeles awaits you";
        const int room = adv(L"The Prince of ") + 2; // "The Prince of" fits, "Los" does not
        const int widest = hud_layout_text(atlas, f, para.c_str(), static_cast<int>(para.size()), room, lines);
        CHECK(lines.size() >= 3 && text_of(para, lines[0]) == L"The Prince of" && lines[0].width2 == adv(L"The Prince of"));
        bool fits = true;
        for (const auto& l : lines) fits = fits && l.width2 <= room && (l.end == l.start || para[static_cast<std::size_t>(l.end - 1)] != L' ');
        CHECK(fits && widest <= room);
        const std::wstring longword = L"Antediluvian";
        hud_layout_text(atlas, f, longword.c_str(), static_cast<int>(longword.size()), adv(L"Ante"), lines);
        CHECK(lines.size() >= 3 && lines[0].end - lines[0].start >= 1);
        std::wstring joined;
        for (const auto& l : lines) joined += text_of(longword, l);
        CHECK(joined == longword);                             // broken before the letter that does not fit, nothing lost
        const std::wstring pair = L"ab\U0001F600cd";
        hud_layout_text(atlas, f, pair.c_str(), static_cast<int>(pair.size()), 1, lines); // every character on its own line
        bool whole = true;
        for (const auto& l : lines) whole = whole && !(pair[static_cast<std::size_t>(l.start)] >= 0xDC00 && pair[static_cast<std::size_t>(l.start)] <= 0xDFFF);
        CHECK(whole && lines.size() == 5);
        // Chinese: between any two characters, but no line starts with a full stop or ends with an opening quote,
        // and a word in Latin letters stays whole.
        {
            const std::wstring han = L"\u4F60\u597D\u3002\u6211\u5728 Los Angeles \u7B49\u4F60";
            const std::size_t latin = han.find(L"Los");
            for (int extra = 0; extra < 120; extra += 7) {
                hud_layout_text(atlas, f, han.c_str(), static_cast<int>(han.size()), adv(L"Angeles") + 2 + extra, lines);
                std::wstring all;
                bool good = lines.size() >= 2;
                for (const auto& l : lines) {
                    all += text_of(han, l);
                    good = good && han[static_cast<std::size_t>(l.start)] != L'\u3002' && l.width2 <= adv(L"Angeles") + 2 + extra &&
                           (l.start <= static_cast<int>(latin) || l.start == static_cast<int>(latin) + 4 || l.start >= static_cast<int>(latin) + 12);
                }
                CHECK(good);
                all.erase(std::remove(all.begin(), all.end(), L' '), all.end());
                std::wstring want = han;
                want.erase(std::remove(want.begin(), want.end(), L' '), want.end());
                CHECK(all == want);
            }
            const std::wstring quote = L"\u4ED6\u8BF4\u201C\u597D";
            hud_layout_text(atlas, f, quote.c_str(), 4, adv(L"\u4ED6\u8BF4\u201C"), lines);
            CHECK(lines.size() == 2 && lines[0].end == 2 && lines[1].start == 2);
        }
        const std::wstring blank = L"a\n\nb";
        hud_layout_text(atlas, f, blank.c_str(), static_cast<int>(blank.size()), 0, lines);
        CHECK(lines.size() == 3 && lines[1].width2 == 0);
        // Trailing spaces overflowing max_width do not create a ghost empty line or double a following newline.
        const std::wstring trail = L"Hello   ";
        hud_layout_text(atlas, f, trail.c_str(), static_cast<int>(trail.size()), adv(L"Hello") + 1, lines);
        CHECK(lines.size() == 1 && text_of(trail, lines[0]) == L"Hello");
        const std::wstring trail_nl = L"Hello   \nHi";
        hud_layout_text(atlas, f, trail_nl.c_str(), static_cast<int>(trail_nl.size()), adv(L"Hello") + 1, lines);
        CHECK(lines.size() == 2 && text_of(trail_nl, lines[0]) == L"Hello" && text_of(trail_nl, lines[1]) == L"Hi");
        const std::wstring trail_nl2 = L"Hello   \n\nHi";
        hud_layout_text(atlas, f, trail_nl2.c_str(), static_cast<int>(trail_nl2.size()), adv(L"Hello") + 1, lines);
        CHECK(lines.size() == 3 && text_of(trail_nl2, lines[0]) == L"Hello" && lines[1].width2 == 0 && text_of(trail_nl2, lines[2]) == L"Hi");
        CHECK(hud_layout_text(atlas, f, L"", 0, 0, lines) == 0 && lines.empty());
        CHECK(hud_line_advance(20, 1.5f) == 30 && hud_line_advance(20, 0.0f) == 20 && hud_line_advance(1, 0.5f) == 1);
        // Measuring: one line as the old whole-line renderer, blocks with line spacing.
        int w = 0, h = 0, n = 0, bw = 0, bh = 0, tw = 0, th = 0;
        std::vector<std::uint8_t> alpha;
        CHECK(hud_measure_text_px(L"Blood: 10", "", 24, 700, false, 0, 1.0f, w, h, &n) && n == 1);
        CHECK(hud_d3d9_rasterize_text_for_tests(L"Blood: 10", "", 24, 700, false, bw, bh, tw, th, alpha) && w == tw && h == th);
        CHECK(hud_measure_text_px(L"one\ntwo\nthree", "", 24, 700, false, 0, 1.5f, w, h, &n) && n == 3 && h == th + 2 * hud_line_advance(th, 1.5f));
        CHECK(hud_measure_text_px(L"", "", 24, 700, false, 0, 1.0f, w, h, &n) && w == 0 && h == 0 && n == 0);
        // The public measure: UTF-8, defaults, validation.
        int pw = 0, ph = 0, plines = 0;
        CHECK(hud_measure_text("Blood: 10", 24, nullptr, 0, 0, 0, 1.0f, pw, ph, &plines) && pw == tw && ph == th && plines == 1);
        CHECK(hud_measure_text("The Prince of Los Angeles awaits you", 20, "", 0, 0, 120, 1.0f, pw, ph, &plines) && plines >= 2 && pw <= 120);
        CHECK(hud_measure_text("\xC3\x89lys\xC3\xA9" "e", 20, "Georgia", 400, BLSE_FONT_ITALIC, 0, 1.0f, pw, ph) && pw > 20);
        CHECK(!hud_measure_text(nullptr, 24, nullptr, 0, 0, 0, 1, pw, ph) && !hud_measure_text("x", 7, nullptr, 0, 0, 0, 1, pw, ph) &&
              !hud_measure_text("x", 24, "bad/face", 0, 0, 0, 1, pw, ph) && !hud_measure_text("x", 24, nullptr, 50, 0, 0, 1, pw, ph) &&
              !hud_measure_text("x", 24, nullptr, 0, 8, 0, 1, pw, ph) && !hud_measure_text("x", 24, nullptr, 0, 0, -1, 1, pw, ph) &&
              !hud_measure_text("x", 24, nullptr, 0, 0, 0, 5.0f, pw, ph) &&
              !hud_measure_text(std::string(max_hud_text_bytes + 1, 'x').c_str(), 24, nullptr, 0, 0, 0, 1, pw, ph));
    }
    // ---- Rounded boxes and gradients (geometry).
    {
        std::vector<float> o;
        hud_rounded_rect_outline(100, 40, 0, o);
        CHECK(o.size() == 8 && o[0] == -50 && o[1] == -20 && o[4] == 50 && o[5] == 20);
        hud_rounded_rect_outline(100, 40, 10, o);
        const int n = static_cast<int>(o.size() / 2);
        float area2 = 0, max_x = -1e9f, max_y = -1e9f;
        bool inside = true;
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n;
            area2 += o[2 * i] * o[2 * j + 1] - o[2 * j] * o[2 * i + 1];
            inside = inside && std::fabs(o[2 * i]) <= 50.001f && std::fabs(o[2 * i + 1]) <= 20.001f;
            max_x = (std::max)(max_x, o[2 * i]);
            max_y = (std::max)(max_y, o[2 * i + 1]);
        }
        CHECK(n > 12 && inside && area2 > 0 && std::fabs(max_x - 50) < 1e-3f && std::fabs(max_y - 20) < 1e-3f); // clockwise on screen
        CHECK(std::fabs(area2 / 2 - (100.0f * 40 - (4 - 3.14159f) * 100)) < 40);                                // corners cut by quarter circles
        hud_rounded_rect_outline(20, 10, 50, o);              // the radius is clamped to half the smaller side
        bool clamped = true;
        for (std::size_t i = 0; i + 1 < o.size(); i += 2) clamped = clamped && std::fabs(o[i]) <= 10.001f && std::fabs(o[i + 1]) <= 5.001f;
        CHECK(clamped && o.size() > 8);
        hud_rounded_rect_outline(0, 10, 2, o);
        CHECK(o.empty());

        CHECK(hud_lerp_color(0xFF000000u, 0xFFFFFFFFu, 0.5f) == 0xFF808080u && hud_lerp_color(0x10203040u, 0xFFFFFFFFu, 0.0f) == 0x10203040u &&
              hud_lerp_color(0x10203040u, 0xFFFFFFFFu, 1.0f) == 0xFFFFFFFFu);
        std::vector<HudD3D9ColorVertex> v;
        const std::uint32_t red = 0xFFFF0000u, blue = 0xFF0000FFu;
        const std::uint32_t vertical[4] = {red, red, blue, blue};
        hud_gradient_rect(v, 10, 10, 110, 60, vertical);
        CHECK(v.size() == 6 && v[0].color == red && v[2].color == blue && v[0].x == 9.5f);
        v.clear();
        hud_aa_box_fill(v, 200, 100, 120, 60, 12, 0, vertical);
        bool finite = true, clear_edge = false;
        float top_y = 1e9f, bottom_y = -1e9f;
        std::uint32_t top_c = 0, bottom_c = 0;
        for (const auto& p : v) {
            finite = finite && std::isfinite(p.x) && std::isfinite(p.y);
            if ((p.color >> 24) == 0) { clear_edge = true; continue; }
            if (p.y < top_y) { top_y = p.y; top_c = p.color; }
            if (p.y > bottom_y) { bottom_y = p.y; bottom_c = p.color; }
        }
        CHECK(!v.empty() && v.size() % 3 == 0 && finite && clear_edge);
        CHECK(((top_c >> 16) & 0xFF) > 0xF0 && (top_c & 0xFF) < 0x10 && ((bottom_c >> 16) & 0xFF) < 0x10 && (bottom_c & 0xFF) > 0xF0);
        v.clear();
        const std::uint32_t solid[4] = {red, red, red, red};
        hud_aa_box_fill(v, 200, 100, 120, 60, 0, 30, solid);  // turned, square
        CHECK(!v.empty() && v.size() % 3 == 0);
        v.clear();
        hud_aa_box_border(v, 200, 100, 120, 60, 12, 15, red);
        CHECK(!v.empty() && v.size() % 3 == 0);
        v.clear();
        const std::uint32_t none[4] = {0, 0, 0, 0};
        hud_aa_box_fill(v, 200, 100, 120, 60, 12, 0, none);
        hud_aa_box_border(v, 200, 100, 0, 60, 12, 0, red);
        CHECK(v.empty());
        // Clicks follow the rounded shape (also turned).
        CHECK(point_in_rounded_rect(100, 100, 100, 50, 20, 0, 100, 100) && point_in_rounded_rect(100, 100, 100, 50, 20, 0, 52, 100));
        CHECK(!point_in_rounded_rect(100, 100, 100, 50, 20, 0, 51, 76));  // the cut corner
        CHECK(point_in_rounded_rect(100, 100, 100, 50, 0, 0, 51, 76));    // square: the corner is in
        CHECK(!point_in_rounded_rect(100, 100, 100, 50, 20, 0, 151, 100));
        CHECK(point_in_rounded_rect(100, 100, 100, 20, 5, 90, 100, 145) && !point_in_rounded_rect(100, 100, 100, 20, 5, 90, 145, 100));
        HudGradient g = HudGradient::none;
        CHECK(parse_gradient("Vertical", g) && g == HudGradient::vertical && parse_gradient("horizontal", g) && g == HudGradient::horizontal &&
              parse_gradient("none", g) && g == HudGradient::none && !parse_gradient("diagonal", g) && !parse_gradient(nullptr, g));
    }
    // ---- Layers, clipping, element limits and the new setters.
    {
        HudOverlay hud;
        hud.set_screen_size(1000, 500);
        std::string id;
        Owner owner = 0;
        CHECK(hud.set_box(1, "panel", 0.1f, 0.1f, 0.5f, 0.5f, 0x202020FFu, 0) == HudSet::ok);
        CHECK(hud.set_box(1, "tooltip", 0.2f, 0.2f, 0.1f, 0.1f, 0xFFFFFFFFu, 0) == HudSet::ok);
        CHECK(hud.set_box(2, "other", 0.2f, 0.2f, 0.1f, 0.1f, 0xFF0000FFu, 0) == HudSet::ok);
        for (const char* e : {"panel", "tooltip"}) CHECK(hud.set_clickable(1, e, true));
        CHECK(hud.set_clickable(2, "other", true));
        auto order_ids = [&]() {
            std::string s;
            for (const std::size_t i : hud.draw_order()) s += hud.elements()[i].id + " ";
            return s;
        };
        CHECK(order_ids() == "panel tooltip other ");          // creation order while all layers are 0
        CHECK(hud.hit_test(0.25f, 0.25f, id, owner) && id == "other" && owner == 2);
        CHECK(hud.set_z(1, "tooltip", 100) && order_ids() == "panel other tooltip ");
        CHECK(hud.hit_test(0.25f, 0.25f, id, owner) && id == "tooltip" && owner == 1);
        CHECK(hud.set_z(1, "panel", 100) && order_ids() == "other panel tooltip "); // equal layers keep creation order
        CHECK(hud.set_z(1, "panel", -5) && order_ids() == "panel other tooltip ");
        CHECK(!hud.set_z(1, "missing", 1) && !hud.set_z(1, "panel", max_hud_z + 1) && !hud.set_z(1, "panel", min_hud_z - 1));
        CHECK(hud.set(1, "panel", "now text", 0.1f, 0.1f, 0xFFFFFFFFu, 20) == HudSet::ok && hud.find(1, "panel")->z == -5); // kept when set again
        CHECK(hud.set_box(1, "panel", 0.1f, 0.1f, 0.5f, 0.5f, 0x202020FFu, 0) == HudSet::ok);
        CHECK(hud.remove(2, "other") && order_ids() == "panel tooltip ");
        // Clipping: a list row scrolled out of its list's rectangle is not clicked; what is below is.
        CHECK(hud.set_box(1, "row", 0.15f, 0.55f, 0.3f, 0.1f, 0x404040FFu, 0) == HudSet::ok && hud.set_clickable(1, "row", true));
        CHECK(hud.hit_test(0.3f, 0.62f, id, owner) && id == "row");
        CHECK(hud.set_clip(1, "row", 0.1f, 0.1f, 0.5f, 0.5f));    // the list: y 0.1 .. 0.6
        CHECK(hud.hit_test(0.3f, 0.58f, id, owner) && id == "row");
        CHECK(!hud.hit_test(0.3f, 0.62f, id, owner) && id.empty()); // below the list: nothing (the panel ends at 0.6)
        CHECK(HudOverlay::inside_clip(*hud.find(1, "row"), 0.3f, 0.58f) && !HudOverlay::inside_clip(*hud.find(1, "row"), 0.3f, 0.61f));
        CHECK(!hud.set_clip(1, "row", 0, 0, 0, 0.5f) && !hud.set_clip(1, "row", -2, 0, 1, 1) && !hud.set_clip(1, "row", 0, 0, 3.5f, 1) &&
              !hud.set_clip(1, "nope", 0, 0, 1, 1) && !hud.set_clip(1, "row", std::numeric_limits<float>::quiet_NaN(), 0, 1, 1));
        CHECK(hud.clear_clip(1, "row") && !hud.find(1, "row")->has_clip && hud.hit_test(0.3f, 0.62f, id, owner) && id == "row");
        CHECK(!hud.clear_clip(1, "nope"));
        // Rounded corners: clicks miss the cut corners.
        CHECK(hud.set_box(1, "card", 0.7f, 0.1f, 0.2f, 0.2f, 0x303030FFu, 0) == HudSet::ok && hud.set_clickable(1, "card", true));
        CHECK(hud.hit_test(0.701f, 0.102f, id, owner) && id == "card");
        CHECK(hud.set_corner_radius(1, "card", 0.05f) && hud.find(1, "card")->corner_radius == 0.05f);
        CHECK(!hud.hit_test(0.701f, 0.102f, id, owner) && hud.hit_test(0.8f, 0.2f, id, owner) && id == "card");
        CHECK(!hud.set_corner_radius(1, "card", 0.6f) && !hud.set_corner_radius(1, "card", -0.1f));
        CHECK(hud.set(1, "label", "x", 0, 0, 0xFFFFFFFFu, 20) == HudSet::ok && !hud.set_corner_radius(1, "label", 0.01f));
        CHECK(hud.set_input(1, "field", 0.1f, 0.8f, 0.3f, 0.05f, "", 20, 64, 0, 0, 0xFFFFFFFFu) == HudSet::ok && hud.set_corner_radius(1, "field", 0.01f));
        // Gradients (boxes only).
        CHECK(hud.set_gradient(1, "card", HudGradient::vertical, 0x000000FFu) && hud.find(1, "card")->gradient == HudGradient::vertical &&
              hud.find(1, "card")->color2 == 0x000000FFu);
        CHECK(hud.set_gradient(1, "card", HudGradient::none, 0x123456FFu) && hud.find(1, "card")->color2 == 0);
        CHECK(!hud.set_gradient(1, "label", HudGradient::horizontal, 0xFFu) && !hud.set_gradient(1, "card", static_cast<HudGradient>(7), 0xFFu));
        // Wrapping (text only).
        CHECK(hud.set_wrap(1, "label", 0.25f, 1.25f) && hud.find(1, "label")->wrap_width == 0.25f && hud.find(1, "label")->line_spacing == 1.25f);
        CHECK(!hud.set_wrap(1, "label", 1.5f, 1) && !hud.set_wrap(1, "label", 0.2f, 0.1f) && !hud.set_wrap(1, "card", 0.2f, 1));
        // Longer texts (quest and item descriptions).
        CHECK(hud.set(1, "desc", std::string(max_hud_text_bytes, 'a').c_str(), 0, 0, 0xFFFFFFFFu, 16) == HudSet::ok);
        // Sprites: paths, UVs, rotation, size.
        CHECK(hud.set_sprite(1, "icon", "materials/mymod/icons/sword.png", 0.1f, 0.1f, 0.05f, 0.08f, 0xFFFFFFFFu) == HudSet::ok);
        const HudElement* icon = hud.find(1, "icon");
        CHECK(icon && icon->kind == HudKind::sprite && icon->path == "materials/mymod/icons/sword.png" && icon->u1 == 1 && icon->v1 == 1);
        float w = 0, h = 0;
        CHECK(hud.size_of(1, "icon", w, h) && w == 0.05f && h == 0.08f);
        CHECK(hud.set_sprite_uv(1, "icon", 0.25f, 0.5f, 0.5f, 0.75f) && hud.find(1, "icon")->u0 == 0.25f && hud.find(1, "icon")->v1 == 0.75f);
        CHECK(hud.set_sprite(1, "icon", "materials/mymod/icons/sword.png", 0.2f, 0.1f, 0.05f, 0.08f, 0xFFFFFFFFu) == HudSet::ok &&
              hud.find(1, "icon")->u0 == 0.25f);              // the same image: its part stays
        CHECK(hud.set_sprite(1, "icon", "sprites/shield.TGA", 0.2f, 0.1f, 0.05f, 0.08f, 0xFFFFFFFFu) == HudSet::ok &&
              hud.find(1, "icon")->u0 == 0 && hud.find(1, "icon")->u1 == 1); // another image: all of it
        CHECK(!hud.set_sprite_uv(1, "icon", 0, 0, 5, 1) && !hud.set_sprite_uv(1, "card", 0, 0, 1, 1));
        CHECK(hud.set_rotation(1, "icon", 45) && hud.set_clickable(1, "icon", true));
        for (const char* bad : {"", "/abs.png", "\\abs.png", "c:/x.png", "../up.png", "a/../b.png", "noext", "image.vtf", "bad|char.png"})
            CHECK(hud.set_sprite(1, "icon2", bad, 0, 0, 0.1f, 0.1f, 0xFFFFFFFFu) == HudSet::invalid);
        CHECK(valid_sprite_path("ui/My Icons/item 01.jpeg") && valid_sprite_path("a.GIF") && valid_sprite_path("b.tiff") && !valid_sprite_path(nullptr) &&
              !valid_sprite_path(std::string(260, 'a').append(".png").c_str()));
        // The element limit is 1024 now; the O(1) hash index, clickable order, in-menus count and layout version stay consistent.
        HudOverlay many;
        many.set_screen_size(1920, 1080);
        for (int i = 0; i < static_cast<int>(max_hud_elements); ++i)
            CHECK(many.set_box(3, ("b" + std::to_string(i)).c_str(), 0, 0, 0.1f, 0.1f, 0xFFu, 0) == HudSet::ok || (std::printf("at %d\n", i), false));
        CHECK(many.elements().size() == 1024 && many.set_box(3, "one more", 0, 0, 0.1f, 0.1f, 0xFFu, 0) == HudSet::full);
        CHECK(!many.has_in_menus() && many.set_in_menus(3, "b5", true) && many.has_in_menus());
        CHECK(many.set_z(3, "b0", 1) && many.draw_order().back() == 0 && many.draw_order().front() == 1);
        CHECK(many.set_z(3, "b0", 0) && many.draw_order().front() == 0 && many.draw_order().back() == 1023);
        const std::uint32_t v_before = many.layout_version();
        CHECK(many.set_box(3, "b10", 0, 0, 0.1f, 0.1f, 0x112233FFu, 0) == HudSet::ok && many.layout_version() == v_before); // color-only update keeps layout_version
        CHECK(many.set_clickable(3, "b512", true) && many.layout_version() != v_before);
        {
            std::string hid;
            Owner hown = 0;
            CHECK(many.hit_test(0.05f, 0.05f, hid, hown) && hid == "b512" && hown == 3);
        }
        // Remove half the elements, re-insert new ids up to 1024, verify hash index and counts stay exact.
        for (int i = 0; i < 1024; i += 2) CHECK(many.remove(3, ("b" + std::to_string(i)).c_str()));
        CHECK(many.elements().size() == 512 && many.has_in_menus() && !many.find(3, "b512"));
        for (int i = 0; i < 512; ++i) CHECK(many.set_box(4, ("c" + std::to_string(i)).c_str(), 0.2f, 0.2f, 0.1f, 0.1f, 0xFFu, 0) == HudSet::ok);
        CHECK(many.elements().size() == 1024 && many.find(3, "b5") != nullptr && many.find(4, "c511") != nullptr);
        many.remove_owner(3);
        CHECK(many.elements().size() == 512 && !many.has_in_menus() && many.find(3, "b5") == nullptr && many.find(4, "c0") != nullptr);
        many.remove_owner(4);
        CHECK(many.elements().empty() && many.draw_order().empty());
        // layout_version (the idle hover cache's key) moves on every change a hit test can see, and only then.
        {
            HudOverlay lv;
            lv.set_screen_size(1000, 1000);
            CHECK(lv.set(1, "t", "Hello", 0.1f, 0.1f, 0xFFFFFFFFu, 20) == HudSet::ok && lv.set_clickable(1, "t", true));
            std::uint32_t v = lv.layout_version();
            CHECK(lv.set(1, "t", "Hello", 0.1f, 0.1f, 0x00FF00FFu, 20) == HudSet::ok && lv.layout_version() == v); // color only
            CHECK(lv.set(1, "t", "Hello!", 0.1f, 0.1f, 0x00FF00FFu, 20) == HudSet::ok && lv.layout_version() != v);
            const HudElement* te = lv.find(1, "t");
            CHECK(te && te->text == L"Hello!" && te->text_wide == 0 && te->layout_font == 0);
            v = lv.layout_version();
            CHECK(lv.set(1, "t", "H\xC3\xA9llo", 0.1f, 0.1f, 0x00FF00FFu, 20) == HudSet::ok && lv.layout_version() != v); // non-ASCII
            te = lv.find(1, "t");
            CHECK(te && te->text == L"H\x00E9llo");
            v = lv.layout_version();
            CHECK(lv.set(1, "t", "H\xC3\xA9llo", 0.1f, 0.1f, 0x00FF00FFu, 20) == HudSet::ok && lv.layout_version() == v); // same non-ASCII
            CHECK(lv.set_font(1, "t", "Georgia", 400, 0) && lv.layout_version() != v);
            v = lv.layout_version();
            CHECK(lv.set_font(1, "t", "Georgia", 400, 0) && lv.layout_version() == v); // unchanged font
            CHECK(lv.set_align(1, "t", HudAlign::center) && lv.layout_version() != v);
            v = lv.layout_version();
            lv.set_menus_only(true);
            CHECK(lv.layout_version() != v);
            v = lv.layout_version();
            lv.set_menus_only(true);
            CHECK(lv.layout_version() == v);
            lv.set_menus_only(false);
            lv.note_layout_changed();
            CHECK(lv.layout_version() != v);
            // A hovered (clickable) box that goes away, or stops being clickable, is no longer hit.
            CHECK(lv.set_box(1, "b", 0.5f, 0.5f, 0.2f, 0.2f, 0xFFu, 0) == HudSet::ok && lv.set_clickable(1, "b", true));
            std::string hid;
            Owner hown = 0;
            CHECK(lv.hit_test(0.6f, 0.6f, hid, hown) && hid == "b");
            v = lv.layout_version();
            CHECK(lv.set_clickable(1, "b", false) && lv.layout_version() != v && !lv.hit_test(0.6f, 0.6f, hid, hown));
            CHECK(lv.set_clickable(1, "b", true) && lv.hit_test(0.6f, 0.6f, hid, hown));
            v = lv.layout_version();
            CHECK(lv.remove(1, "b") && lv.layout_version() != v && !lv.hit_test(0.6f, 0.6f, hid, hown) && hid.empty());
            // A kind change away from an input drops it from the clickable order.
            CHECK(lv.set_input(1, "in", 0.5f, 0.5f, 0.2f, 0.1f, "x", 20, 10, 0x000000FFu, 0xFFFFFFFFu, 0xFFFFFFFFu) == HudSet::ok);
            CHECK(lv.hit_test(0.55f, 0.55f, hid, hown) && hid == "in");
            CHECK(lv.set_box(1, "in", 0.5f, 0.5f, 0.2f, 0.1f, 0xFFu, 0) == HudSet::ok && !lv.hit_test(0.55f, 0.55f, hid, hown));
        }
        // Atlas generation increments on reset so cached element font ids and layouts invalidate cleanly.
        const std::uint32_t gen0 = hud_glyph_atlas().generation();
        hud_glyph_atlas().reset();
        CHECK(hud_glyph_atlas().generation() != gen0);
    }
    // ---- Image files: WIC formats and TGA by BLSE; mipmaps; sizes through the file system.
    {
        int w = 0, h = 0;
        std::vector<std::uint32_t> px;
        CHECK(hud_decode_image(uifw::png, sizeof(uifw::png), w, h, px) && w == 3 && h == 2 && px.size() == 6);
        CHECK(px.size() == 6 && px[0] == 0xFFFF0000u && px[1] == 0x8000FF00u && (px[2] >> 24) == 0 && px[3] == 0xFFFFFFFFu && px[4] == 0xFF000000u &&
              px[5] == 0xC8102040u);                         // straight (not premultiplied) alpha
        const std::vector<unsigned char> b = uifw::bmp(4, 3, uifw::bmp_pixel);
        CHECK(hud_decode_image(b.data(), b.size(), w, h, px) && w == 4 && h == 3 && px.size() == 12 && px[0] == uifw::bmp_pixel(0, 0) &&
              px[11] == uifw::bmp_pixel(3, 2));
        const std::vector<unsigned char> t24 = uifw::tga24();
        CHECK(hud_decode_image(t24.data(), t24.size(), w, h, px) && w == 2 && h == 2 && px.size() == 4);
        CHECK(px.size() == 4 && px[0] == 0xFF0000FFu && px[1] == 0xFFFFFFFFu && px[2] == 0xFFFF0000u && px[3] == 0xFF00FF00u); // top row first
        const std::vector<unsigned char> t32 = uifw::tga32_rle();
        CHECK(hud_decode_image(t32.data(), t32.size(), w, h, px) && w == 3 && h == 1 && px.size() == 3);
        CHECK(px.size() == 3 && px[0] == 0x801E140Au && px[1] == 0x801E140Au && px[2] == 0xFF030201u);
        std::vector<unsigned char> cut(t32.begin(), t32.end() - 3);
        CHECK(!hud_decode_image(cut.data(), cut.size(), w, h, px) && w == 0 && px.empty()); // truncated RLE
        const unsigned char junk[] = "not an image at all, really not";
        CHECK(!hud_decode_image(junk, sizeof(junk), w, h, px) && !hud_decode_image(nullptr, 10, w, h, px));
        // Mipmaps weigh colors by alpha (no dark fringes around icons).
        std::vector<std::uint32_t> src = {0xFFFF0000u, 0x00000000u, 0x00000000u, 0x00000000u}, mip;
        int mw = 0, mh = 0;
        hud_mip_down(src, 2, 2, mip, mw, mh);
        CHECK(mw == 1 && mh == 1 && mip.size() == 1 && mip[0] == 0x40FF0000u);
        src.assign(static_cast<std::size_t>(5) * 3, 0xFF204060u);
        hud_mip_down(src, 5, 3, mip, mw, mh);
        CHECK(mw == 2 && mh == 1 && mip[0] == 0xFF204060u && mip[1] == 0xFF204060u);
        // Sizes through the game's file system (cached: read once).
        uifw::files.clear();
        uifw::files.push_back({"materials/ui/gem.png", std::vector<unsigned char>(uifw::png, uifw::png + sizeof(uifw::png)), 0});
        uifw::files.push_back({"materials/ui/frame.tga", uifw::tga24(), 0});
        uifw::files.push_back({"materials/ui/broken.png", std::vector<unsigned char>(junk, junk + sizeof(junk)), 0});
        const GameFileFunctions fns = {uifw::open, uifw::close, uifw::read, uifw::size, uifw::find_first, uifw::find_next, uifw::find_close};
        set_game_file_functions(&fns, GetCurrentThreadId());
        uifw::opens = 0;
        CHECK(hud_image_file_size("materials/ui/gem.png", w, h) && w == 3 && h == 2 && uifw::opens == 1);
        CHECK(hud_image_file_size("MATERIALS/UI/GEM.PNG", w, h) && w == 3 && uifw::opens == 1);
        CHECK(hud_image_file_size("materials/ui/frame.tga", w, h) && w == 2 && h == 2);
        CHECK(!hud_image_file_size("materials/ui/broken.png", w, h) && w == 0 && !hud_image_file_size("materials/ui/missing.png", w, h));
        CHECK(!hud_image_file_size("../escape.png", w, h) && !hud_image_file_size(nullptr, w, h));
        // Prepared on another thread: the good ones are ready, a broken file is left to its first draw.
        CHECK(hud_prepared_images(true) == 0 && hud_prepare_image_file("materials/ui/gem.png") && hud_prepare_image_file("Materials\\UI\\gem.png"));
        CHECK(hud_prepare_image_file("materials/ui/frame.tga") && hud_prepare_image_file("materials/ui/broken.png"));
        CHECK(!hud_prepare_image_file("materials/ui/missing.png") && !hud_prepare_image_file("../escape.png") && !hud_prepare_image_file(nullptr));
        CHECK(hud_prepared_images(true) == 2);
        // Python: blse.hud_image_size.
        fake::reset();
        py::Api api = fake::api();
        MessageBus bus;
        {
            PythonModule mod(api, bus, {"0.8", nullptr}, capture);
            CHECK(mod.install());
            Object* r = fake::call("hud_image_size", {fake::str("materials/ui/gem.png")});
            CHECK(r && fake::as(r)->kind == fake::k_tuple && fake::as(r)->items.size() == 2 && as_int(fake::as(r)->items[0]) == 3 &&
                  as_int(fake::as(r)->items[1]) == 2);
            py::decref(r);
            r = fake::call("hud_image_size", {fake::str("materials/ui/missing.png")});
            CHECK(r == &fake::none_obj);
            py::decref(r);
        }
        fake::reset();
        set_game_file_functions(nullptr, 0);
        uifw::files.clear();
    }
    // ---- Python bindings.
    {
        fake::reset();
        py::Api api = fake::api();
        MessageBus bus;
        PythonModule mod(api, bus, {"0.8", nullptr}, capture);
        CHECK(mod.install());
        HudOverlay ph;
        mod.set_hud(&ph);
        using fake::real;
        auto ok = [](Object* r) { const bool one = as_int(r) == 1; py::decref(r); return one; };
        auto zero = [](Object* r) { const bool z = as_int(r) == 0; py::decref(r); return z; };
        CHECK(ok(fake::call("hud_box", {fake::str("bg"), real(0.1), real(0.1), real(0.5), real(0.5)})));
        CHECK(ok(fake::call("hud_z", {fake::str("bg"), fake::integer(-3)})) && ph.find(python_owner, "bg")->z == -3);
        CHECK(zero(fake::call("hud_z", {fake::str("nope"), fake::integer(1)})));
        CHECK(!fake::call("hud_z", {fake::str("bg"), fake::integer(20000)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(ok(fake::call("hud_clip", {fake::str("bg"), real(0.1), real(0.2), real(0.3), real(0.4)})) && ph.find(python_owner, "bg")->has_clip &&
              ph.find(python_owner, "bg")->clip_h == 0.4f);
        CHECK(ok(fake::call("hud_clip", {fake::str("bg")})) && !ph.find(python_owner, "bg")->has_clip);
        CHECK(!fake::call("hud_clip", {fake::str("bg"), real(0.1), real(0.2), real(0.0), real(0.4)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(ok(fake::call("hud_corner_radius", {fake::str("bg"), real(0.01)})) && ph.find(python_owner, "bg")->corner_radius == 0.01f);
        CHECK(!fake::call("hud_corner_radius", {fake::str("bg"), real(0.9)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(ok(fake::call("hud_gradient", {fake::str("bg"), fake::str("#000000C0")})) && ph.find(python_owner, "bg")->gradient == HudGradient::vertical &&
              ph.find(python_owner, "bg")->color2 == 0x000000C0u);
        CHECK(ok(fake::call("hud_gradient", {fake::str("bg"), fake::str("#FF0000"), fake::str("horizontal")})) &&
              ph.find(python_owner, "bg")->gradient == HudGradient::horizontal);
        CHECK(ok(fake::call("hud_gradient", {fake::str("bg"), &fake::none_obj})) && ph.find(python_owner, "bg")->gradient == HudGradient::none);
        CHECK(!fake::call("hud_gradient", {fake::str("bg"), fake::str("#FF0000"), fake::str("diagonal")}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("hud_gradient", {fake::str("bg"), fake::str("red")}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(ok(fake::call("hud_set", {fake::str("quest"), fake::str("Find the Ankaran sarcophagus.\nSpeak with Beckett."), real(0.1), real(0.1)})));
        CHECK(ok(fake::call("hud_wrap", {fake::str("quest"), real(0.3), real(1.2)})) && ph.find(python_owner, "quest")->wrap_width == 0.3f);
        CHECK(zero(fake::call("hud_wrap", {fake::str("bg"), real(0.3)})));
        CHECK(!fake::call("hud_wrap", {fake::str("quest"), real(1.3)}) && fake::error == fake::p_value_error); fake::ErrClear();
        // Measuring: None until the screen size is known, then fractions of it.
        Object* r = fake::call("hud_measure_text", {fake::str("Blood: 10")});
        CHECK(r == &fake::none_obj);
        py::decref(r);
        ph.set_screen_size(1920, 1080);
        int pw = 0, ph_px = 0;
        CHECK(hud_measure_text("Blood: 10", 30, nullptr, 0, 0, 0, 1.0f, pw, ph_px));
        r = fake::call("hud_measure_text", {fake::str("Blood: 10"), fake::integer(30)});
        CHECK(r && fake::as(r)->kind == fake::k_tuple && fake::as(r)->items.size() == 2 &&
              std::fabs(fake::as(fake::as(r)->items[0])->f - pw / 1920.0) < 1e-6 && std::fabs(fake::as(fake::as(r)->items[1])->f - ph_px / 1080.0) < 1e-6);
        py::decref(r);
        r = fake::call("hud_measure_text", {fake::str("The Prince of Los Angeles awaits you"), fake::integer(20), fake::str("Georgia"), fake::integer(400),
                                            fake::str("italic"), real(0.05), real(1.5)});
        CHECK(r && fake::as(r)->kind == fake::k_tuple && fake::as(fake::as(r)->items[1])->f > 3 * 20 / 1080.0);
        py::decref(r);
        CHECK(!fake::call("hud_measure_text", {fake::str("x"), fake::integer(200)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("hud_measure_text", {fake::str("x"), fake::integer(20), &fake::none_obj, fake::integer(0), fake::str("bold")}) &&
              fake::error == fake::p_value_error); fake::ErrClear();
        // Sprites.
        CHECK(ok(fake::call("hud_sprite", {fake::str("gem"), fake::str("materials/ui/gem.png"), real(0.5), real(0.5), real(0.05), real(0.05)})) &&
              ph.find(python_owner, "gem")->kind == HudKind::sprite && ph.find(python_owner, "gem")->color == 0xFFFFFFFFu);
        CHECK(ok(fake::call("hud_sprite", {fake::str("gem"), fake::str("materials/ui/gem.png"), real(0.5), real(0.5), real(0.05), real(0.05),
                                           fake::str("#FFFFFF80")})) && ph.find(python_owner, "gem")->color == 0xFFFFFF80u);
        CHECK(!fake::call("hud_sprite", {fake::str("gem"), fake::str("../x.png"), real(0.5), real(0.5), real(0.05), real(0.05)}) &&
              fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(ok(fake::call("hud_sprite_uv", {fake::str("gem"), real(0.0), real(0.0), real(0.5), real(0.5)})) && ph.find(python_owner, "gem")->u1 == 0.5f);
        CHECK(zero(fake::call("hud_sprite_uv", {fake::str("bg"), real(0.0), real(0.0), real(0.5), real(0.5)})));
        CHECK(!fake::call("hud_sprite_uv", {fake::str("gem"), real(0.0), real(0.0), real(9.0), real(0.5)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(ok(fake::call("hud_rotate", {fake::str("gem"), real(30.0)})) && ph.find(python_owner, "gem")->angle == 30.0f);
        // 0.8.1: text along a circle, and turned text.
        CHECK(ok(fake::call("hud_set", {fake::str("arc"), fake::str("STRENGTH"), real(0.5), real(0.5)})));
        CHECK(ok(fake::call("hud_text_arc", {fake::str("arc"), real(0.2), real(390.0), real(0.1), fake::integer(1)})));
        {
            const HudElement* a = ph.find(python_owner, "arc");
            CHECK(a->arc_radius == 0.2f && a->arc_angle == 30.0f && a->arc_spacing == 0.1f && a->arc_inside);
            float from = 0, span = 0;
            HudElement t = *a;
            t.align = HudAlign::center;
            hud_arc_span(t, 3.14159265f * 100.0f / 2, 100.0f, from, span); // a quarter of the circle, its middle at 30 degrees
            CHECK(std::fabs(span - 90.0f) < 0.01f && std::fabs(from + 15.0f) < 0.01f);
            t.align = HudAlign::left; // inside, it is read against the clock: it starts at 30 and covers what is before
            hud_arc_span(t, 3.14159265f * 100.0f / 2, 100.0f, from, span);
            CHECK(std::fabs(from + 60.0f) < 0.01f);
            t.arc_inside = false;
            hud_arc_span(t, 3.14159265f * 100.0f / 2, 100.0f, from, span);
            CHECK(std::fabs(from - 30.0f) < 0.01f);
        }
        CHECK(zero(fake::call("hud_text_arc", {fake::str("bg"), real(0.2)})) && zero(fake::call("hud_text_arc", {fake::str("nope"), real(0.2)})));
        CHECK(!fake::call("hud_text_arc", {fake::str("arc"), real(3.0)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("hud_text_arc", {fake::str("arc"), real(0.2), real(1e7)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(ok(fake::call("hud_text_arc", {fake::str("arc"), real(0.0)})) && ph.find(python_owner, "arc")->arc_radius == 0.0f);
        CHECK(ok(fake::call("hud_rotate", {fake::str("arc"), real(-90.0)})) && ph.find(python_owner, "arc")->angle == -90.0f);
        // A box that becomes a text starts upright.
        CHECK(ok(fake::call("hud_box", {fake::str("was"), real(0.1), real(0.1), real(0.1), real(0.1)})) && ok(fake::call("hud_rotate", {fake::str("was"), real(45.0)})));
        CHECK(ok(fake::call("hud_set", {fake::str("was"), fake::str("A"), real(0.5), real(0.5)})) && ph.find(python_owner, "was")->angle == 0.0f);
        // The mouse: a tuple or None, never an error.
        r = fake::call("hud_cursor_pos", {});
        CHECK(r == &fake::none_obj || (r && fake::as(r)->kind == fake::k_tuple && fake::as(r)->items.size() == 2));
        py::decref(r);
        CHECK(!fake::call("hud_cursor_pos", {fake::integer(1)}) && fake::error == fake::p_type_error); fake::ErrClear();
        // 0.8: in the world process of the split, Python HUD calls update the bridged store and
        // hud_measure_text uses the mirrored screen size; hud_cursor_pos returns None until synced.
        split_set_role_for_tests(split_world, true);
        CHECK(ok(fake::call("hud_z", {fake::str("bg"), fake::integer(7)})) && ph.find(python_owner, "bg")->z == 7);
        CHECK(ok(fake::call("hud_sprite", {fake::str("gem2"), fake::str("a.png"), real(0.5), real(0.5), real(0.05), real(0.05)})) &&
              ph.find(python_owner, "gem2") != nullptr);
        r = fake::call("hud_measure_text", {fake::str("x")});
        CHECK(r && fake::as(r)->kind == fake::k_tuple && fake::as(r)->items.size() == 2);
        py::decref(r);
        r = fake::call("hud_cursor_pos", {});
        CHECK(r == &fake::none_obj);
        py::decref(r);
        split_set_role_for_tests(split_none, false);
        mod.set_hud(nullptr);
    }
    fake::reset();
    // ---- C plugin API: the new functions follow hud_ring, in this order, at the end.
    CHECK(offsetof(BLSE_HostAPI, hud_z) == offsetof(BLSE_HostAPI, hud_ring) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_clip) == offsetof(BLSE_HostAPI, hud_z) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_corner_radius) == offsetof(BLSE_HostAPI, hud_clip) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_gradient) == offsetof(BLSE_HostAPI, hud_corner_radius) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_wrap) == offsetof(BLSE_HostAPI, hud_gradient) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_measure_text) == offsetof(BLSE_HostAPI, hud_wrap) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_sprite) == offsetof(BLSE_HostAPI, hud_measure_text) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_sprite_uv) == offsetof(BLSE_HostAPI, hud_sprite) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_image_size) == offsetof(BLSE_HostAPI, hud_sprite_uv) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_cursor_pos) == offsetof(BLSE_HostAPI, hud_image_size) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hide_game_hud_parts) == offsetof(BLSE_HostAPI, hud_cursor_pos) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, weapon_selection) == offsetof(BLSE_HostAPI, hide_game_hud_parts) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, selected_discipline) == offsetof(BLSE_HostAPI, weapon_selection) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, player_stealth) == offsetof(BLSE_HostAPI, selected_discipline) + sizeof(void*) && offsetof(BLSE_HostAPI, dialog_state) == offsetof(BLSE_HostAPI, player_stealth) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, dialog_pick) == offsetof(BLSE_HostAPI, dialog_state) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, menu_backdrop) == offsetof(BLSE_HostAPI, dialog_pick) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, loading_progress) == offsetof(BLSE_HostAPI, menu_backdrop) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, menu_hover) == offsetof(BLSE_HostAPI, loading_progress) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, terminal_state) == offsetof(BLSE_HostAPI, menu_hover) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, terminal_set_input) == offsetof(BLSE_HostAPI, terminal_state) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, terminal_screen) == offsetof(BLSE_HostAPI, terminal_set_input) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, terminal_commands) == offsetof(BLSE_HostAPI, terminal_screen) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, terminal_block_key) == offsetof(BLSE_HostAPI, terminal_commands) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, menu_set_alignment) == offsetof(BLSE_HostAPI, terminal_block_key) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, subtitle_state) == offsetof(BLSE_HostAPI, menu_set_alignment) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, menu_set_model_center_x) == offsetof(BLSE_HostAPI, subtitle_state) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, transition_defer) == offsetof(BLSE_HostAPI, menu_set_model_center_x) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, transition_commit) == offsetof(BLSE_HostAPI, transition_defer) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, game_hud_suppressed) == offsetof(BLSE_HostAPI, transition_commit) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, chargen_can_accept) == offsetof(BLSE_HostAPI, game_hud_suppressed) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, menu_input_flags) == offsetof(BLSE_HostAPI, chargen_can_accept) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, hud_cursor_image) == offsetof(BLSE_HostAPI, menu_input_flags) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, player_name) == offsetof(BLSE_HostAPI, hud_cursor_image) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, sign_state) == offsetof(BLSE_HostAPI, player_name) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, barter_state) == offsetof(BLSE_HostAPI, sign_state) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, barter_action) == offsetof(BLSE_HostAPI, barter_state) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, hud_live_state) == offsetof(BLSE_HostAPI, barter_action) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, fx_prop_highlight) == offsetof(BLSE_HostAPI, hud_live_state) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, menu_block_key) == offsetof(BLSE_HostAPI, fx_prop_highlight) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, close_sign) == offsetof(BLSE_HostAPI, menu_block_key) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, set_inventory_cap) == offsetof(BLSE_HostAPI, close_sign) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, music_while_paused) == offsetof(BLSE_HostAPI, set_inventory_cap) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, weapon_ammo) == offsetof(BLSE_HostAPI, music_while_paused) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, hud_prepare_image) == offsetof(BLSE_HostAPI, weapon_ammo) + sizeof(void*) && // 0.8.1
              offsetof(BLSE_HostAPI, camera_shift) == offsetof(BLSE_HostAPI, hud_prepare_image) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, player_motion) == offsetof(BLSE_HostAPI, camera_shift) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, hud_text_arc) == offsetof(BLSE_HostAPI, player_motion) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, player_trait) == offsetof(BLSE_HostAPI, hud_text_arc) + sizeof(void*) && // 0.8.3
              offsetof(BLSE_HostAPI, discipline_list) == offsetof(BLSE_HostAPI, player_trait) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, hide_discipline_list) == offsetof(BLSE_HostAPI, discipline_list) + sizeof(void*) &&
              offsetof(BLSE_HostAPI, camera_turn) == offsetof(BLSE_HostAPI, hide_discipline_list) + sizeof(void*) &&
          sizeof(BLSE_HostAPI) == offsetof(BLSE_HostAPI, camera_turn) + sizeof(void*));
    CHECK(BLSE_GRADIENT_NONE == static_cast<int>(HudGradient::none) && BLSE_GRADIENT_HORIZONTAL == static_cast<int>(HudGradient::horizontal) &&
          BLSE_GRADIENT_VERTICAL == static_cast<int>(HudGradient::vertical));
}

// ---------------------------------------------------------------- HUD boxes, images, clicks (b0.5.24)


// ---------------------------------------------------------------- Plugin information (b0.5.26)
static std::vector<std::string> meta_events;
static void BLSE_CALL meta_listener(const char* topic, const void* payload, size_t size, void*) {
    meta_events.push_back(std::string(topic) + "=" + std::string(static_cast<const char*>(payload), size));
}
static std::vector<std::string> meta_log;
static void BLSE_CALL meta_log_sink(const char* line) { meta_log.push_back(line); }
static bool meta_logged(const char* text) {
    for (const auto& l : meta_log) if (l.find(text) != std::string::npos) return true;
    return false;
}
static PluginMeta meta(const char* file, const char* name, const char* version, const char* deps, const char* needs_blse = "") {
    PluginMeta m;
    m.file = file; m.name = name; m.version = version; m.requires_blse = needs_blse; m.declared = true;
    std::string error;
    parse_dependencies(deps, m.dependencies, error);
    return m;
}
static void test_plugin_info() {
    SECTION("plugin information and dependencies");
    CHECK(compare_versions("1.2.0", "1.2") == 0 && compare_versions("1.10", "1.9") > 0 && compare_versions("1.2", "1.2.1") < 0);
    CHECK(compare_versions("4294967296", "1") > 0);
    CHECK(compare_versions("999999999999999999999999999999", "999999999999999999999999999998") > 0);
    CHECK(compare_versions("000000000000000000001.00", "1.0") == 0);
    CHECK(compare_versions("b0.5.26", "b0.5.25") > 0 && compare_versions("b0.5.26", "0.5.26") == 0 && compare_versions("", "0") == 0);
    // 0.6 (the first release) is newer than every b0.5.x: mods and plugins that require one keep loading.
    CHECK(compare_versions("0.6", "b0.5.49") > 0 && compare_versions("0.6", "b0.5.37") > 0 && compare_versions("0.6", "0.6.0") == 0 &&
          compare_versions("0.6.1", "0.6") > 0);
    CHECK(valid_version("1") && valid_version("1.2.0") && valid_version("b0.5.26") && !valid_version("") && !valid_version("1..2") && !valid_version("1.") && !valid_version("x"));
    CHECK(valid_plugin_name("my_mod-2.x") && !valid_plugin_name("bad name") && !valid_plugin_name("") && !valid_plugin_name(std::string(64, 'a').c_str()));
    std::vector<PluginDependency> deps;
    std::string error;
    CHECK(parse_dependencies(" a, b>=1.2 ; c >= 2 ,", deps, error) && deps.size() == 3 && deps[0].name == "a" && deps[1].name == "b" &&
          deps[1].min_version == "1.2" && deps[2].min_version == "2");
    CHECK(!parse_dependencies("a b", deps, error) && !parse_dependencies("a>=x", deps, error) && parse_dependencies(nullptr, deps, error) && deps.empty());
    // read_plugin_info
    BLSE_PluginInfo info = {sizeof(BLSE_PluginInfo), "mymod", "1.0", "Me", "Does things", "b0.5.26", "base>=1"};
    PluginMeta m;
    CHECK(read_plugin_info(&info, "file_name", m, error) && m.declared && m.name == "mymod" && m.file == "file_name" && m.author == "Me" &&
          m.dependencies.size() == 1 && m.dependencies[0].min_version == "1");
    CHECK(read_plugin_info(nullptr, "plain", m, error) && !m.declared && m.name == "plain" && m.version.empty());
    BLSE_PluginInfo unnamed = {sizeof(BLSE_PluginInfo), nullptr, "2", nullptr, nullptr, nullptr, nullptr};
    CHECK(read_plugin_info(&unnamed, "stem", m, error) && m.name == "stem" && m.version == "2");
    // The plugin manager passes the record's own file name, which the function clears first.
    PluginMeta own;
    own.file = "own_file";
    CHECK(read_plugin_info(nullptr, own.file, own, error) && own.file == "own_file" && own.name == "own_file");
    CHECK(read_plugin_info(&unnamed, own.file, own, error) && own.file == "own_file" && own.name == "own_file");
    // Short metadata prefixes must never materialize a partial pointer.
    for (unsigned extra = 1; extra < sizeof(void*); ++extra) {
        BLSE_PluginInfo prefix = info;
        prefix.struct_size = offsetof(BLSE_PluginInfo, version) + extra;
        prefix.version = reinterpret_cast<const char*>(0x12345678);
        CHECK(read_plugin_info(&prefix, "stem", m, error) && m.name == "mymod" && m.version.empty());
    }
    CHECK(!check_blse_requirement(meta("huge", "huge", "1", "", "4294967296"), "0.6.1").empty());
    BLSE_PluginInfo bad = info; bad.name = "no spaces";
    CHECK(!read_plugin_info(&bad, "x", m, error) && error.find("invalid plugin name") != std::string::npos);
    bad = info; bad.version = "one";
    CHECK(!read_plugin_info(&bad, "x", m, error));
    bad = info; bad.struct_size = 2;
    CHECK(!read_plugin_info(&bad, "x", m, error));
    bad = info; bad.description = reinterpret_cast<const char*>(16); // unreadable
    CHECK(!read_plugin_info(&bad, "x", m, error));
    // plan_load_order
    std::vector<PluginMeta> ps = {meta("zz_base", "base", "1.5", ""), meta("aa_user", "user", "1", "base>=1.0"),
                                  meta("mid", "mid", "", "user"), meta("old", "old", "1", "base>=2"), meta("ghost", "ghost", "1", "nothere"),
                                  meta("chain", "chain", "1", "ghost"), meta("new", "new", "1", "", "b99"), meta("zzz_dup", "base", "9", ""),
                                  meta("c1", "c1", "1", "c2"), meta("c2", "c2", "1", "c1"), meta("c3", "c3", "1", "c1"), meta("byfile", "byfile", "1", "zz_base")};
    std::vector<std::size_t> order;
    std::vector<std::string> refused;
    plan_load_order(ps, "b0.5.26", order, refused);
    auto position = [&](std::size_t i) { for (std::size_t k = 0; k < order.size(); ++k) if (order[k] == i) return static_cast<int>(k); return -1; };
    CHECK(position(0) >= 0 && position(1) > position(0) && position(2) > position(1)); // dependencies first, then the file order
    CHECK(refused[3].find("needs 'base' 2 or newer (installed: 1.5)") != std::string::npos);
    CHECK(refused[4].find("'nothere', which is not installed") != std::string::npos && refused[5].find("'ghost', which is not loaded") != std::string::npos);
    CHECK(refused[6].find("needs BLSE b99 or newer") != std::string::npos && refused[7].find("same name 'base'") != std::string::npos);
    CHECK(refused[8].find("cycle") != std::string::npos && refused[9].find("cycle") != std::string::npos && refused[10].find("cycle") != std::string::npos);
    CHECK(position(11) > position(0) && refused[11].empty()); // a dependency by file name
    CHECK(order.size() == 4);
    // A directory of real plugins.
    MessageBus bus;
    meta_events.clear();
    meta_log.clear();
    bus.subscribe(internal_owner, "meta.loaded", meta_listener, nullptr);
    bus.subscribe(internal_owner, "meta.sees", meta_listener, nullptr);
    {
        PluginManager pm(bus, meta_log_sink, {"b0.5.26", nullptr});
        pm.load_directory(dir_of_exe() + L"meta");
        CHECK(meta_events.size() == 3 && meta_events[0] == "meta.loaded=metabase" && meta_events[1] == "meta.loaded=dependent" && meta_events[2] == "meta.sees=1.2.0");
        CHECK(meta_logged("meta_base.dll: loaded (metabase 1.2.0 by BLSE tests)") && meta_logged("aaa_dependent.dll: loaded (dependent 0.1 by BLSE tests)"));
        CHECK(meta_logged("meta_newer.dll: not loaded: needs BLSE b99.0 or newer (this is b0.5.26)"));
        CHECK(meta_logged("meta_missing.dll: not loaded: needs the plugin 'nothere', which is not installed"));
        CHECK(meta_logged("meta_tooold.dll: not loaded: needs 'metabase' 2.0 or newer (installed: 1.2.0)"));
        CHECK(meta_logged("meta_chain.dll: not loaded: needs the plugin 'meta_missing', which is not loaded"));
        CHECK(meta_logged("meta_bad.dll: not loaded: its BLSE_Plugin information is invalid"));
        CHECK(pm.loaded_count() == 2 && pm.own_plugin("METABASE") && pm.own_plugin("aaa_dependent") && !pm.own_plugin("newer"));
        CHECK(PluginManager::find_plugin("metabase") && PluginManager::find_plugin("metabase")->version == "1.2.0");
        // A single load checks the same requirements against what is loaded.
        CHECK(pm.load(dir_of_exe() + L"meta\\meta_tooold.dll") == LoadResult::refused && pm.last_reason().find("2.0 or newer") != std::string::npos);
    }
    CHECK(!PluginManager::find_plugin("metabase")); // gone with its manager
    {
        // Plugins in several folders (the loose folder, then mod folders): one set, dependencies across
        // folders, and the later folder's DLL wins a file name both have.
        meta_events.clear();
        meta_log.clear();
        PluginManager pm(bus, meta_log_sink, {"b0.5.26", nullptr});
        const std::wstring root = dir_of_exe() + L"plugin-mods\\";
        pm.load_directories({{root + L"loose", ""}, {root + L"modA", "modA"}, {root + L"missing", "gone"}});
        CHECK(meta_events.size() == 3 && meta_events[0] == "meta.loaded=metabase" && meta_events[1] == "meta.loaded=dependent" && meta_events[2] == "meta.sees=1.2.0");
        CHECK(meta_logged("plugin modA: meta_base.dll: loaded (metabase") && meta_logged("plugin aaa_dependent.dll: loaded (dependent"));
        CHECK(meta_logged("plugin a_hello.dll: not loaded: modA: a_hello.dll has the same file name and comes later in the load order"));
        CHECK(meta_logged("plugin modA: a_hello.dll: loaded"));
        CHECK(pm.loaded_count() == 3);
    }
}

// ---------------------------------------------------------------- Cvars, items, input control (b0.5.29)
// Layout-compatible with the engine's ConVar: vtable slots 1 IsCommand and 6 SetValue(const char*).
class FakeConVar {
public:
    virtual void v0() {}
    virtual bool is_command() { return command; }
    virtual void v2() {}
    virtual void v3() {}
    virtual void v4(int) {}
    virtual void v5(float) {}
    virtual void set_value(const char* v) { stored = v; str = stored.c_str(); fl = static_cast<float>(std::atof(v)); }
    void* parent = nullptr;        // +4
    char pad[8] = {};              // +8
    const char* name = "";         // +0x10
    const char* help = "help text"; // +0x14
    int flags = 0x40;              // +0x18
    const char* def = "1";         // +0x1c
    const char* str = "1";         // +0x20
    int len = 2;                   // +0x24
    float fl = 1.0f;               // +0x28
    int in = 1;                    // +0x2c
    bool command = false;
    std::string stored;
};
static FakeConVar fake_cvar, fake_command;
static void* find_fake_cvar(const char* name) {
    if (!std::strcmp(name, "sv_test")) return &fake_cvar;
    if (!std::strcmp(name, "a_command")) return &fake_command;
    return nullptr;
}
static int filter_calls = 0;
static void BLSE_CALL rename_filter(BLSE_Input* in, void*) {
    ++filter_calls;
    if (!std::strcmp(in->input, "AwardExperience")) strcpy_s(in->new_value, "Bonus");
    if (!std::strcmp(in->input, "Kill")) in->block = 1;
}
static void test_cvars_items_inputs() {
    SECTION("console variables, item information, input rules and filters");
    // Cvars through a fake finder.
    fake_cvar.parent = &fake_cvar;
    fake_command.parent = &fake_command;
    fake_command.command = true;
    set_cvar_finder(find_fake_cvar, GetCurrentThreadId());
    CvarInfo ci;
    CHECK(cvar_get("sv_test", ci) && ci.value == "1" && ci.default_value == "1" && ci.help == "help text" && ci.flags == 0x40);
    CHECK(!cvar_get("a_command", ci) && !cvar_get("missing", ci) && !cvar_get("", ci));
    CHECK(cvar_set("sv_test", "2.5") && cvar_get("sv_test", ci) && ci.value == "2.5" && std::fabs(ci.number - 2.5f) < 1e-6);
    float fv = -1.0f;
    CHECK(cvar_get_float("sv_test", fv) && std::fabs(fv - 2.5f) < 1e-6);
    CHECK(!cvar_get_float("a_command", fv) && !cvar_get_float("missing", fv) && !cvar_get_float("", fv));
    cvars_engine_restart();
    CHECK(cvar_set("sv_test", "3.25") && cvar_get_float("sv_test", fv) && std::fabs(fv - 3.25f) < 1e-6);
    CHECK(cvar_set("sv_test", "2.5") && cvar_get_float("sv_test", fv) && std::fabs(fv - 2.5f) < 1e-6);
    CHECK(!cvar_set("missing", "1") && !cvar_set("sv_test", nullptr));
    // Items: a fake tree of two nodes (the second free).
    std::vector<unsigned char> nodes(item_node_size * 3, 0);
    unsigned char* r = nodes.data() + item_record;
    nodes[0] = 1; // left child of node 0 is 1: not free
    r[0] = 1;
    strcpy_s(reinterpret_cast<char*>(r + item_classname), 128, "item_w_test");
    strcpy_s(reinterpret_cast<char*>(r + item_printname), 128, "Test Gun");
    strcpy_s(reinterpret_cast<char*>(r + item_description), 64, "Shoots things.");
    strcpy_s(reinterpret_cast<char*>(r + item_type), 64, "ranged");
    const int worth = 250, sell = 50, weight = 3;
    std::memcpy(r + item_worth, &worth, 4); std::memcpy(r + item_sell, &sell, 4); std::memcpy(r + item_weight, &weight, 4);
    unsigned char* free_node = nodes.data() + item_node_size;
    free_node[0] = 1; free_node[1] = 0; // left child of node 1 is itself: free
    unsigned char* stale = nodes.data() + item_node_size * 2; // allocated but never handed out
    stale[item_record] = 1;
    strcpy_s(reinterpret_cast<char*>(stale + item_record + item_classname), 128, "item_w_stale");
    struct { void* less; unsigned char* memory; int allocated, grow; unsigned short root, count, first_free, total; } tree =
        {nullptr, nodes.data(), 3, 0, 0, 1, 1, 2};
    set_item_tree(&tree);
    ItemInfo ii;
    CHECK(item_info("ITEM_W_TEST", ii) && ii.name == "Test Gun" && ii.description == "Shoots things." && ii.type == "ranged" &&
          ii.price == 250 && ii.sell_price == 50 && ii.weight == 3);
    CHECK(!item_info("item_w_none", ii) && !item_info("item_w_stale", ii) && item_classes().size() == 1);
    // Variant replacement.
    GameVariant v = {};
    int type = 4, i = 7;
    std::memcpy(v.bytes, &i, 4); std::memcpy(v.bytes + 16, &type, 4);
    CHECK(replace_variant(v, "42") && variant_text(v) == "42");
    type = 2; const char* s0 = "a"; std::memcpy(v.bytes, &s0, 4); std::memcpy(v.bytes + 16, &type, 4);
    CHECK(replace_variant(v, "Bonus") && variant_text(v) == "Bonus");
    type = 3; std::memcpy(v.bytes + 16, &type, 4);
    CHECK(replace_variant(v, "1 2 3") && variant_text(v) == "1 2 3" && !replace_variant(v, "1 2"));
    CHECK(!replace_variant(v, "nan 2 3") && !replace_variant(v, "1 inf 3") &&
          !replace_variant(v, "1 2 1e100") && variant_text(v) == "1 2 3");
    type = 1; std::memcpy(v.bytes + 16, &type, 4);
    CHECK(replace_variant(v, "1.5") && variant_text(v) == "1.5");
    CHECK(!replace_variant(v, "nan") && !replace_variant(v, "inf") && !replace_variant(v, "1e100") &&
          variant_text(v) == "1.5");
    type = 12; std::memcpy(v.bytes + 16, &type, 4);
    CHECK(!replace_variant(v, "x"));
    // Rules and filters.
    InputControl& ic = input_control();
    BLSE_Input in = {};
    in.input = "Use"; in.target_class = "func_door"; in.target_name = "front_door"; in.value = "";
    CHECK(ic.block(77, "use", "FRONT_DOOR", true) && ic.active());
    ic.apply(in);
    CHECK(in.block == 1);
    in.block = 0; in.target_name = "back_door";
    ic.apply(in);
    CHECK(in.block == 0);
    CHECK(ic.block(77, "use", "front_door", false) && ic.rule_count() == 0 && !ic.block(77, "", "", true));
    CHECK(ic.add_filter(78, rename_filter, nullptr));
    in.input = "AwardExperience";
    ic.apply(in);
    CHECK(!in.block && std::string(in.new_value) == "Bonus" && filter_calls == 1);
    BLSE_Input kill = {}; kill.input = "Kill"; kill.target_class = "npc"; kill.target_name = "x";
    ic.apply(kill);
    CHECK(kill.block == 1);
    ic.remove_owner(78);
    CHECK(!ic.active());
    // Python.
    fake::reset();
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.30", nullptr}, capture);
        CHECK(mod.install());
        Object* x = fake::call("get_cvar", {fake::str("sv_test")}); CHECK(x && fake::as(x)->s == "2.5"); py::decref(x);
        x = fake::call("get_cvar", {fake::str("missing")}); CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("set_cvar", {fake::str("sv_test"), fake::str("3")}); CHECK(as_int(x) == 1 && fake_cvar.stored == "3"); py::decref(x);
        x = fake::call("item_info", {fake::str("item_w_test")});
        CHECK(x && fake::as(x)->items.size() == 8 && fake::as(fake::as(x)->items[0])->s == "Test Gun" && fake::as(fake::as(x)->items[3])->i == 250);
        py::decref(x);
        x = fake::call("item_classes", {}); CHECK(x && fake::as(x)->items.size() == 1); py::decref(x);
        x = fake::call("block_input", {fake::str("Kill")}); CHECK(as_int(x) == 1 && ic.rule_count() == 1); py::decref(x);
        CHECK(!fake::call("block_input", {fake::str("")}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("clear_input_blocks", {}); CHECK(ic.rule_count() == 0); py::decref(x);
        x = fake::call("combat_state", {}); CHECK(x && fake::as(x)->s.empty()); py::decref(x);
        x = fake::call("stealth_state", {}); CHECK(x == &fake::none_obj); py::decref(x);
        // Python's input blocks go with a Python restart; a plugin's stay.
        x = fake::call("block_input", {fake::str("Use")}); py::decref(x);
        CHECK(ic.block(79, "Kill", "", true) && ic.rule_count() == 2);
        fake::modules.erase("blse");
        CHECK(mod.reinstall_after_restart() && ic.rule_count() == 1);
        ic.remove_owner(79);
    }
    set_cvar_finder(nullptr, 0);
    set_item_tree(nullptr);
}
// ---------------------------------------------------------------- Input changes, NPC fights, item changes (b0.5.33)
static void test_changes_b0533() {
    SECTION("input changes, NPC fights, item changes");
    // Input change rules: after blocks, before filters; `when` limits them to one value.
    InputControl& ic = input_control();
    BLSE_Input in = {};
    in.input = "AwardExperience"; in.target_class = "player"; in.target_name = "!player"; in.value = "Tutor01";
    CHECK(ic.change(80, "awardexperience", "", "Bonus", "") && ic.active());
    ic.apply(in);
    CHECK(!in.block && std::string(in.new_value) == "Bonus");
    CHECK(ic.change(80, "AwardExperience", "", "Other", "")); // the same rule, a new value
    CHECK(ic.rule_count() == 1);
    in.new_value[0] = 0; ic.apply(in);
    CHECK(std::string(in.new_value) == "Other");
    CHECK(ic.change(80, "AwardExperience", "", nullptr, "") && ic.rule_count() == 0); // removed
    CHECK(ic.change(80, "SetHealth", "npc_thug", "1", "50"));
    BLSE_Input hp = {}; hp.input = "SetHealth"; hp.target_class = "npc_thug"; hp.target_name = "t1"; hp.value = "40";
    ic.apply(hp);
    CHECK(hp.new_value[0] == 0); // its own value is not 50
    hp.value = "50"; ic.apply(hp);
    CHECK(std::string(hp.new_value) == "1");
    hp.new_value[0] = 0; hp.target_class = "npc_cop"; ic.apply(hp);
    CHECK(hp.new_value[0] == 0); // another target
    CHECK(ic.block(80, "SetHealth", "", true));
    hp.target_class = "npc_thug"; ic.apply(hp);
    CHECK(hp.block == 1 && hp.new_value[0] == 0); // a block wins
    CHECK(!ic.change(80, "", "", "x", "") && !ic.change(80, "Use", "", "", "") && !ic.change(80, "Use", "", std::string(256, 'x').c_str(), "") &&
          ic.change(80, "Use", "", std::string(255, 'x').c_str(), ""));
    ic.remove_owner(80);
    CHECK(!ic.active());

    // Item changes in both trees (the client's is the barter screen's).
    std::vector<unsigned char> server_nodes(item_node_size * 2, 0), client_nodes(item_node_size * 2, 0);
    auto make = [](unsigned char* node, const char* cls, int worth) {
        node[0] = 0xff; node[1] = 0xff; // left child: none (not itself, so not free)
        unsigned char* r = node + item_record;
        r[0] = 1;
        strcpy_s(reinterpret_cast<char*>(r + item_classname), 128, cls);
        strcpy_s(reinterpret_cast<char*>(r + item_printname), 128, "Test Gun");
        std::memcpy(r + item_worth, &worth, 4);
    };
    make(server_nodes.data(), "item_w_test", 250);
    make(client_nodes.data(), "item_w_test", 250);
    struct Tree { void* less; unsigned char* memory; int allocated, grow; unsigned short root, count, first_free, total; };
    Tree server = {nullptr, server_nodes.data(), 2, 0, 0, 1, 0xffff, 1};
    Tree client = {nullptr, client_nodes.data(), 2, 0, 0, 1, 0xffff, 1};
    CHECK(set_item(1, "item_w_test", "price", "10") == -1); // no items
    set_item_tree(&server);
    set_client_item_tree(&client);
    auto price_in = [](std::vector<unsigned char>& nodes, std::size_t node) {
        int v = 0;
        std::memcpy(&v, nodes.data() + item_node_size * node + item_record + item_worth, 4);
        return v;
    };
    auto name_in = [](std::vector<unsigned char>& nodes, std::size_t node) {
        return std::string(reinterpret_cast<const char*>(nodes.data() + item_node_size * node + item_record + item_printname));
    };
    CHECK(set_item(1, "ITEM_W_TEST", "price", "10") == 1 && price_in(server_nodes, 0) == 10 && price_in(client_nodes, 0) == 10);
    CHECK(set_item(1, "item_w_test", "name", "Lucky Gun") == 1 && name_in(server_nodes, 0) == "Lucky Gun" && name_in(client_nodes, 0) == "Lucky Gun");
    CHECK(set_item(1, "item_w_test", "ammo_price", "4") == 1 && set_item(1, "item_w_test", "ammo_name", "Lucky rounds") == 1);
    {
        int ammo = 0;
        std::memcpy(&ammo, client_nodes.data() + item_record + item_ammo_worth, 4);
        CHECK(ammo == 4 && std::string(reinterpret_cast<const char*>(client_nodes.data() + item_record + item_ammo_name)) == "Lucky rounds");
    }
    CHECK(set_item(1, "item_w_test", "price", "-5") == -1 && set_item(1, "item_w_test", "price", "5x") == -1 &&
          set_item(1, "item_w_test", "colour", "red") == -1 && set_item(1, "item_w_test", "name", std::string(128, 'a').c_str()) == -1);
    ItemInfo ii;
    CHECK(item_info("item_w_test", ii) && ii.price == 10 && ii.name == "Lucky Gun");
    item_tick(nullptr); // the first look learns what is loaded (no events)
    // Not loaded yet: remembered, applied when the game parses it.
    CHECK(set_item(2, "item_w_later", "price", "77") == 0 && item_change_count() == 5);
    make(server_nodes.data() + item_node_size, "item_w_later", 5);
    make(client_nodes.data() + item_node_size, "item_w_later", 5);
    server.count = 2; server.total = 2; client.count = 2; client.total = 2;
    MessageBus item_bus;
    std::string loaded_item;
    item_bus.subscribe(5, BLSE_MSG_ITEM_LOADED, [](const char*, const void* p, std::size_t n, void* u) {
        static_cast<std::string*>(u)->assign(static_cast<const char*>(p), n);
    }, &loaded_item);
    item_tick(&item_bus);
    CHECK(price_in(server_nodes, 1) == 77 && price_in(client_nodes, 1) == 77);
    CHECK(loaded_item == "item_w_later"); // item_w_test was known from the first look
    // Resetting gives the game's own values back; only the owner's changes.
    CHECK(!reset_item(2, "item_w_test") && reset_item(1, "item_w_test"));
    CHECK(price_in(server_nodes, 0) == 250 && price_in(client_nodes, 0) == 250 && name_in(client_nodes, 0) == "Test Gun");
    reset_items_of(2);
    CHECK(price_in(server_nodes, 1) == 5 && item_change_count() == 0);
    // Before the items are found (a script's first lines, an engine restart) a change
    // is remembered, not refused, and nothing is written into the old records.
    items_engine_restart();
    CHECK(set_item(3, "item_w_test", "price", "42") == 0 && price_in(server_nodes, 0) == 250 && price_in(client_nodes, 0) == 250);
    set_item_tree(&server);
    set_client_item_tree(&client);
    item_tick(nullptr);
    CHECK(price_in(server_nodes, 0) == 42 && price_in(client_nodes, 0) == 42);
    reset_items_of(3);
    CHECK(price_in(server_nodes, 0) == 250 && item_change_count() == 0);

    // Python.
    fake::reset();
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.33", nullptr}, capture);
        CHECK(mod.install());
        Object* x = fake::call("change_input", {fake::str("AwardExperience"), fake::str(""), fake::str("Bonus")});
        CHECK(as_int(x) == 1 && ic.rule_count() == 1); py::decref(x);
        CHECK(!fake::call("change_input", {fake::str("Use"), fake::str(""), fake::str("")}) && fake::error == fake::p_value_error);
        fake::ErrClear();
        x = fake::call("set_item", {fake::str("item_w_test"), fake::str("price"), fake::integer(99)});
        CHECK(as_int(x) == 1 && price_in(client_nodes, 0) == 99); py::decref(x);
        x = fake::call("set_item", {fake::str("item_w_test"), fake::str("name"), fake::str("Py Gun")});
        CHECK(as_int(x) == 1 && name_in(server_nodes, 0) == "Py Gun"); py::decref(x);
        CHECK(!fake::call("set_item", {fake::str("item_w_test"), fake::str("price"), fake::real(1.5)}) && fake::error == fake::p_value_error);
        fake::ErrClear();
        CHECK(!fake::call("set_item", {fake::str("item_w_test"), fake::str("price"), fake::str("lots")}) && fake::error == fake::p_value_error);
        fake::ErrClear();
        x = fake::call("combat_npcs", {}); CHECK(x && fake::as(x)->items.empty()); py::decref(x);
        // A Python restart drops Python's input changes and item changes.
        fake::modules.erase("blse");
        CHECK(mod.reinstall_after_restart() && ic.rule_count() == 0 && price_in(client_nodes, 0) == 250 && name_in(server_nodes, 0) == "Test Gun");
        x = fake::call("reset_item", {fake::str("item_w_test")}); CHECK(as_int(x) == 0); py::decref(x);
    }
    CHECK(combat_npcs().empty());
    set_item_tree(nullptr);
    set_client_item_tree(nullptr);
}
// ---------------------------------------------------------------- Settings, files, items not loaded yet (b0.5.35)
namespace fakefs {
const char* const item_text =
    "// Big Revolver\n"
    "WeaponData\n"
    "{\n"
    "\t\"printname\"\t\t\"Colt Police Positive Special\"\t// changed by wesp\n"
    "\t\"description\"\t\"A purse gun.\"\n"
    "\t\"infomodel\"\t\"models/weapons/ThirtyEight/info/i_ThirtyEight.mdl\"\n"
    "\tweight 3 [$WIN32]\n"
    "\t\"item_type\" \"weapon_firearm\"\n"
    "\t\"item_worth\" \"70\"\n"
    "\tMagazine { \"ammo_worth\" \"5\" }\n"
    "\tMagazine { \"ammo_worth\" \"9\" }\n"
    "}\n";
struct File { const char* name; const char* text; std::size_t at; };
File files[] = {{"vdata/items/item_w_thirtyeight.txt", item_text, 0}, {"cfg/config.cfg", "bind \"w\" \"+forward\"\n", 0}};
const char* names[] = {"item_w_thirtyeight.txt", "ITEM_W_THIRTYEIGHT.TXT", "item_g_ring_gold.txt", "item_g_ring_gold - copy.txt",
                       "levelingtemplate_000.dat", "\x02", "readme"}; // .dat and "\x02": junk the game's FindNext returned in game
int found = 0, opened = 0, closed = 0, find_closed = 0;
int read_mode = 0; // 1 short, 2 error, 3 changed size on the second open
void* open(const char* path) {
    for (auto& f : files) if (!_stricmp(f.name, path)) { f.at = 0; ++opened; return &f; }
    return nullptr;
}
void close(void*) { ++closed; }
int read(void* buffer, int size, void* h) {
    if (read_mode == 2) return -1;
    if (read_mode == 1 && size > 0) --size;
    auto* f = static_cast<File*>(h);
    const int n = static_cast<int>(std::strlen(f->text) - f->at) < size ? static_cast<int>(std::strlen(f->text) - f->at) : size;
    std::memcpy(buffer, f->text + f->at, static_cast<std::size_t>(n));
    f->at += static_cast<std::size_t>(n);
    return n;
}
unsigned size(void* h) { return static_cast<unsigned>(std::strlen(static_cast<File*>(h)->text)) + (read_mode == 3 && opened % 2 == 0 ? 1u : 0u); }
const char* find_first(const char* wildcard, int* handle) {
    *handle = 7;
    found = 0;
    return std::strstr(wildcard, "vdata/items") ? names[found++] : nullptr;
}
const char* find_next(int) { return found < 7 ? names[found++] : nullptr; }
void find_close(int) { ++find_closed; }
}
// ---------------------------------------------------------------- Restyling, settings files, robustness (b0.5.37)
namespace b0537 {
std::vector<std::string> order;
MessageBus* bus = nullptr;
}
static void write_test_file(const std::wstring& path, const std::string& bytes) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    fwrite(bytes.data(), 1, bytes.size(), f);
    fclose(f);
}

static void test_b0538() {
    SECTION("models, translated strings, frame rate");
    // Translation files: UTF-8 with a BOM, comments, '$', tabs or '=', escapes; later lines win.
    std::vector<TranslationEntry> e = parse_translations("\xEF\xBB\xBF; comment\r\n$HELLO\tHallo Welt\r\n# another\r\n// and one\r\n"
                                                         "bye = Tsch\xC3\xBCss  \r\ntwo\tline\\none\\ttab\\\\x\r\nbad key\tx\r\nnosep\r\n$Hello\tHallo!\r\n");
    CHECK(e.size() == 4 && e[0].key == "hello" && e[0].text == "Hallo Welt" && e[1].key == "bye" && e[1].text == "Tsch\xC3\xBCss" &&
          e[2].text == "line\none\ttab\\x" && e[3].key == "hello");
    const unsigned char utf16[] = {0xFF, 0xFE, '$', 0, 'K', 0, '\t', 0, 0x16, 0x04}; // "$K<tab>Zhe" in UTF-16 LE
    e = parse_translations(std::string(reinterpret_cast<const char*>(utf16), sizeof(utf16)));
    CHECK(e.size() == 1 && e[0].key == "k" && e[0].text == "\xD0\x96");
    CHECK(std::string(language_name(LANG_GERMAN)) == "german" && std::string(language_name(LANG_RUSSIAN)) == "russian" &&
          std::string(language_name(0x7e)) == "english");
    // Files: the language's, then English, then the key.
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    const std::wstring folder = std::wstring(temp) + L"blse_tr_test_" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    CreateDirectoryW(folder.c_str(), nullptr);
    write_test_file(folder + L"mymod_german.txt", "$HELLO\tHallo\n");
    write_test_file(folder + L"mymod_english.txt", "$HELLO\tHello\n$BYE\tGoodbye\n");
    set_translations_folder(folder);
    set_translation_language_for_tests("german");
    std::string t;
    CHECK(translation_language() == "german");
    CHECK(translate("mymod", "$HELLO", t) && t == "Hallo" && translate("MyMod", "hello", t) && t == "Hallo");
    CHECK(translate("mymod", "$BYE", t) && t == "Goodbye");              // only in English
    CHECK(translate("mymod", "$MISSING", t) && t == "MISSING");          // the key without '$'
    CHECK(translate("other", "$X", t) && t == "X" && !translate("../x", "$X", t) && !translate("mymod", "", t) && !translate("mymod", "a b", t));
    std::vector<std::string> keys;
    CHECK(translation_keys("mymod", keys) && keys.size() == 1 && keys[0] == "hello");
    set_translation_language_for_tests("french"); // no French file: English keys
    CHECK(translation_keys("mymod", keys) && keys.size() == 2 && translate("mymod", "$HELLO", t) && t == "Hello");

    // Frame rate: 100 frames 10 ms apart, then one of 300 ms.
    reset_frame_stats();
    FrameStats fs;
    CHECK(!frame_stats_at(0, fs));
    for (int i = 0; i <= 100; ++i) frame_mark(10.0 + i * 0.01);
    CHECK(frame_stats_at(11.0, fs) && fs.frames == 100 && fs.fps > 99.0 && fs.fps < 101.0 && fs.last_ms > 9.9 && fs.last_ms < 10.1 &&
          fs.worst_ms < 10.1 && fs.average_ms > 9.9 && fs.average_ms < 10.1);
    frame_mark(11.3);
    CHECK(frame_stats_at(11.3, fs) && fs.last_ms > 299.0 && fs.last_ms < 301.0 && fs.worst_ms > 299.0 && fs.frames < 100);
    CHECK(frame_stats_at(20.0, fs) && fs.frames == 1 && fs.last_ms > 299.0); // after a stall: the last frame still counts
    reset_frame_stats();

    // Bone names from a studiohdr_t laid out like the game's (+0xf0 count, +0xf4 table, 0xa0 a bone).
    std::vector<unsigned char> hdr(0x400, 0);
    auto put = [&](std::size_t at, int v) { std::memcpy(&hdr[at], &v, 4); };
    put(0xf0, 2);
    put(0xf4, 0x100);
    put(0x100, 0x300 - 0x100);
    put(0x1a0, 0x320 - 0x1a0);
    std::memcpy(&hdr[0x300], "Bip01 Pelvis", 13);
    std::memcpy(&hdr[0x320], "Bip01 Head", 11);
    std::vector<std::string> bones;
    CHECK(read_bone_names(hdr.data(), bones) && bones.size() == 2 && bones[0] == "Bip01 Pelvis" && bones[1] == "Bip01 Head");
    put(0xf0, 0);
    CHECK(!read_bone_names(hdr.data(), bones) && bones.empty() && !read_bone_names(nullptr, bones));
    // Scale parts.
    bool parts_ok = false;
    CHECK(parse_scale_parts("view, Hitboxes collision", parts_ok) == (scale_view | scale_hitboxes | scale_collision) && parts_ok);
    CHECK(parse_scale_parts("all", parts_ok) == 7u && parse_scale_parts("", parts_ok) == 0u && parts_ok && parse_scale_parts("model", parts_ok) == 0u && parts_ok);
    CHECK(parse_scale_parts("view legs", parts_ok) == scale_view && !parts_ok);
    CHECK(scale_parts_text(scale_view | scale_collision) == "view collision" && scale_parts_text(0).empty());
    // b0.5.39: how long.
    CHECK(parse_scale_parts("all keep", parts_ok) == (scale_body_parts | scale_keep) && parts_ok && parse_scale_parts("saved", parts_ok) == 0u && !parts_ok);
    CHECK(scale_parts_text(scale_view | scale_keep) == "view keep" && scale_parts_text(scale_keep) == "keep");
    std::vector<KeptScale> kept(2);
    kept[0].map = "*"; kept[0].index = 1; kept[0].classname = "player"; kept[0].scale = 1.5f; kept[0].parts = scale_view | scale_keep;
    kept[1].map = "sm_pier_1"; kept[1].index = 87; kept[1].classname = "npc_VDialogPedestrian"; kept[1].name = "Knox"; kept[1].scale = 2.0f; kept[1].parts = 15;
    kept[1].position[0] = 10.5f; kept[1].position[1] = -3; kept[1].position[2] = 64;
    const std::string kept_text = format_kept(kept);
    CHECK(kept_text == "*\t1\tplayer\t\t0.00 0.00 0.00\t1.5\t9\t-\t-\nsm_pier_1\t87\tnpc_VDialogPedestrian\tKnox\t10.50 -3.00 64.00\t2\t15\t-\t-\n");
    kept[1].has_box = true; kept[1].box[0] = -13; kept[1].box[3] = 13; kept[1].box[5] = 72;
    kept[1].has_view = true; kept[1].view[2] = 64;
    const std::vector<KeptScale> with_base = parse_kept(format_kept(kept));
    CHECK(with_base.size() == 2 && !with_base[0].has_box && with_base[1].has_box && with_base[1].box[0] == -13.0f && with_base[1].box[5] == 72.0f &&
          with_base[1].has_view && with_base[1].view[2] == 64.0f);
    std::vector<KeptScale> back = parse_kept(kept_text + "bad line\n*\t0\tx\t\t0 0 0\t1\t8\n*\t5\tx\t\t0 0 0\t99\t8\n");
    CHECK(back.size() == 2 && back[0].map == "*" && back[0].index == 1 && back[0].name.empty() && back[0].scale == 1.5f && back[0].parts == 9u &&
          back[1].name == "Knox" && back[1].index == 87 && back[1].parts == 15u && back[1].position[0] == 10.5f && back[1].position[2] == 64.0f);
    // Without the game: nothing (and no crash).
    float o[3], a[3], scale = 0;
    CHECK(!models_available() && !bone_names(1, bones) && !bone_position(1, "Bip01 Head", o, a) && !model_scale(1, scale) && !set_model_scale(1, 2.0f));

    // Python.
    fake::reset();
    py::Api api = fake::api();
    MessageBus pybus;
    {
        PythonModule mod(api, pybus, {"b0.5.38", nullptr}, capture);
        CHECK(mod.install());
        set_translation_language_for_tests("german");
        Object* x = fake::call("translate", {fake::str("mymod"), fake::str("$HELLO")});
        CHECK(x && fake::as(x)->s == "Hallo"); py::decref(x);
        x = fake::call("language", {});
        CHECK(x && fake::as(x)->s == "german"); py::decref(x);
        x = fake::call("translation_keys", {fake::str("mymod")});
        CHECK(x && fake::as(x)->items.size() == 1); py::decref(x);
        CHECK(!fake::call("translate", {fake::str("../x"), fake::str("$A")}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("bones", {fake::integer(1)});
        CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("bone_position", {fake::integer(1), fake::str("Bip01 Head")});
        CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("model_scale", {fake::integer(1)});
        CHECK(x == &fake::none_obj); py::decref(x);
        CHECK(!fake::call("set_model_scale", {fake::integer(1), fake::real(100)}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("set_model_scale", {fake::integer(1), fake::real(2)});
        CHECK(as_int(x) == 0); py::decref(x);
        CHECK(!fake::call("set_model_scale", {fake::integer(1), fake::real(2), fake::str("view feet")}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("model_scale_parts", {fake::integer(1)});
        CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("frame_stats", {});
        CHECK(x == &fake::none_obj); py::decref(x);
        frame_mark(1.0);
        frame_mark(1.02);
        x = fake::call("frame_stats", {});
        CHECK(x && fake::as(x)->items.size() == 5); py::decref(x);
        reset_frame_stats();
    }
    set_translation_language_for_tests("");
    set_translations_folder(L"");
    DeleteFileW((folder + L"mymod_german.txt").c_str());
    DeleteFileW((folder + L"mymod_english.txt").c_str());
    RemoveDirectoryW(folder.c_str());
}

static void test_b0540() {
    SECTION("JSON files, values on entities, finding entities");
    // Parsing and writing.
    Json j;
    std::string err;
    CHECK(json_parse("\xEF\xBB\xBF{\"a\": 1, \"b\": [true, false, null, -2.5e1, \"x\\u00e9\\n\\ud83d\\ude00\"], \"a\": 7, \"big\": 12345678901234}", j, err));
    CHECK(j.type == Json::object && j.members.size() == 3 && j.member("a")->i == 7);          // a repeated key: the last counts
    const Json* b = j.member("b");
    CHECK(b && b->items.size() == 5 && b->items[0].b && !b->items[1].b && b->items[2].type == Json::null && b->items[3].d == -25.0 &&
          b->items[4].s == "x\xC3\xA9\n\xF0\x9F\x98\x80" && j.member("big")->i == 12345678901234LL);
    CHECK(!json_parse("{\"a\": 1,}", j, err) && err.find("line 1") == 0);
    CHECK(!json_parse("{\n\"a\" 1}", j, err) && err == "line 2: expected ':'");
    CHECK(!json_parse("[1] 2", j, err) && !json_parse("\"a\nb\"", j, err) && !json_parse("01", j, err));
    std::string deep(170, '['); // reading allows 160 levels
    CHECK(!json_parse(deep + std::string(170, ']'), j, err) && err.find("160") != std::string::npos);
    Json doc;
    CHECK(json_parse("{\"name\":\"Kindred \\\"X\\\"\",\"n\":[1,2.0,0.1],\"empty\":{},\"none\":[]}", doc, err));
    CHECK(json_dump(doc, false) == "{\"name\":\"Kindred \\\"X\\\"\",\"n\":[1,2.0,0.1],\"empty\":{},\"none\":[]}");
    CHECK(json_dump(doc, true) == "{\n  \"name\": \"Kindred \\\"X\\\"\",\n  \"n\": [\n    1,\n    2.0,\n    0.1\n  ],\n  \"empty\": {},\n  \"none\": []\n}\n");
    // Paths.
    CHECK(json_path_valid("") && json_path_valid("a.b[2].c") && json_path_valid("[0]") && !json_path_valid("a..b") && !json_path_valid("a[") &&
          !json_path_valid("a[x]") && !json_path_valid(".a") && !json_path_valid("a."));
    CHECK(json_path_get(doc, "n[1]") && json_path_get(doc, "n[1]")->d == 2.0 && !json_path_get(doc, "n[3]") && !json_path_get(doc, "name.x"));
    Json v = Json::make(Json::integer);
    v.i = 5;
    CHECK(json_path_set(doc, "stats.kills[0]", v) && json_path_get(doc, "stats.kills[0]")->i == 5);
    CHECK(json_path_set(doc, "stats.kills[1]", v) && !json_path_set(doc, "stats.kills[5]", v) && !json_path_set(doc, "name.x", v));
    CHECK(json_path_remove(doc, "stats.kills[0]") && json_path_get(doc, "stats.kills")->items.size() == 1 && !json_path_remove(doc, "nothing"));
    // Files.
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    const std::wstring folder = std::wstring(temp) + L"blse_json_test_" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    set_json_folder(folder);
    CHECK(valid_json_name("mymod") && valid_json_name("mymod/stats") && !valid_json_name("../x") && !valid_json_name("a/.b") &&
          !valid_json_name("a\\b") && !valid_json_name("") && !valid_json_name("a//b"));
    Json back;
    CHECK(json_read_file("mymod/stats", back, err) == JsonRead::missing && json_write_file("mymod/stats", doc, true));
    CHECK(json_read_file("mymod/stats", back, err) == JsonRead::ok && json_dump(back, false) == json_dump(doc, false));
    std::vector<std::string> names;
    CHECK(json_write_file("top", doc, false) && json_list_files("", names) && names.size() == 1 && names[0] == "top" &&
          json_list_files("mymod", names) && names.size() == 1 && names[0] == "stats");

    // Entity records and helpers.
    std::vector<EntityRecord> recs(1);
    recs[0].index = 87;
    recs[0].classname = "npc_VDialogPedestrian";
    recs[0].name = "Knox";
    recs[0].position[0] = -1201.13f; recs[0].position[1] = -2366.66f; recs[0].position[2] = -111.8f;
    recs[0].values = {{"mymod.fed", "i:1"}, {"mymod.note", "s:tab\there\\x\nline"}};
    const std::string rtext = format_entity_records(recs);
    CHECK(rtext == "87\tnpc_VDialogPedestrian\tKnox\t-1201.13 -2366.66 -111.80\tmymod.fed\ti:1\tmymod.note\ts:tab\\there\\\\x\\nline\n");
    const std::vector<EntityRecord> rback = parse_entity_records(rtext + "bad\n0\tx\t\t0 0 0\tk\ti:1\n5\tx\t\t0 0 0\tk\tq:1\n5\tx\t\tnowhere\tk\ti:1\n");
    CHECK(rback.size() == 1 && rback[0].values.size() == 2 && rback[0].values[1].second == "s:tab\there\\x\nline" &&
          std::fabs(rback[0].position[0] - -1201.13f) < 0.01f && std::fabs(rback[0].position[2] - -111.8f) < 0.01f);
    CHECK(valid_entity_data_key("mymod.fed") && !valid_entity_data_key("a b") && !valid_entity_data_key(""));
    for (const char* index : {"5junk", "999999999999999999999999", "0", "-1"})
        CHECK(parse_entity_records(std::string(index) + "\tnpc_x\t\t0 0 0\tk\ti:1\n").empty());
    for (const char* pos : {"nan 0 0", "0 inf 0", "0 0 0 junk"})
        CHECK(parse_entity_records(std::string("5\tnpc_x\t\t") + pos + "\tk\ti:1\n").empty());
    CHECK(parse_entity_records("5\tnpc_x\t\t0 0 0 \tk\ti:1\n").size() == 1);
    CHECK(classname_matches("npc_VPedestrian", "npc_*") && classname_matches("npc_VPedestrian", "NPC_VPEDESTRIAN") &&
          !classname_matches("prop_physics", "npc_*") && classname_matches("x", ""));
    bool flags_ok = false;
    CHECK(parse_find_flags("alive, noplayer", flags_ok) == (find_alive | find_characters | find_no_player) && flags_ok &&
          parse_find_flags("monsters", flags_ok) == 0u && !flags_ok);
    float c[3] = {0, 0, 0};
    std::vector<FoundEntity> found;
    CHECK(!find_entities(c, 100, "", 0, 10, found)); // no game

    // Python.
    fake::reset();
    py::Api api = fake::api();
    MessageBus pybus;
    {
        PythonModule mod(api, pybus, {"b0.5.40", nullptr}, capture);
        CHECK(mod.install());
        Object* d = fake::new_dict();
        fake::DictSetItemString(d, "name", fake::str("Knox"));
        py::decref(fake::as(d)->dict["name"]);
        Object* l = fake::list({fake::integer(1), fake::real(2.5), &fake::none_obj, fake::tuple({fake::str("a")})});
        py::incref(&fake::none_obj);
        fake::DictSetItemString(d, "list", l);
        py::decref(l);
        Object* x = fake::call("json_write", {fake::str("py/test"), d, fake::integer(0)});
        CHECK(as_int(x) == 1); py::decref(x);
        Json written;
        CHECK(json_read_file("py/test", written, err) == JsonRead::ok && json_dump(written, false) == "{\"list\":[1,2.5,null,[\"a\"]],\"name\":\"Knox\"}");
        x = fake::call("json_read", {fake::str("py/test"), fake::str("list[1]")});
        CHECK(x && fake::as(x)->kind == fake::k_float && fake::as(x)->f == 2.5); py::decref(x);
        x = fake::call("json_read", {fake::str("py/test")});
        CHECK(x && fake::as(x)->kind == fake::k_dict && fake::as(x)->dict.size() == 2); py::decref(x);
        x = fake::call("json_set", {fake::str("py/test"), fake::str("stats.kills"), fake::integer(3)});
        CHECK(as_int(x) == 1); py::decref(x);
        x = fake::call("json_read", {fake::str("py/test"), fake::str("stats.kills")});
        CHECK(as_int(x) == 3); py::decref(x);
        x = fake::call("json_set", {fake::str("py/test"), fake::str("name"), (py::incref(&fake::none_obj), &fake::none_obj)});
        CHECK(as_int(x) == 1); py::decref(x);
        x = fake::call("json_read", {fake::str("py/test"), fake::str("name")});
        CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("json_read", {fake::str("missing")});
        CHECK(x == &fake::none_obj); py::decref(x);
        write_test_file(folder + L"broken.json", "{\"a\": }");
        CHECK(!fake::call("json_read", {fake::str("broken")}) && fake::error == fake::p_value_error && fake::error_message.find("broken.json: line 1") == 0); fake::ErrClear();
        CHECK(!fake::call("json_read", {fake::str("../x")}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("json_write", {fake::str("x"), fake::func([](Object*) -> Object* { return nullptr; })}) && fake::error == fake::p_type_error); fake::ErrClear();
        x = fake::call("json_files", {fake::str("py")});
        CHECK(x && fake::as(x)->items.size() == 1); py::decref(x);
        // Entities, without the game: nothing found, nothing stored, bad keys refused.
        x = fake::call("entity_get", {fake::integer(1), fake::str("mymod.fed"), fake::integer(0)});
        CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("entity_set", {fake::integer(1), fake::str("mymod.fed"), fake::integer(1)});
        CHECK(as_int(x) == 0); py::decref(x);
        CHECK(!fake::call("entity_set", {fake::integer(1), fake::str("bad key"), fake::integer(1)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("entity_set", {fake::integer(1), fake::str("k"), fake::func([](Object*) -> Object* { return nullptr; })}) && fake::error == fake::p_type_error); fake::ErrClear();
        x = fake::call("entity_set", {fake::integer(1), fake::str("k"), fake::new_dict()}); // dicts are values since b0.5.42 (no game here: 0)
        CHECK(as_int(x) == 0 && !fake::error); py::decref(x);
        x = fake::call("entity_find", {fake::str("mymod.fed")});
        CHECK(x && fake::as(x)->items.empty()); py::decref(x);
        x = fake::call("find_entities", {fake::real(0), fake::real(0), fake::real(0), fake::real(100)});
        CHECK(x == &fake::none_obj); py::decref(x);
        CHECK(!fake::call("find_entities", {fake::real(0), fake::real(0), fake::real(0), fake::real(100), fake::str(""), fake::str("ghosts")}) && fake::error == fake::p_value_error); fake::ErrClear();
    }
    for (const wchar_t* f : {L"mymod\\stats.json", L"top.json", L"py\\test.json", L"broken.json"}) DeleteFileW((folder + f).c_str());
    RemoveDirectoryW((folder + L"mymod").c_str());
    RemoveDirectoryW((folder + L"py").c_str());
    RemoveDirectoryW(folder.c_str());
    set_json_folder(L"");
}

static void test_b0541() {
    SECTION("damage, velocity");
    // Without the game: nothing happens, nothing crashes.
    float vel[3] = {0, 0, 300};
    CHECK(!deal_damage(nullptr, nullptr, 10, 0) && !push_entity(1, vel, true) && !entity_velocity(1, vel));
    fake::reset();
    py::Api api = fake::api();
    MessageBus pybus;
    {
        PythonModule mod(api, pybus, {"b0.5.41", nullptr}, capture);
        CHECK(mod.install());
        Object* x = fake::call("damage_entity", {fake::integer(1), fake::real(10)});
        CHECK(as_int(x) == 0); py::decref(x);
        CHECK(!fake::call("damage_entity", {fake::integer(1), fake::real(-1)}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("push_entity", {fake::integer(1), fake::real(0), fake::real(0), fake::real(300)});
        CHECK(as_int(x) == 0); py::decref(x);
        CHECK(!fake::call("push_entity", {fake::integer(1), fake::real(0), fake::real(0), fake::real(99999)}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("entity_velocity", {fake::integer(1)});
        CHECK(x == &fake::none_obj); py::decref(x);
        CHECK(!fake::call("fixes", {})); // b0.5.49: no game fixes in BLSE (no such function)
    }
}

static void test_b0542() {
    SECTION("shared database, structured entity values, version check");
    // Entity values may be JSON.
    const std::vector<EntityRecord> recs = parse_entity_records("5\tnpc_x\t\t0 0 0\tmymod.list\tj:[1,2,{\"a\":\"b\"}]\tmymod.bad\tj:[1,\n");
    CHECK(recs.size() == 1 && recs[0].values.size() == 1 && recs[0].values[0].second == "j:[1,2,{\"a\":\"b\"}]");
    fake::reset();
    py::Api api = fake::api();
    MessageBus pybus;
    {
        GameSaveStore store(api);
        set_shared_db_store(&store, GetCurrentThreadId());
        Json v = Json::make(Json::integer);
        v.i = 7;
        CHECK(db_set("mymod.stats.kills", &v) && db_get("mymod.stats.kills", v) && v.i == 7);
        std::vector<std::string> keys;
        CHECK(db_keys("", keys) && keys.size() == 1 && keys[0] == "mymod" && db_keys("mymod.stats", keys) && keys.size() == 1);
        CHECK(!db_set("", &v) && !db_set("mymod.stats.kills.x", &v)); // the root stays an object; kills is a number
        CHECK(db_set("mymod.stats", nullptr) && !db_get("mymod.stats", v) && db_set("nothing.here", nullptr));
        PythonModule mod(api, pybus, {"b0.5.42", nullptr}, capture);
        CHECK(mod.install());
        Object* d = fake::new_dict();
        fake::DictSetItemString(d, "speed", fake::real(1.5));
        py::decref(fake::as(d)->dict["speed"]);
        Object* x = fake::call("db_set", {fake::str("othermod.settings"), d});
        CHECK(as_int(x) == 1); py::decref(x);
        x = fake::call("db_get", {fake::str("othermod.settings.speed")});
        CHECK(x && fake::as(x)->kind == fake::k_float && fake::as(x)->f == 1.5); py::decref(x);
        x = fake::call("db_get", {fake::str("othermod.missing"), fake::integer(3)});
        CHECK(as_int(x) == 3); py::decref(x);
        x = fake::call("db_keys", {});
        CHECK(x && fake::as(x)->items.size() == 2); py::decref(x);
        CHECK(!fake::call("db_set", {fake::str("a..b"), fake::integer(1)}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("version_at_least", {fake::str("b0.5.40")});
        CHECK(as_int(x) == 1); py::decref(x);
        x = fake::call("version_at_least", {fake::str("b9.0")});
        CHECK(as_int(x) == 0); py::decref(x);
        set_shared_db_store(nullptr, 0);
    }
}

static void test_json_limits() {
    SECTION("JSON names and depth");
    CHECK(!valid_json_name("con") && !valid_json_name("NUL") && !valid_json_name("mymod/aux.data") && !valid_json_name("com1") && !valid_json_name("lpt9.x"));
    CHECK(valid_json_name("console") && valid_json_name("com10") && valid_json_name("mymod/conf") && !valid_json_name("trailing.") && !valid_json_name("a/b."));
    std::string deep, error;
    for (int k = 0; k < 129; ++k) deep += '[';
    for (int k = 0; k < 129; ++k) deep += ']';
    Json j;
    CHECK(json_parse(deep, j, error)); // a value 64 deep at a path 64 deep is read back
    std::string deeper;
    for (int k = 0; k < 200; ++k) deeper += '[';
    for (int k = 0; k < 200; ++k) deeper += ']';
    CHECK(!json_parse(deeper, j, error));
}

// Three bones in a row along x: 0 at the origin, 1 at x 10, 2 at x 20 (each 10 from its parent).
static void chain(float (&bones)[3][12]) {
    for (int b = 0; b < 3; ++b) {
        float m[12] = {1, 0, 0, 10.0f * b, 0, 1, 0, 0, 0, 0, 1, 0};
        std::memcpy(bones[b], m, sizeof(m));
    }
}
static bool close_to(float a, float b) { return std::fabs(a - b) < 0.001f; }
static bool placed(const float* m, float x, float y, float z) { return close_to(m[3], x) && close_to(m[7], y) && close_to(m[11], z); }

static void test_companions() {
    SECTION("companions: stored entries, options, re-keyed kept entries, blocked maps");
    std::vector<CompanionEntry> entries(2);
    entries[0].map = "sm_hub_1"; entries[0].index = 345; entries[0].classname = "npc_VHuman"; entries[0].name = "bodyguard";
    entries[0].position[0] = 1.5f; entries[0].position[1] = -2; entries[0].position[2] = 64; entries[0].options = "follow range=900";
    entries[1].map = "la_hub_1"; entries[1].index = 99; entries[1].classname = "npc_VCop"; entries[1].name = "";
    const std::string text = format_companions(entries);
    CHECK(text == "sm_hub_1\t345\tnpc_VHuman\tbodyguard\t1.50 -2.00 64.00\tfollow range=900\nla_hub_1\t99\tnpc_VCop\t\t0.00 0.00 0.00\t\n");
    const std::vector<CompanionEntry> back = parse_companions(text);
    CHECK(back.size() == 2 && back[0].map == "sm_hub_1" && back[0].index == 345 && back[0].name == "bodyguard" && back[0].position[2] == 64 &&
          back[0].options == "follow range=900" && back[1].name.empty() && back[1].options.empty());
    CHECK(parse_companions("x\t1\tc\tn\t0 0 0\t\n").empty());              // index 1 is the player
    CHECK(parse_companions("x\t5\tc\tn\tnot a place\t\n").empty());
    CHECK(parse_companions("x\t5\tc\tn\t0 0 0\n").empty());                 // a field missing
    CHECK(parse_companions("x\t5\tc\tn\t0 0 0\t\r\n").size() == 1);
    entries[0].name = "bad\tname";
    CHECK(format_companions(entries).find("bad") == std::string::npos);    // never written broken

    std::string normalized;
    bool follow = false, stay = false;
    float range = 0;
    CHECK(parse_companion_options("Stay  follow", normalized, follow, stay, range) && follow && stay && range == 0 && normalized == "follow stay");
    CHECK(parse_companion_options("range=512,follow", normalized, follow, stay, range) && follow && !stay && range == 512 && normalized == "follow range=512");
    CHECK(parse_companion_options("", normalized, follow, stay, range) && normalized.empty() && !follow);
    CHECK(parse_companion_options(nullptr, normalized, follow, stay, range) && normalized.empty());
    CHECK(!parse_companion_options("fly", normalized, follow, stay, range));
    CHECK(!parse_companion_options("range=-1", normalized, follow, stay, range) && !parse_companion_options("range=abc", normalized, follow, stay, range));

    const float where[3] = {10, 20, 30};
    int changed = 0;
    const std::string kept = "sm_hub_1\t345\tnpc_VHuman\tbodyguard\t1.00 2.00 3.00\tskin\tskin\t2\n"
                             "sm_hub_1\t346\tnpc_VHuman\tbodyguard\t1.00 2.00 3.00\tskin\tskin\t1\n"
                             "*\t1\tplayer\t\t0.00 0.00 0.00\tcolor\tcolor\t255 0 0 255";
    const std::string moved = rekey_entity_lines(kept, "sm_hub_1", 345, "npc_VHuman", "bodyguard", "la_hub_1", 77, where, changed);
    CHECK(changed == 1);
    CHECK(moved == "la_hub_1\t77\tnpc_VHuman\tbodyguard\t10.00 20.00 30.00\tskin\tskin\t2\n"
                   "sm_hub_1\t346\tnpc_VHuman\tbodyguard\t1.00 2.00 3.00\tskin\tskin\t1\n"
                   "*\t1\tplayer\t\t0.00 0.00 0.00\tcolor\tcolor\t255 0 0 255");
    CHECK(rekey_entity_lines(kept, "sm_hub_1", 345, "npc_VHuman", "other", "x", 1, where, changed) == kept && changed == 0);

    CHECK(!companion_map_blocked("sm_pawnshop_1"));
    CHECK(block_companion_map("SM_Pawnshop_1.bsp", true) && companion_map_blocked("sm_pawnshop_1") && companion_map_blocked("SM_PAWNSHOP_1"));
    CHECK(block_companion_map("sm_pawnshop_1", false) && !companion_map_blocked("sm_pawnshop_1"));
    CHECK(!block_companion_map("", true) && !block_companion_map(nullptr, true));
    CHECK(offsetof(BLSE_HostAPI, set_companion) == offsetof(BLSE_HostAPI, set_keyvalue) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, block_companion_map) == offsetof(BLSE_HostAPI, set_companion) + 2 * sizeof(void*) &&
          offsetof(BLSE_HostAPI, npc_conditions) == offsetof(BLSE_HostAPI, block_companion_map) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, npc_weapon) == offsetof(BLSE_HostAPI, npc_conditions) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, mod_info) == offsetof(BLSE_HostAPI, npc_weapon) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_line) == offsetof(BLSE_HostAPI, mod_info) + sizeof(void*));
    { // b0.5.48: no level in tests
        std::vector<int> ids;
        std::string cls;
        int clip = 1;
        CHECK(!npc_conditions(5, ids) && ids.empty() && !npc_weapon(5, cls, clip) && clip == 0);
    }
    // Without a running level (as in these tests) nothing can be made a companion.
    std::vector<CompanionInfo> list;
    CHECK(!set_companion(5, true, "follow") && !list_companions(false, list));
}

static void test_b0547() {
    SECTION("appearance: bone math, kept entries, options, refusals without the game");
    // Matrices.
    BoneMod none;
    CHECK(none.identity() && none.valid());
    float m[12];
    bone_mod_matrix(none, m);
    CHECK(close_to(m[0], 1) && close_to(m[5], 1) && close_to(m[10], 1) && close_to(m[1], 0) && placed(m, 0, 0, 0));
    BoneMod turn;
    turn.angles[1] = 90; // yaw: x turns to y
    bone_mod_matrix(turn, m);
    CHECK(close_to(m[4], 1) && close_to(m[0], 0));
    BoneMod mixed;
    mixed.scale[0] = 2; mixed.scale[1] = 0.5f; mixed.offset[2] = 3; mixed.angles[0] = 30; mixed.angles[2] = -45;
    float inv[12], id[12];
    bone_mod_matrix(mixed, m);
    CHECK(invert_matrix(m, inv));
    concat_matrix(m, inv, id);
    CHECK(close_to(id[0], 1) && close_to(id[5], 1) && close_to(id[10], 1) && close_to(id[1], 0) && close_to(id[6], 0) && placed(id, 0, 0, 0));
    const float flat[12] = {0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(!invert_matrix(flat, inv));
    BoneMod bad;
    bad.scale[1] = 0;
    CHECK(!bad.valid());
    bad = BoneMod(); bad.offset[0] = 300;
    CHECK(!bad.valid());
    bad = BoneMod(); bad.angles[2] = std::numeric_limits<float>::quiet_NaN();
    CHECK(!bad.valid());

    // The post-pass on a skeleton.
    const int parent[3] = {-1, 0, 1};
    const bool all[3] = {true, true, true};
    float bones[3][12];
    BoneMod twice;
    for (float& s : twice.scale) s = 2;
    const BoneMod* mods[3] = {&twice, nullptr, nullptr};
    chain(bones);
    apply_bone_mods(3, parent, all, mods, &bones[0][0]);
    CHECK(placed(bones[0], 0, 0, 0) && close_to(bones[0][0], 2) && placed(bones[1], 20, 0, 0) && close_to(bones[1][0], 2) && placed(bones[2], 40, 0, 0)); // children follow
    twice.options = bone_alone;
    chain(bones);
    apply_bone_mods(3, parent, all, mods, &bones[0][0]);
    CHECK(close_to(bones[0][0], 2) && placed(bones[1], 10, 0, 0) && close_to(bones[1][0], 1) && placed(bones[2], 20, 0, 0)); // alone: children as they were
    BoneMod raise;
    raise.offset[2] = 5;
    const BoneMod* middle[3] = {nullptr, &raise, nullptr};
    chain(bones);
    apply_bone_mods(3, parent, all, middle, &bones[0][0]);
    CHECK(placed(bones[0], 0, 0, 0) && placed(bones[1], 10, 0, 5) && placed(bones[2], 20, 0, 5));
    const BoneMod* turned[3] = {&turn, nullptr, nullptr};
    chain(bones);
    apply_bone_mods(3, parent, all, turned, &bones[0][0]);
    CHECK(placed(bones[1], 0, 10, 0) && placed(bones[2], 0, 20, 0));
    // A later pass of the same frame: bone 0 was built (and changed) before, the game built 1 and 2
    // on the changed one: nothing more to do.
    twice.options = 0;
    const BoneMod* first[3] = {&twice, nullptr, nullptr};
    chain(bones);
    apply_bone_mods(3, parent, all, first, &bones[0][0]);
    float after[3][12];
    std::memcpy(after, bones, sizeof(after));
    const bool later[3] = {false, true, true};
    apply_bone_mods(3, parent, later, first, &bones[0][0]);
    CHECK(std::memcmp(after, bones, sizeof(after)) == 0 || (placed(bones[1], 20, 0, 0) && placed(bones[2], 40, 0, 0)));
    const bool none_built[3] = {false, false, false};
    chain(bones);
    apply_bone_mods(3, parent, none_built, first, &bones[0][0]);
    CHECK(placed(bones[0], 0, 0, 0) && close_to(bones[0][0], 1) && placed(bones[2], 20, 0, 0)); // not built now: left alone
    const int odd[3] = {-1, 2, 0}; // a parent after its child counts as none
    chain(bones);
    apply_bone_mods(3, odd, all, mods, &bones[0][0]);
    CHECK(placed(bones[1], 10, 0, 0));

    // Kept entries and option words.
    BoneMod kept;
    kept.scale[0] = 1.5f; kept.offset[1] = -2; kept.angles[2] = 10; kept.options = bone_keep | bone_hitboxes;
    BoneMod back;
    CHECK(parse_bone_mod(format_bone_mod(kept), back) && back.scale[0] == 1.5f && back.offset[1] == -2.0f && back.angles[2] == 10.0f &&
          back.options == (bone_keep | bone_hitboxes));
    CHECK(!parse_bone_mod("1 1 1", back) && !parse_bone_mod("", back));
    std::vector<KeptLook> looks(2);
    looks[0].map = "*"; looks[0].index = 1; looks[0].kind = "bone"; looks[0].key = "Bip01 Head"; looks[0].value = format_bone_mod(kept);
    looks[1].map = "sm_hub_1"; looks[1].index = 87; looks[1].classname = "npc_VHuman"; looks[1].name = "Knox"; looks[1].position[0] = 10.5f;
    looks[1].kind = "color"; looks[1].key = "color"; looks[1].value = "255 0 0 128";
    const std::string text = format_looks(looks);
    std::vector<KeptLook> read = parse_looks(text + "bad line\n*\t0\tx\t\t0 0 0\tbone\tb\t1\nsm\t5\tx\t\tnope\tbone\tb\t1\n*\t2\tx\t\t0 0 0\t\tb\t1\n");
    CHECK(read.size() == 2 && read[0].map == "*" && read[0].key == "Bip01 Head" && read[1].name == "Knox" && read[1].index == 87 &&
          read[1].position[0] == 10.5f && read[1].value == "255 0 0 128" && read[1].kind == "color");
    bool ok = false;
    CHECK(parse_bone_options("hitboxes keep", ok) == (bone_hitboxes | bone_keep) && ok);
    CHECK(parse_bone_options("Alone", ok) == bone_alone && ok && parse_bone_options("", ok) == 0 && ok);
    parse_bone_options("hitboxes big", ok);
    CHECK(!ok);
    CHECK(bone_options_text(bone_hitboxes | bone_alone | bone_keep) == "hitboxes alone keep" && bone_options_text(0).empty());
    CHECK(parse_flex_options("keep", ok) == flex_keep && ok && parse_look_options("fade, keep", ok) == (look_fade | look_keep) && ok);
    parse_look_options("hitboxes", ok);
    CHECK(!ok);

    // Without the game: nothing (and no crash).
    BoneMod got;
    std::vector<std::string> names;
    float v = 0;
    int skin = 0, rgba[4];
    std::vector<BodyGroup> groups;
    CHECK(!bone_transform(1, "Bip01 Head", got) && !set_bone_transform(1, "Bip01 Head", twice) && !reset_bones(1, nullptr) && !modified_bones(1, names));
    CHECK(!flex_names(1, names) && !flex_value(1, "smile", v) && !set_flex(1, "smile", 1) && !release_flex(1, nullptr));
    CHECK(!entity_skin(1, skin) && !set_entity_skin(1, 1) && !body_groups(1, groups) && !set_body_group(1, "head", 1) && !render_color(1, rgba) &&
          !set_render_color(1, 255, 0, 0, -1) && !set_render_mode(1, 2, -1));
    CHECK(bone_options_available() == 0 && flex_options_available() == 0 && look_options_available() == 0);
    CHECK(!install_appearance_drawing(nullptr, nullptr));
    float big[12] = {};
    appearance_client_bones(nullptr, nullptr);
    appearance_server_bones(nullptr, big, 0);
    CHECK(!appearance_has_server_bones());

    // Python.
    fake::reset();
    py::Api api = fake::api();
    MessageBus pybus;
    {
        PythonModule mod(api, pybus, {"b0.5.49", nullptr}, capture);
        CHECK(mod.install());
        Object* x = fake::call("bone_transform", {fake::integer(1), fake::str("Bip01 Head")});
        CHECK(x == &fake::none_obj); py::decref(x);
        CHECK(!fake::call("set_bone_scale", {fake::integer(1), fake::str("Bip01 Head"), fake::real(20)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("set_bone_offset", {fake::integer(1), fake::str("b"), fake::real(0), fake::real(300), fake::real(0)}) && fake::error == fake::p_value_error); fake::ErrClear();
        CHECK(!fake::call("set_bone_scale", {fake::integer(1), fake::str("b"), fake::real(2), fake::str("huge")}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("set_bone_scale", {fake::integer(1), fake::str("Bip01 Head"), fake::real(2), fake::str("keep alone")});
        CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("set_bone_transform", {fake::integer(1), fake::str("b"), fake::real(1), fake::real(1), fake::real(1), fake::real(0), fake::real(0),
                                              fake::real(0), fake::real(0), fake::real(0), fake::real(0)});
        CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("set_bone_angles", {fake::integer(1), fake::str("b"), fake::real(0), fake::real(90), fake::real(0)});
        CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("reset_bones", {fake::integer(1)});
        CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("modified_bones", {fake::integer(1)});
        CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("flex_names", {fake::integer(1)});
        CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("flex", {fake::integer(1), fake::str("smile")});
        CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("flex_range", {fake::integer(1), fake::str("smile")});
        CHECK(x == &fake::none_obj); py::decref(x);
        CHECK(!fake::call("set_flex", {fake::integer(1), fake::str("smile"), fake::real(1), fake::str("forever")}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("set_flex", {fake::integer(1), fake::str("smile"), fake::real(1)});
        CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("release_flex", {fake::integer(1), fake::str("smile")});
        CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("entity_skin", {fake::integer(1)});
        CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("skin_count", {fake::integer(1)});
        CHECK(x == &fake::none_obj); py::decref(x);
        CHECK(!fake::call("set_entity_skin", {fake::integer(1), fake::integer(-2)}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("set_entity_skin", {fake::integer(1), fake::integer(1), fake::str("fade keep")});
        CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("body_groups", {fake::integer(1)});
        CHECK(x == &fake::none_obj); py::decref(x);
        CHECK(!fake::call("set_body_group", {fake::integer(1), fake::str("head"), fake::integer(1), fake::str("fade")}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("render_color", {fake::integer(1)});
        CHECK(x == &fake::none_obj); py::decref(x);
        CHECK(!fake::call("set_render_color", {fake::integer(1), fake::integer(256), fake::integer(0), fake::integer(0)}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("set_render_color", {fake::integer(1), fake::integer(255), fake::integer(0), fake::integer(0), fake::integer(-1), fake::str("keep")});
        CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("render_mode", {fake::integer(1)});
        CHECK(x == &fake::none_obj); py::decref(x);
        CHECK(!fake::call("set_render_mode", {fake::integer(1), fake::integer(300)}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("set_render_mode", {fake::integer(1), fake::integer(2)});
        CHECK(as_int(x) == 0); py::decref(x);
    }
    // Character creation: refused without the game, the finished payload.
    MessageBus cbus;
    CHECK(!install_chargen_server(nullptr, "x", cbus, 0).installed && !install_chargen_client(nullptr, nullptr).installed && !chargen_active());
    chargen_tick();
    chargen_level_shutdown();
    ChargenSession cs;
    cs.clan = 3; cs.clan_name = "Malkavian"; cs.gender = "female"; cs.name = "Lily"; cs.history = "2"; cs.path = "questionnaire"; cs.mode = 1;
    CHECK(chargen_finished_payload(cs) == std::string("3\0Malkavian\0female\0Lily\0" "2\0questionnaire\0" "1", 41));
    if (GetACP() == 1252) { // the game holds names in the system's code page, plugins and scripts get UTF-8
        CHECK(game_text_utf8("L\xe9on") == "L\xc3\xa9on" && game_text_utf8("Leon") == "Leon" && game_text_utf8("").empty());
        CHECK(utf8_fit("L\xc3\xa9on", 3) == 1 && utf8_fit("L\xc3\xa9on", 4) == 3 && utf8_fit("Leon", 10) == 4 && utf8_fit("Leon", 0) == 0);
        ChargenSession accents;
        accents.name = "L\xe9on";
        CHECK(chargen_finished_payload(accents) == std::string("-1\0\0\0L\xc3\xa9on\0\0manual\0" "0", 20));
    }
    CHECK(chargen_finished_payload(ChargenSession()) == std::string("-1\0\0\0\0\0manual\0" "0", 15));
    {   // The questionnaire is known by its screen in any case, and kept defaults are filled in.
        ChargenSession q;
        CHECK(chargen_popup_name("Trait_Male_vs_Female") == "trait_male_vs_female");
        chargen_note_popup(q, "help_popup0"); CHECK(q.path == "manual");
        chargen_note_popup(q, "trait_male_vs_female"); CHECK(q.path == "questionnaire");
        chargen_note_popup(q, "Hunter_Selection"); CHECK(q.path == "hunter");
        chargen_fill_kept(q, "Player_Toreador", 6, 1);
        CHECK(q.gender == "male" && q.clan == 6 && q.clan_name == "Player_Toreador" && q.history == "-1");
        q.gender = "female"; q.clan = 2; q.clan_name = "Player_Brujah"; q.history = "10";
        chargen_fill_kept(q, "Player_Toreador", 6, 1);
        CHECK(q.gender == "female" && q.clan == 2 && q.clan_name == "Player_Brujah" && q.history == "10");
        ChargenSession u; chargen_fill_kept(u, "", -1, -1);
        CHECK(u.gender.empty() && u.clan == -1 && u.history == "-1");
    }
    CHECK(std::string(BLSE_MSG_CHARGEN_FINISHED) == "blse.chargen_finished" && std::string(BLSE_MSG_CHARGEN_STEP) == "blse.chargen_step");
    // The plugin table: the appearance block follows hud_in_menus.
    CHECK(offsetof(BLSE_HostAPI, bone_transform) == offsetof(BLSE_HostAPI, hud_in_menus) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, set_render_mode) == offsetof(BLSE_HostAPI, bone_transform) + 14 * sizeof(void*) &&
          offsetof(BLSE_HostAPI, provide_file) == offsetof(BLSE_HostAPI, entity_materials) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, entity_materials) == offsetof(BLSE_HostAPI, set_render_mode) + 3 * sizeof(void*));
    // Mod folders (b0.5.48): appended after the appearance functions.
    CHECK(offsetof(BLSE_HostAPI, mod_file_owner) == offsetof(BLSE_HostAPI, provide_file) + 4 * sizeof(void*) &&
          offsetof(BLSE_HostAPI, add_dialog) == offsetof(BLSE_HostAPI, mod_file_owner) + sizeof(void*));
    std::vector<std::pair<std::string, std::string>> swaps;
    CHECK(!materials_available() && !set_entity_material(1, "body", "x/y") && !remove_entity_material(1, nullptr) && !entity_materials(1, swaps) &&
          !model_materials(1, names) && !install_material_drawing(nullptr, nullptr, nullptr));
}

static void test_b0546() {
    SECTION("spawning, inventories, controls, blocked screens, HUD in menus");
    CHECK(valid_entity_class("npc_VHuman") && valid_entity_class("item_w_knife") && !valid_entity_class("") && !valid_entity_class("a b") &&
          !valid_entity_class("../x") && !valid_entity_class(std::string(64, 'a').c_str()));
    std::string error;
    const float at[3] = {0, 0, 0};
    CHECK(spawn_entity("npc_VHuman", at, 0, {}, error) == no_entity && !error.empty());
    CHECK(!teleport_entity(1, at, nullptr) && !give_item(1, "item_w_knife") && remove_item(1, "item_w_knife", 1) == 0 &&
          item_count(1, "item_w_knife") == -1 && !equip_item(1, "item_w_knife") && !drop_item(1, "item_w_knife") && !move_item(1, 2, "item_w_knife"));
    CHECK(blockable_screen("inventory") && blockable_screen("game_menu") && blockable_screen("map") && blockable_screen("journal") &&
          !blockable_screen("loading") && !blockable_screen("console") && !blockable_screen("options") && !blockable_screen("nonsense") &&
          !blockable_screen(nullptr));
    CHECK(!menu_key_blocked("I", "slot6"));
    CHECK(menu_block(7, "inventory", true) && menu_block(8, "inventory", true) && menu_block(7, "map", true) && !menu_block(7, "loading", true));
    CHECK(blocked_screens().size() == 2 && menu_key_blocked("I", "slot6") && menu_key_blocked("F4", "slot6") && menu_key_blocked("M", "showmapscreen") &&
          !menu_key_blocked("C", "+chareditor") && !menu_key_blocked("ESCAPE", "cancelselect") && !menu_key_blocked("W", "+forward"));
    CHECK(menu_key_blocked("I", "slot6", false) && !menu_key_blocked("W", "+forward", false));
    menu_unblock_owner(7);
    CHECK(blocked_screens().size() == 1 && blocked_screens()[0] == "inventory");
    CHECK(menu_block(8, "inventory", false) && blocked_screens().empty());
    HudOverlay hud;
    CHECK(hud.set_box(5, "panel", 0.1f, 0.1f, 0.2f, 0.2f, 0x000000FFu, 0) == HudSet::ok && hud.set_clickable(5, "panel", true));
    std::string id;
    Owner who = 0;
    CHECK(hud.hit_test(0.15f, 0.15f, id, who) && id == "panel");
    hud.set_menus_only(true);
    CHECK(!hud.hit_test(0.15f, 0.15f, id, who));
    CHECK(hud.set_in_menus(5, "panel", true) && hud.hit_test(0.15f, 0.15f, id, who) && !hud.set_in_menus(5, "missing", true));
    hud.set_menus_only(false);
    std::string value;
    CHECK(menu_value("inventory", "x", value) != MenuResult::ok && menu_set_value("inventory", "x", "1") != MenuResult::ok);
    CHECK(menu_add_checkbox(5, "inventory", "", "c", "Check", true, 0, 0, 10, 10) != MenuResult::ok &&
          menu_add_slider(5, "inventory", "", "s", 0, 10, 5, 0, 0, 10, 10) != MenuResult::ok &&
          menu_add_dropdown(5, "inventory", "", "d", {"a", "b"}, "a", 0, 0, 10, 10) != MenuResult::ok &&
          menu_list_add(5, "inventory", "l", "r", "Row", 24) != MenuResult::ok);
    CHECK(offsetof(BLSE_HostAPI, hud_in_menus) == offsetof(BLSE_HostAPI, spawn_entity) + 19 * sizeof(void*) &&
          offsetof(BLSE_HostAPI, spawn_entity) == offsetof(BLSE_HostAPI, npc_leader) + sizeof(void*));
    CHECK(std::string(BLSE_MSG_MENU_CHANGED) == "blse.menu_changed" && std::string(BLSE_MSG_MENU_BLOCKED) == "blse.menu_blocked");
}

static void test_b0545() {
    SECTION("NPC AI: names, refusals without a level, plugin API layout");
    CHECK(parse_disposition("hate") == 1 && parse_disposition("D_FR") == 2 && parse_disposition("Like") == 3 && parse_disposition("d_nu") == 4);
    CHECK(parse_disposition("love") == 0 && parse_disposition("") == 0 && parse_disposition(nullptr) == 0);
    CHECK(std::string(disposition_name(1)) == "hate" && std::string(disposition_name(4)) == "neutral" && std::string(disposition_name(9)).empty());
    CHECK(std::string(npc_state_name(2)) == "combat" && std::string(npc_state_name(3)) == "alert" && std::string(npc_state_name(8)) == "fleeing" &&
          std::string(npc_state_name(14)) == "criminal_suspicion" && std::string(npc_state_name(15)) == "unknown" && std::string(npc_state_name(-1)) == "unknown");
    CHECK(!npc_ai_available() && !set_relationship(2, 1, 1, 0) && !set_enemy(2, 1) && npc_enemy(2) == no_entity && npc_state(2) == -1);
    std::string name;
    NpcSenses senses;
    const float point[3] = {0, 0, 0};
    CHECK(!start_schedule(2, "SCHED_TROIKA_FLEE") && !npc_schedule(2, name) && !move_npc(2, 1, false) && !move_npc_to(2, point, true) &&
          !follow_npc(2, 1) && !npc_senses(2, senses) && !set_npc_sense(2, "sight", 100));
    CHECK(!fire_input(2, "Kill", nullptr, no_entity));
    CHECK(offsetof(BLSE_HostAPI, fire_input) > offsetof(BLSE_HostAPI, translate_text) &&
          offsetof(BLSE_HostAPI, npc_leader) == offsetof(BLSE_HostAPI, fire_input) + 12 * sizeof(void*));
    CHECK(npc_leader(2) == no_entity);
    CHECK(std::string(BLSE_MSG_NPC_SCHEDULE) == "blse.npc_schedule" && std::string(BLSE_MSG_NPC_STATE) == "blse.npc_state");
}

static void test_b0544() {
    SECTION("failed game code shown on one log line");
    CHECK(code_for_log("a = 1\nb = 2\n", 100) == "a = 1 | b = 2");
    CHECK(code_for_log("x\r\n\ty", 100) == "x |  y");
    CHECK(code_for_log("abcdef", 3) == "abc..." && code_for_log(nullptr, 10) == "(none)");
    CHECK(is_ccmd_read("__main__.ccmd.wc_create") && is_ccmd_read("__main__.ccmd.createplayer") && !is_ccmd_read("__main__.ccmd.") &&
          !is_ccmd_read("__main__.ccmd.x = 1") && !is_ccmd_read("__main__.ccmd.x()") && !is_ccmd_read("__main__.G.x") && !is_ccmd_read(nullptr));
}

static void test_b0543() {
    SECTION("placeholders, every mod's translations, interface text");
    CHECK(fill_placeholders("Found {} {}", {"5", "coins"}) == "Found 5 coins" && fill_placeholders("a {} b", {}) == "a {} b" &&
          fill_placeholders("{}{}", {"x"}) == "x{}");
    std::string key;
    std::vector<std::string> params;
    CHECK(split_placeholders("$FOUND{5}{$GOLD}", key, params) && key == "$FOUND" && params.size() == 2 && params[1] == "$GOLD");
    CHECK(split_placeholders("$PLAIN", key, params) && key == "$PLAIN" && params.empty());
    CHECK(!split_placeholders("$BAD{x", key, params) && !split_placeholders("$BAD{x}y", key, params) && !split_placeholders("$BAD}", key, params));
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    const std::wstring folder = std::wstring(temp) + L"blse_tr43_" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    CreateDirectoryW(folder.c_str(), nullptr);
    write_test_file(folder + L"amod_english.txt", "$FOUND\tFound {} {}\n$GOLD\tgold coins\n$HELLO\tHello, {}!\n");
    write_test_file(folder + L"bmod_english.txt", "$HELLO\tHi from b\n$OTHER\tOther\n");
    write_test_file(folder + L"amod_german.txt", "$GOLD\tGoldm\xC3\xBCnzen\n");
    set_translations_folder(folder);
    set_translation_language_for_tests("german");
    std::string t;
    CHECK(translate("amod", "$FOUND{5}{$GOLD}", t) && t == "Found 5 Goldm\xC3\xBCnzen");   // template from English, parameter in German
    CHECK(translate_text("$HELLO{Knox}", t) && t == "Hello, Knox!");                         // amod's file comes first
    CHECK(translate_text("$OTHER", t) && t == "Other" && !translate_text("$MISSING", t) && !translate_text("plain", t));
    CHECK(ui_text("$GOLD") == "Goldm\xC3\xBCnzen" && ui_text("$5 a night") == "$5 a night" && ui_text("Knox") == "Knox");
    CHECK(translate("amod", "$NOPE{1}", t) && t == "NOPE"); // a missing key: the key without '$'
    set_translation_language_for_tests("");
    set_translations_folder(L"");
    for (const wchar_t* f : {L"amod_english.txt", L"bmod_english.txt", L"amod_german.txt"}) DeleteFileW((folder + f).c_str());
    RemoveDirectoryW(folder.c_str());
}

static std::wstring ini_test_mod_dir; // the mod folder of the settings locator test
static void test_b0537() {
    SECTION("settings files, restyling helpers, crash reports, stat order");
    // INI text.
    const std::string text = "\xEF\xBB\xBF; Sprint settings\r\ntop = 1\r\n[Sprint]\r\nKey = ALT\r\nfactor= 1.6 \r\nname = \"  spaced  \"\r\n"
                             "# a comment\r\ncolor = #FF0000\r\nkey = second\r\n\r\n[Other]\r\nkey = other\r\n";
    std::string v;
    CHECK(ini_lookup(text, "sprint", "key", v) && v == "ALT"); // case-insensitive; the first one counts
    CHECK(ini_lookup(text, "Sprint", "factor", v) && v == "1.6");
    CHECK(ini_lookup(text, "Sprint", "name", v) && v == "  spaced  ");
    CHECK(ini_lookup(text, "Sprint", "color", v) && v == "#FF0000"); // not a comment
    CHECK(ini_lookup(text, "", "top", v) && v == "1" && ini_lookup(text, "Other", "key", v) && v == "other");
    CHECK(!ini_lookup(text, "Sprint", "missing", v) && !ini_lookup(text, "Nope", "key", v) && !ini_lookup(text, "Sprint", "# a comment", v));
    const std::vector<std::string> sections = ini_section_names(text);
    CHECK(sections.size() == 2 && sections[0] == "Sprint" && sections[1] == "Other");
    const std::vector<std::string> keys = ini_key_names(text, "sprint");
    CHECK(keys.size() == 4 && keys[0] == "Key" && keys[3] == "color");
    // b0.5.49: an empty section goes (the old [Fixes]), one with keys stays.
    CHECK(ini_drop_empty_section("[Translations]\nlanguage = auto\n\n[Fixes]\n; old\n", "fixes") == "[Translations]\nlanguage = auto\n" &&
          ini_drop_empty_section("[X]\nk = 1\n\n[Fixes]\n\n[A]\nk = 1\n", "Fixes") == "[X]\nk = 1\n\n[A]\nk = 1\n" &&
          ini_drop_empty_section("[Fixes]\nx = 1\n", "Fixes") == "[Fixes]\nx = 1\n" &&
          ini_drop_empty_section("[A]\nk = 1\n", "Fixes") == "[A]\nk = 1\n");
    // Updating keeps the rest (comments, line breaks); new keys go after the section's last key.
    std::string t2 = ini_update(text, "Sprint", "factor", "2");
    CHECK(ini_lookup(t2, "Sprint", "factor", v) && v == "2" && t2.find("# a comment\r\n") != std::string::npos && t2.find("; Sprint settings") != std::string::npos);
    t2 = ini_update(t2, "Sprint", "stamina", "6");
    CHECK(ini_lookup(t2, "Sprint", "stamina", v) && v == "6" && t2.find("stamina = 6\r\n\r\n[Other]") != std::string::npos);
    t2 = ini_update(t2, "New", "a", " b ");
    CHECK(ini_lookup(t2, "New", "a", v) && v == " b " && t2.find("[New]\r\na = \" b \"\r\n") != std::string::npos);
    t2 = ini_update(t2, "Sprint", "Key", nullptr);
    CHECK(!ini_lookup(t2, "Sprint", "key", v) && ini_lookup(t2, "Other", "key", v) && v == "other"); // every copy in the section went
    CHECK(t2.compare(0, 3, "\xEF\xBB\xBF") == 0 && ini_update("a = 1\n", "", "a", "2").compare(0, 1, "a") == 0); // BOM kept, none added
    CHECK(ini_update("", "S", "k", "v") == "[S]\nk = v\n" && ini_update("", "", "k", "v") == "k = v\n");
    CHECK(valid_ini_name("sprint") && valid_ini_name("my-mod_2.x") && !valid_ini_name("../x") && !valid_ini_name(".hidden") &&
          !valid_ini_name("a/b") && !valid_ini_name(""));
    CHECK(!valid_ini_name("con") && !valid_ini_name("NUL") && !valid_ini_name("com1") && !valid_ini_name("lpt9.x") &&
          valid_ini_name("console") && valid_ini_name("com10") && valid_ini_name("conx"));
    CHECK(valid_ini_key("k") && !valid_ini_key("") && !valid_ini_key("a=b") && !valid_ini_key("[x") && !valid_ini_key(";c") &&
          valid_ini_section("") && !valid_ini_section("a]") && !valid_ini_value("a\nb") && valid_ini_value(""));
    // Files.
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    const std::wstring folder = std::wstring(temp) + L"blse_ini_test_" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    CHECK(!ini_get("sprint", "Sprint", "key", v)); // no folder yet
    set_ini_folder(folder);
    CHECK(!ini_get("sprint", "Sprint", "key", v)); // no file
    CHECK(ini_set("sprint", "Sprint", "key", "ALT") && ini_set("sprint", "Sprint", "factor", "1.6") && ini_get("sprint", "sprint", "KEY", v) && v == "ALT");
    std::vector<std::string> names;
    CHECK(ini_sections("sprint", names) && names.size() == 1 && ini_keys("sprint", "Sprint", names) && names.size() == 2);
    CHECK(ini_set("sprint", "Sprint", "key", nullptr) && !ini_get("sprint", "Sprint", "key", v) && !ini_set("../evil", "S", "k", "v"));
    CHECK(GetFileAttributesW((folder + L"sprint.ini.tmp").c_str()) == INVALID_FILE_ATTRIBUTES);
    // A successful update must remain readable; refusal must preserve the original bytes.
    const std::wstring large_path = folder + L"large.ini";
    std::string large = "[S]\nk = old\n;";
    large.append((1u << 20) - large.size() - 1, 'x');
    large += '\n';
    write_test_file(large_path, large);
    CHECK(ini_get("large", "S", "k", v) && v == "old");
    CHECK(!ini_set("large", "S", "extra", "value"));
    CHECK(ini_get("large", "S", "k", v) && v == "old");
    FILE* large_file = _wfopen(large_path.c_str(), L"rb");
    CHECK(large_file != nullptr);
    if (large_file) {
        std::string preserved(large.size() + 1, '\0');
        const std::size_t got = fread(&preserved[0], 1, preserved.size(), large_file);
        preserved.resize(got);
        CHECK(preserved == large);
        fclose(large_file);
    }
    CHECK(GetFileAttributesW((large_path + L".tmp").c_str()) == INVALID_FILE_ATTRIBUTES);
    DeleteFileW(large_path.c_str());

    // Python.
    fake::reset();
    py::Api api = fake::api();
    MessageBus pybus;
    {
        PythonModule mod(api, pybus, {"b0.5.37", nullptr}, capture);
        CHECK(mod.install());
        Object* x = fake::call("ini_set", {fake::str("sprint"), fake::str("Sprint"), fake::str("factor"), fake::real(1.5)});
        CHECK(as_int(x) == 1); py::decref(x);
        x = fake::call("ini_set", {fake::str("sprint"), fake::str("Sprint"), fake::str("seconds"), fake::integer(6)}); py::decref(x);
        x = fake::call("ini_get", {fake::str("sprint"), fake::str("Sprint"), fake::str("factor"), fake::real(1.0)});
        CHECK(x && fake::as(x)->kind == fake::k_float && fake::as(x)->f == 1.5); py::decref(x);
        x = fake::call("ini_get", {fake::str("sprint"), fake::str("Sprint"), fake::str("seconds"), fake::integer(1)});
        CHECK(as_int(x) == 6); py::decref(x);
        x = fake::call("ini_get", {fake::str("sprint"), fake::str("Sprint"), fake::str("factor")});
        CHECK(x && fake::as(x)->s == "1.5"); py::decref(x);
        x = fake::call("ini_get", {fake::str("sprint"), fake::str("Sprint"), fake::str("factor"), fake::integer(3)});
        CHECK(as_int(x) == 3); py::decref(x); // not a whole number: the default
        x = fake::call("ini_get", {fake::str("sprint"), fake::str("Sprint"), fake::str("missing")});
        CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("ini_set", {fake::str("sprint"), fake::str("Sprint"), fake::str("seconds"), &fake::none_obj});
        CHECK(as_int(x) == 1 && !ini_get("sprint", "Sprint", "seconds", v)); py::decref(x);
        CHECK(!fake::call("ini_get", {fake::str("a/b"), fake::str("S"), fake::str("k")}) && fake::error == fake::p_value_error);
        fake::ErrClear();
        x = fake::call("ini_sections", {fake::str("nofile")}); CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("ini_keys", {fake::str("sprint"), fake::str("Sprint")}); CHECK(x && fake::as(x)->items.size() == 1); py::decref(x);
        // Restyling needs the game's menus; argument checks work without them.
        CHECK(!fake::call("menu_set_colors", {fake::str("x"), fake::str(""), fake::str("red")}) && fake::error == fake::p_value_error);
        fake::ErrClear();
        CHECK(!fake::call("menu_set_font", {fake::str("x"), fake::str(""), fake::str("Tahoma"), fake::integer(200)}) && fake::error == fake::p_value_error);
        fake::ErrClear();
        x = fake::call("menu_set_colors", {fake::str("x"), fake::str(""), fake::str("#FF0000")}); CHECK(as_int(x) == 0); py::decref(x);
    }
    // 0.7: a mod's settings in its own folder. The locator says where a name lives; a 0.6 file in the
    // settings folder moves there once, and a name without a folder stays in the settings folder.
    ini_test_mod_dir = std::wstring(temp) + L"blse_ini_mod_" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    CHECK(ini_set("modx", "S", "k", "old")); // written by "0.6" (no locator): the settings folder
    set_ini_locator([](const char* name) { return std::string(name) == "modx" ? ini_test_mod_dir : std::wstring(); });
    CHECK(ini_path("modx") == ini_test_mod_dir + L"modx.ini" && ini_path("sprint") == folder + L"sprint.ini" && ini_path("../x").empty());
    CreateDirectoryW(ini_test_mod_dir.c_str(), nullptr);
    const auto moved = ini_move_old_files();
    CHECK(moved.size() == 1 && moved[0].find("modx.ini moved") != std::string::npos);
    CHECK(GetFileAttributesW((folder + L"modx.ini").c_str()) == INVALID_FILE_ATTRIBUTES && ini_get("modx", "S", "k", v) && v == "old");
    CHECK(GetFileAttributesW((folder + L"sprint.ini").c_str()) != INVALID_FILE_ATTRIBUTES); // no mod folder: stays
    CHECK(ini_set("modx", "S", "k", "new") && ini_get("modx", "S", "k", v) && v == "new");
    // Both places hold one: the new one is used, the old one is left and named in the log.
    set_ini_locator(nullptr);
    CHECK(ini_set("modx", "S", "k", "stale"));
    set_ini_locator([](const char* name) { return std::string(name) == "modx" ? ini_test_mod_dir : std::wstring(); });
    const auto both = ini_move_old_files();
    CHECK(both.size() == 1 && both[0].find("is not used") != std::string::npos && ini_get("modx", "S", "k", v) && v == "new");
    set_ini_locator(nullptr);
    DeleteFileW((folder + L"modx.ini").c_str());
    DeleteFileW((ini_test_mod_dir + L"modx.ini").c_str());
    RemoveDirectoryW(ini_test_mod_dir.substr(0, ini_test_mod_dir.size() - 1).c_str());
    DeleteFileW((folder + L"sprint.ini").c_str());
    RemoveDirectoryW(folder.c_str());
    set_ini_folder(L"");

    // vgui keeps colors as R, G, B, A bytes.
    CHECK(rgba_to_panel(0x11223344u) == 0x44332211u && panel_to_rgba(0x44332211u) == 0x11223344u);

    // A crash inside a BLSE function a plugin called names it; the plugin's own code does not.
    {
        Fault f;
        HostCallScope scope("python_exec");
        auto crash = [] { volatile int* p = nullptr; *p = 1; };
        CHECK(!guarded_call(crash, f) && f.host_call && std::string(f.host_call) == "python_exec");
        Fault g;
        CHECK(!guarded(crash, g) && !g.host_call && current_host_call() && std::string(current_host_call()) == "python_exec");
    }
    CHECK(!current_host_call());
    {
        HostCallScope main_call("main-thread call");
        bool worker_clean = false, worker_scoped = false;
        std::thread worker([&] {
            worker_clean = current_host_call() == nullptr;
            HostCallScope worker_call("worker call");
            worker_scoped = std::strcmp(current_host_call(), "worker call") == 0;
        });
        worker.join();
        CHECK(worker_clean && worker_scoped);
        CHECK(std::strcmp(current_host_call(), "main-thread call") == 0);
    }
    CHECK(!current_host_call());

    // Stat changes made by a subscriber while another is delivered come after it.
    MessageBus bus;
    b0537::bus = &bus;
    b0537::order.clear();
    bus.subscribe(5, "t.stat", [](const char*, const void* p, std::size_t n, void*) {
        const std::string what(static_cast<const char*>(p), n);
        if (what == "a") deliver_stat_event_for_tests(b0537::bus, "t.stat", "b"); // a nested change
    }, nullptr);
    bus.subscribe(6, "t.stat", [](const char*, const void* p, std::size_t n, void*) {
        b0537::order.push_back(std::string(static_cast<const char*>(p), n));
    }, nullptr);
    deliver_stat_event_for_tests(&bus, "t.stat", "a");
    CHECK(b0537::order.size() == 2 && b0537::order[0] == "a" && b0537::order[1] == "b");
}

static void test_files_b0535() {
    SECTION("settings, files, items not loaded yet");
    // Files through the game's file system (here: fakes).
    std::string text;
    std::vector<std::string> names;
    CHECK(!read_game_file("cfg/config.cfg", text, 100) && !find_game_files("*.txt", names)); // not bound here
    const GameFileFunctions fns = {fakefs::open, fakefs::close, fakefs::read, fakefs::size, fakefs::find_first, fakefs::find_next, fakefs::find_close};
    set_game_file_functions(&fns, GetCurrentThreadId());
    CHECK(read_game_file("cfg/config.cfg", text, 100) && text == "bind \"w\" \"+forward\"\n" && fakefs::closed == fakefs::opened);
    CHECK(!read_game_file("cfg/config.cfg", text, 5) && !read_game_file("cfg/missing.cfg", text, 100));
    for (int mode : {1, 2, 3}) {
        fakefs::read_mode = mode;
        fakefs::opened = fakefs::closed = 0;
        text = "previous";
        CHECK(!read_game_file("cfg/config.cfg", text, 100) && text.empty());
        CHECK(fakefs::closed == fakefs::opened);
    }
    fakefs::read_mode = 0;
    unsigned total = 0;
    CHECK(read_game_file_start("cfg/config.cfg", nullptr, 1, total) == -1);
    CHECK(read_game_file_start("cfg/config.cfg", nullptr, -1, total) == -1);
    CHECK(read_game_file("cfg/config.cfg", text, 100) && text == "bind \"w\" \"+forward\"\n");
    CHECK(find_game_files("vdata/items/*.txt", names) && names.size() == 3 && fakefs::find_closed == 1); // the same name twice once
    // Audit 5: "*.*" is every name, as in Windows (also without an extension), never a control character.
    CHECK(find_game_files("vdata/items/*.*", names) && names.size() == 5 && names.back() == "readme");
    CHECK(find_game_files("vdata/items/README.*", names) && names.size() == 1 && find_game_files("vdata/items/item_g_ring_gold.*", names) &&
          names.size() == 1 && names[0] == "item_g_ring_gold.txt");
    CHECK(find_game_files("vdata/items/*", names) && names.size() == 5 && find_game_files("vdata/items/*.t?t", names) && names.size() == 3);
    // Items: from their file when the game has not loaded them.
    ItemInfo ii;
    CHECK(item_info_from_text("item_w_thirtyeight", fakefs::item_text, ii) && ii.name == "Colt Police Positive Special" &&
          ii.description == "A purse gun." && ii.type == "weapon_firearm" && ii.price == 70 && ii.sell_price == 70 && ii.weight == 3 &&
          ii.model == "models/weapons/ThirtyEight/info/i_ThirtyEight.mdl");
    CHECK(!item_info_from_text("x", "WeaponData { \"a\" ", ii) && !item_info_from_text("x", "WeaponData { } }", ii));
    CHECK(item_file_info("item_w_thirtyeight", ii) && ii.price == 70 && !item_file_info("../cfg/config", ii) && !item_file_info("item_none", ii));
    const std::vector<std::string> files = item_files();
    CHECK(files.size() == 2 && files[0] == "item_w_thirtyeight" && files[1] == "item_g_ring_gold");

    // Console variables: the engine's list (node +4 the object, +8 the next node) and change events.
    FakeConVar a, b, c;
    a.name = "sv_a"; b.name = "a_command"; c.name = "sv_c";
    b.command = true;
    const void* next_b = &b; const void* next_c = &c;
    std::memcpy(a.pad, &next_b, 4); std::memcpy(b.pad, &next_c, 4);
    a.parent = &a; b.parent = &b; c.parent = &c;
    const void* head = &a;
    set_cvar_finder(find_fake_cvar, GetCurrentThreadId());
    set_cvar_list(&head);
    std::vector<std::string> cv = cvar_names();
    CHECK(cv.size() == 2 && cv[0] == "sv_a" && cv[1] == "sv_c" && cvar_names(true).size() == 3);
    MessageBus bus;
    std::string changed;
    bus.subscribe(5, BLSE_MSG_CVAR_CHANGED, [](const char*, const void* p, std::size_t n, void* u) {
        static_cast<std::string*>(u)->assign(static_cast<const char*>(p), n);
    }, &changed);
    cvar_tick(&bus); // the first look learns the values
    CHECK(changed.empty());
    c.set_value("5");
    Sleep(600); // values are compared twice a second
    cvar_tick(&bus);
    CHECK(changed == std::string("sv_c\0" "1\0" "5", 8));

    // Python.
    fake::reset();
    py::Api api = fake::api();
    MessageBus pybus;
    {
        PythonModule mod(api, pybus, {"b0.5.35", nullptr}, capture);
        CHECK(mod.install());
        Object* x = fake::call("cvars", {}); CHECK(x && fake::as(x)->items.size() == 2); py::decref(x);
        x = fake::call("read_file", {fake::str("cfg/config.cfg")}); CHECK(x && fake::as(x)->s == "bind \"w\" \"+forward\"\n"); py::decref(x);
        x = fake::call("read_file", {fake::str("nope.cfg")}); CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("find_files", {fake::str("vdata/items/*.txt")}); CHECK(x && fake::as(x)->items.size() == 3); py::decref(x);
        x = fake::call("item_files", {}); CHECK(x && fake::as(x)->items.size() == 2); py::decref(x);
        x = fake::call("item_info", {fake::str("item_w_thirtyeight")}); // not loaded: from its file
        CHECK(x && fake::as(x)->items.size() == 8 && fake::as(fake::as(x)->items[3])->i == 70); py::decref(x);
    }
    set_cvar_list(nullptr);
    set_cvar_finder(nullptr, 0);
    set_game_file_functions(nullptr, 0);
}
// ---------------------------------------------------------------- Menus' contents, camera, sounds (b0.5.30)
// Classes with the game's RTTI names and field offsets: Panel name at +0x2c, Label TextImage at +0x5c.
namespace vgui2 {
class Panel {
public:
    virtual void v0() {}
    unsigned char pad[0x28] = {};
    const char* name = nullptr;  // +0x2c
    unsigned char pad2[0x2c] = {};
};
class Label : public Panel {
public:
    void* text_image = nullptr;  // +0x5c
};
}
struct FakeTextImage { unsigned char pad[0x1c] = {}; const wchar_t* text = nullptr; };
struct FakeVPanel {
    unsigned char b[0x48] = {};
    unsigned children[4] = {};
    void set(void* object, short x, short y, short w, short h, bool visible) {
        std::memcpy(b + 0x1c, &object, 4);
        std::memcpy(b + 0x20, &x, 2); std::memcpy(b + 0x22, &y, 2);
        std::memcpy(b + 0x24, &w, 2); std::memcpy(b + 0x26, &h, 2);
        b[0x42] = visible ? 1 : 0;
    }
    void add(FakeVPanel& child) {
        int n = 0;
        std::memcpy(&n, b + 4, 4);
        children[n++] = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(&child));
        std::memcpy(b + 4, &n, 4);
        const unsigned* list = children;
        std::memcpy(b + 0xc, &list, 4);
    }
    unsigned handle() { return static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(this)); }
};
static FakeVPanel fake_root, fake_title, fake_box, fake_unnamed;
static unsigned fake_visible_panel = 0;
static int fake_visible_state = -1;
static void __fastcall fake_set_visible(void*, void*, unsigned vpanel, bool state) {
    fake_visible_panel = vpanel;
    fake_visible_state = state ? 1 : 0;
}
static void* fake_panel_vtable[16] = {};
static struct { void** vtable; } fake_panels = {fake_panel_vtable};
static unsigned fake_screen(const char* name) { return !std::strcmp(name, "inventory") ? fake_root.handle() : 0; }

static void test_menus_camera_sound() {
    SECTION("game menus' contents, camera, sounds");
    vgui2::Panel root_obj, box_obj, unnamed_obj;
    vgui2::Label title_obj;
    root_obj.name = "VBarterUI";
    box_obj.name = "ItemBox";
    title_obj.name = "Title";
    FakeTextImage image;
    image.text = L"Inventory é";
    title_obj.text_image = &image;
    fake_root.set(&root_obj, 0, 0, 800, 600, true);
    fake_title.set(&title_obj, 10, 20, 200, 30, true);
    fake_box.set(&box_obj, 10, 60, 300, 400, false);
    fake_unnamed.set(&unnamed_obj, 1, 2, 3, 4, true);
    fake_root.add(fake_title);
    fake_root.add(fake_box);
    fake_box.add(fake_unnamed);
    fake_panel_vtable[13] = reinterpret_cast<void*>(&fake_set_visible);
    CHECK(rtti_derives_from(&title_obj, ".?AVLabel@vgui2@@") && rtti_derives_from(&title_obj, ".?AVPanel@vgui2@@"));
    CHECK(!rtti_derives_from(&box_obj, ".?AVLabel@vgui2@@") && !rtti_derives_from(nullptr, ".?AVPanel@vgui2@@"));

    std::vector<MenuPanel> panels;
    CHECK(!menu_panels("inventory", panels)); // menus not installed: nothing
    set_menu_test_panels(&fake_panels, fake_screen, GetCurrentThreadId());
    CHECK(!menu_panels("character", panels));
    CHECK(menu_panels("inventory", panels) && panels.size() == 4);
    if (panels.size() == 4) {
        CHECK(panels[0].path.empty() && panels[0].cls == "Panel" && panels[0].w == 800 && !panels[0].label && panels[0].kind == "panel");
        CHECK(panels[1].kind == "label" && panels[1].image.empty());
        CHECK(panels[1].path == "Title" && panels[1].cls == "Label" && panels[1].label && panels[1].text == "Inventory \xc3\xa9" &&
              panels[1].x == 10 && panels[1].y == 20 && panels[1].visible);
        CHECK(panels[2].path == "ItemBox" && !panels[2].visible && panels[2].h == 400);
        CHECK(panels[3].path == "ItemBox/#0" && panels[3].w == 3); // unnamed: by index
    }
    CHECK(menu_set_visible("inventory", "itembox", true) == MenuResult::ok && fake_visible_panel == fake_box.handle() && fake_visible_state == 1);
    CHECK(menu_set_visible("inventory", "#1/#0", false) == MenuResult::ok && fake_visible_panel == fake_unnamed.handle() && fake_visible_state == 0);
    CHECK(menu_set_visible("inventory", "ItemBox/Nope", false) == MenuResult::not_found);
    // "#" needs a number; a segment only matches a whole name.
    CHECK(menu_set_visible("inventory", "#", false) == MenuResult::not_found);
    CHECK(menu_set_visible("inventory", "#1x", false) == MenuResult::not_found);
    CHECK(menu_set_visible("inventory", "Item", false) == MenuResult::not_found);
    CHECK(menu_set_visible("inventory", "ItemBoxes", false) == MenuResult::not_found);
    CHECK(menu_set_visible("inventory", std::string(300, 'a').c_str(), false) == MenuResult::not_found);
    CHECK(menu_set_visible("inventory", "/ItemBox//#0/", true) == MenuResult::ok && fake_visible_panel == fake_unnamed.handle());
    CHECK(menu_set_visible("character", "", false) == MenuResult::not_open);
    CHECK(menu_set_text("inventory", "ItemBox", "x") == MenuResult::not_label);
    CHECK(menu_set_text("inventory", "Title", "x") == MenuResult::failed); // not the game's Label code
    CHECK(menu_move("inventory", "Title", 1, 2, -1, -1) == MenuResult::failed); // not the game's VGUI code
    // b0.5.31: each needs its kind of panel; adding needs client.dll, removing a label the mod added.
    CHECK(menu_set_image("inventory", "Title", "x") == MenuResult::wrong_kind);
    CHECK(menu_press("inventory", "Title") == MenuResult::wrong_kind && menu_press("character", "") == MenuResult::not_open);
    CHECK(menu_command("inventory", "Nope", "Close") == MenuResult::not_found);
    CHECK(menu_add_label(5, "inventory", "", "Mine", "text", 0, 0, 10, 10) == MenuResult::failed);
    CHECK(menu_add_label(5, "inventory", "", "a/b", "text", 0, 0, 10, 10) == MenuResult::failed);
    CHECK(menu_add_button(5, "inventory", "", "Go", "Go", 0, 0, 10, 10) == MenuResult::failed); // no client.dll here
    CHECK(menu_add_image(5, "inventory", "", "Pic", "", 0, 0, 10, 10) == MenuResult::failed);   // an image is needed
    CHECK(menu_add_button(5, "inventory", "", "Title", "x", 0, 0, 10, 10) == MenuResult::wrong_kind); // the game's panel has that name
    CHECK(menu_remove(5, "inventory", "Title") == MenuResult::wrong_kind);
    remove_menu_labels(5);

    // Python.
    fake::reset();
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.30", nullptr}, capture);
        CHECK(mod.install());
        Object* x = fake::call("menu_panels", {fake::str("inventory")});
        CHECK(x && fake::as(x)->items.size() == 4);
        if (x && fake::as(x)->items.size() == 4) {
            auto* title = fake::as(fake::as(x)->items[1]);
            auto* box = fake::as(fake::as(x)->items[2]);
            CHECK(title->items.size() == 11 && fake::as(title->items[0])->s == "Title" && fake::as(title->items[7])->s == "Inventory \xc3\xa9" &&
                  fake::as(title->items[8])->s == "label" && title->items[9] == &fake::none_obj && title->items[10] == &fake::none_obj);
            CHECK(box->items.size() == 11 && box->items[7] == &fake::none_obj && fake::as(box->items[2])->i == 0 && fake::as(box->items[8])->s == "panel");
        }
        py::decref(x);
        x = fake::call("menu_panels", {fake::str("character")}); CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("menu_set_visible", {fake::str("inventory"), fake::str("ItemBox"), fake::integer(0)});
        CHECK(as_int(x) == 1 && fake_visible_state == 0); py::decref(x);
        x = fake::call("menu_set_text", {fake::str("inventory"), fake::str("ItemBox"), fake::str("y")}); CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("open_menus", {}); CHECK(x && fake::as(x)->items.empty()); py::decref(x);
        x = fake::call("camera_mode", {}); CHECK(x == &fake::none_obj); py::decref(x);
        CHECK(!fake::call("set_camera_mode", {fake::str("sideways")}) && fake::error == fake::p_value_error); fake::ErrClear();
        x = fake::call("set_camera_mode", {fake::str("third")}); CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("get_fov", {}); CHECK(x == &fake::none_obj); py::decref(x);
        x = fake::call("set_fov", {fake::integer(90)}); CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("play_sound", {fake::str("player/pl_wade2.wav"), fake::real(0.5), fake::integer(100)}); CHECK(as_int(x) == 0); py::decref(x);
        x = fake::call("stop_sound", {fake::str("player/pl_wade2.wav")}); CHECK(as_int(x) == 0); py::decref(x);
        // Some of the angles but not all: an error, not a silently ignored argument.
        CHECK(!fake::call("set_camera_view", {fake::real(1), fake::real(2), fake::real(3), fake::real(10)}) &&
              fake::error == fake::p_value_error);
        fake::ErrClear();
        x = fake::call("set_camera_view", {fake::real(1), fake::real(2), fake::real(3)}); CHECK(as_int(x) == 0); py::decref(x); // no client.dll
    }
    set_menu_test_panels(nullptr, nullptr, 0);
    { // music over the paused game
        CHECK(is_music_file("music/Crypts.mp3") && is_music_file("Music\\Stems\\a.wav") && is_music_file("*#sound/music/x.mp3") && is_music_file(")/music/x.mp3") &&
              !is_music_file("music/") && !is_music_file("musical/a.mp3") && !is_music_file("radio/music/a.mp3") && !is_music_file("") && !is_music_file(nullptr));
        std::vector<unsigned char> ch(sound_channels * sound_channel_size);
        const char *song = "music/a.mp3", *step = "player/step.wav", *menu_song = "music/menu.mp3";
        auto play = [&](int i, const char* file, int flag) {
            std::memcpy(&ch[i * sound_channel_size], &file, sizeof(file));
            ch[i * sound_channel_size + 0x9d] = static_cast<unsigned char>(flag);
        };
        auto flag = [&](int i) { return static_cast<int>(ch[i * sound_channel_size + 0x9d]); };
        const void* marked[sound_channels] = {};
        play(0, song, 0); play(1, step, 0); play(2, menu_song, 1); play(4, song, 0); play(5, song, 0);
        mark_music_channels(ch.data(), 5, true, marked);
        CHECK(flag(0) == 1 && flag(1) == 0 && flag(2) == 1 && flag(3) == 0 && flag(4) == 1 && flag(5) == 0); // 5 is beyond the count
        play(4, step, 0); // the channel was used for another sound
        mark_music_channels(ch.data(), 5, true, marked);
        CHECK(flag(4) == 0 && !marked[4] && marked[0] == song);
        mark_music_channels(ch.data(), sound_channels, false, marked);
        CHECK(flag(0) == 0 && flag(2) == 1 && !marked[0]); // the game's own flag stays
        CHECK(!music_while_paused(5, true) && !music_while_paused(5, false)); // no engine.dll here
    }
    CHECK(!init_sound(nullptr) && !play_sound("a.wav", 1.0f, 100) && camera_third_person() < 0);
    float view[3], angles[3];
    const float spot[3] = {1, 2, 3};
    CHECK(!camera_view(view, angles) && !play_sound_at("a.wav", spot, 1.0f, 100, 0.8f) && !play_sound_on("a.wav", 2, 1.0f, 100, 0.8f));
    CHECK(!set_camera_view(5, spot, nullptr) && !camera_view_overridden()); // no client.dll here
    clear_camera_view_of(5);
    camera_level_changed();
    camera_tick();
    CHECK(!camera_view_overridden());
    { // the view moved a little: the hands keep their place in it
        PlayerMotion motion;
        CHECK(!set_camera_shift(5, spot, nullptr, nullptr, nullptr) && !player_motion(motion)); // no client.dll here
        clear_camera_shift_of(5);
        auto near3 = [](const float (&a)[3], float x, float y, float z) {
            return std::fabs(a[0] - x) < 1e-3f && std::fabs(a[1] - y) < 1e-3f && std::fabs(a[2] - z) < 1e-3f;
        };
        CameraShift s;
        float at[3] = {100, 200, 50}, look[3] = {0, 90, 0}; // facing +Y: right is +X
        float hands[2][2][3] = {{{100, 210, 48}, {0, 90, 0}}, {{0, 0, 0}, {0, 0, 0}}};
        s.move[0] = 1; s.move[1] = 2; s.move[2] = 3;
        shift_view(s, at, look, hands, 2);
        CHECK(near3(at, 102, 201, 53) && near3(look, 0, 90, 0));
        CHECK(near3(hands[0][0], 102, 211, 51) && near3(hands[0][1], 0, 90, 0));
        CHECK(near3(hands[1][0], 0, 0, 0)); // not in use
        // Rolled by 90 degrees the hands go with the view: what was below is now to the left (+X is right).
        s = CameraShift{};
        s.turn[2] = 90;
        float at2[3] = {100, 200, 50}, look2[3] = {0, 90, 0}, hands2[1][2][3] = {{{100, 210, 48}, {0, 90, 0}}};
        shift_view(s, at2, look2, hands2, 1);
        CHECK(near3(at2, 100, 200, 50) && near3(look2, 0, 90, 90));
        CHECK(near3(hands2[0][0], 98, 210, 50) && near3(hands2[0][1], 0, 90, 90));
        // Any small turn: distance and place in the view stay, also with hands turned away from it.
        s.turn[0] = 3; s.turn[1] = -4; s.turn[2] = 5; s.move[1] = 0.5f;
        float at3[3] = {5, 6, 7}, look3[3] = {-30, 200, 0}, hands3[1][2][3] = {{{15, 9, 4}, {-25, 190, 2}}};
        shift_view(s, at3, look3, hands3, 1);
        const float d0 = 100 + 9 + 9;
        float d1 = 0;
        for (int i = 0; i < 3; ++i) d1 += (hands3[0][0][i] - at3[i]) * (hands3[0][0][i] - at3[i]);
        CHECK(std::fabs(d1 - d0) < 0.01f && near3(look3, -27, 196, 5));
        CameraShift undo; // and back again
        undo.turn[0] = -3; undo.turn[1] = 4; undo.turn[2] = -5;
        shift_view(undo, at3, look3, hands3, 1);
        CHECK(near3(look3, -30, 200, 0) && std::fabs(hands3[0][1][0] + 25) < 0.01f && std::fabs(hands3[0][1][2] - 2) < 0.01f);
        // Hands of their own: moved in the view
        s = CameraShift{};
        s.hands_move[1] = 1; s.hands_turn[2] = 10;
        float at4[3] = {0, 0, 0}, look4[3] = {0, 0, 0}, hands4[1][2][3] = {{{10, 0, 0}, {0, 0, 0}}};
        shift_view(s, at4, look4, hands4, 1);
        CHECK(near3(hands4[0][0], 10, -1, 0) && near3(hands4[0][1], 0, 0, 10) && near3(at4, 0, 0, 0));
    }
    remove_menu_labels(5); // menus not installed and not their thread: nothing to do
    // Sound lengths from file headers.
    {
        // WAV, PCM: 22050 Hz mono 16-bit (44100 bytes a second), 66150 bytes of data = 1.5 s.
        unsigned char wav[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
                                 0x22, 0x56, 0, 0, 0x44, 0xAC, 0, 0, 2, 0, 16, 0, 'd', 'a', 't', 'a', 0x66, 0x02, 0x01, 0};
        CHECK(std::fabs(sound_file_length(wav, 44, 44 + 66150) - 1.5) < 1e-6);
        // Compressed (format 2, ADPCM): the "fact" sample count wins over the byte rate.
        unsigned char adpcm[56] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 2, 0, 1, 0,
                                   0x44, 0xAC, 0, 0, 0x10, 0x27, 0, 0, 0, 2, 4, 0, 'f', 'a', 'c', 't', 4, 0, 0, 0,
                                   0x88, 0x58, 0x01, 0, 'd', 'a', 't', 'a', 0x10, 0x27, 0, 0};
        CHECK(std::fabs(sound_file_length(adpcm, 56, 56 + 10000) - 2.0) < 1e-6); // 88200 samples at 44100 Hz
        // MP3, MPEG-1 layer III, 128 kbit/s, 44.1 kHz, no Xing header: 32000 bytes = 2 s.
        unsigned char mp3[64] = {0xFF, 0xFB, 0x90, 0x00};
        CHECK(std::fabs(sound_file_length(mp3, 64, 32000) - 2.0) < 1e-6);
        // With an ID3v2 tag of 100 bytes before the first frame.
        unsigned char tagged[200] = {'I', 'D', '3', 3, 0, 0, 0, 0, 0, 90};
        tagged[100] = 0xFF; tagged[101] = 0xFB; tagged[102] = 0x90;
        CHECK(std::fabs(sound_file_length(tagged, 200, 32100) - 2.0) < 1e-6);
        // A Xing header with 100 frames (stereo: 32 bytes of side info): 100 * 1152 / 44100 s.
        unsigned char xing[64] = {0xFF, 0xFB, 0x90, 0x00};
        std::memcpy(xing + 36, "Xing", 4); xing[43] = 1; xing[47] = 100;
        CHECK(std::fabs(sound_file_length(xing, 64, 999999) - 100.0 * 1152 / 44100) < 1e-6);
        unsigned char junk[16] = {1, 2, 3};
        CHECK(sound_file_length(junk, 16, 16) < 0 && sound_length("a.wav") < 0);
        // A chunk claiming nearly 2 GB (a broken or hostile file): the search ends, nothing is read
        // outside the bytes given (the offset used to overflow and go negative).
        unsigned char huge[32] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'J', 'U', 'N', 'K', 0xF0, 0xFF, 0xFF, 0x7F};
        CHECK(sound_file_length(huge, 32, 32) < 0);
        huge[16] = 0xFF; huge[17] = 0xFF; huge[18] = 0xFF; huge[19] = 0xFF;
        CHECK(sound_file_length(huge, 32, 32) < 0);
    }
}
// ---------------------------------------------------------------- Hooks for plugins, gameplay (b0.5.28)
extern "C" __declspec(dllexport) void* blse_test_hook_target = nullptr;
extern "C" __declspec(dllexport) int blse_test_hook_accept = 0;
typedef int (__cdecl* HookedFn)(int);
// int f(int x) { return x + 1; }: push ebp; mov ebp,esp; mov eax,[ebp+8]; add eax,1; pop ebp; ret
static const unsigned char add_one_code[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x83, 0xC0, 0x01, 0x5D, 0xC3};
static unsigned char* code_page() {
    return static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
}
static int __cdecl blse_doubles(int) { return 0; }
static void test_hooks_and_gameplay() {
    SECTION("hooks for plugins, patch registry, gameplay payloads");
    // The registry: overlaps between owners are refused, the same patch again is accepted.
    {
        PatchRegistry r;
        Patch a; a.address = 0x1000; a.size = 5; a.owner = 7; a.label = "seven";
        Patch b = a; b.address = 0x1004; b.owner = 8; b.label = "eight";
        std::string why;
        CHECK(r.claim(a) && r.claim(a) && r.size() == 1);
        CHECK(!r.claim(b, &why) && why == "seven");
        b.address = 0x1005;
        CHECK(r.claim(b) && r.size() == 2 && r.overlapping(0x1006, 1)->owner == 8 && !r.overlapping(0x0ff0, 0x10));
        CHECK(r.owned_by(7).size() == 1 && r.release(0x1000, 7) && !r.release(0x1000, 7) && r.size() == 1);
    }
    unsigned char* page = code_page();
    CHECK(page != nullptr);
    if (!page) return;
    unsigned char* f = page;          // hooked by the plugin at load
    unsigned char* g = page + 0x100;  // g(x) = f2(x) through a call instruction
    unsigned char* f2 = page + 0x200; // called by g
    unsigned char* f3 = page + 0x300; // hooked by BLSE: the plugin must be refused
    unsigned char* f4 = page + 0x400; // for wrong expected bytes
    for (unsigned char* p : {f, f2, f3, f4}) std::memcpy(p, add_one_code, sizeof(add_one_code));
    // push dword [esp+4]; call f2; add esp,4; ret
    const unsigned char call_g[] = {0xFF, 0x74, 0x24, 0x04, 0xE8, 0, 0, 0, 0, 0x83, 0xC4, 0x04, 0xC3};
    std::memcpy(g, call_g, sizeof(call_g));
    const std::int32_t rel = static_cast<std::int32_t>(f2 - (g + 9));
    std::memcpy(g + 5, &rel, 4);
    void* table[1] = {f2};
    blse_test_hook_target = f;
    MessageBus bus;
    PluginManager pm(bus, count_log, {"b0.5.28", nullptr});
    // Declines to load: its hook on f is undone.
    blse_test_hook_accept = 0;
    CHECK(pm.load(dir_of_exe() + L"hook_plugin.dll") == LoadResult::rejected);
    CHECK(reinterpret_cast<HookedFn>(f)(2) == 3 && std::memcmp(f, add_one_code, sizeof(add_one_code)) == 0);
    CHECK(!patch_registry().overlapping(reinterpret_cast<std::uintptr_t>(f), 1));
    // Loads: f(2) = 3 * 10.
    blse_test_hook_accept = 1;
    CHECK(pm.load(dir_of_exe() + L"hook_plugin.dll") == LoadResult::loaded);
    CHECK(reinterpret_cast<HookedFn>(f)(2) == 30);
    HMODULE dll = GetModuleHandleW(L"hook_plugin.dll");
    CHECK(dll != nullptr);
    if (!dll) return;
    typedef int (__cdecl* OneFn)(void*);
    typedef int (__cdecl* SlotFn)(void**);
    typedef int (__cdecl* FindFn)(const char*, const char*, void**);
    auto hook_function = reinterpret_cast<OneFn>(GetProcAddress(dll, "hook_plugin_function"));
    auto wrong_bytes = reinterpret_cast<OneFn>(GetProcAddress(dll, "hook_plugin_wrong_bytes"));
    auto hook_call = reinterpret_cast<OneFn>(GetProcAddress(dll, "hook_plugin_call"));
    auto hook_pointer = reinterpret_cast<SlotFn>(GetProcAddress(dll, "hook_plugin_pointer"));
    auto unhook = reinterpret_cast<OneFn>(GetProcAddress(dll, "hook_plugin_unhook"));
    auto find = reinterpret_cast<FindFn>(GetProcAddress(dll, "hook_plugin_find"));
    CHECK(hook_function && wrong_bytes && hook_call && hook_pointer && unhook && find);
    if (!hook_function || !wrong_bytes || !hook_call || !hook_pointer || !unhook || !find) return;
    // A function BLSE already hooked: refused, and BLSE's hook keeps working.
    InlineHook blse_hook;
    CHECK(blse_hook.install(f3, add_one_code, 6, reinterpret_cast<void*>(&blse_doubles)) == HookResult::installed);
    CHECK(hook_function(f3) == BLSE_HOOK_CONFLICT && reinterpret_cast<HookedFn>(f3)(5) == 0);
    // And the other way round: BLSE refuses to hook over the plugin's hook.
    InlineHook late;
    CHECK(late.install(f, add_one_code, 6, reinterpret_cast<void*>(&blse_doubles)) == HookResult::conflict && late.conflict() == "hook_plugin");
    CHECK(wrong_bytes(f4) == BLSE_HOOK_BYTES_DIFFER && reinterpret_cast<HookedFn>(f4)(1) == 2);
    CHECK(hook_function(f4) == BLSE_HOOK_OK && reinterpret_cast<HookedFn>(f4)(1) == 4);
    // prerelease-a: f4's code comes back unpatched (its DLL loaded again at the same address after an
    // engine restart): hooking it again installs the hook anew instead of answering with the stale one.
    std::memcpy(f4, add_one_code, sizeof(add_one_code));
    CHECK(reinterpret_cast<HookedFn>(f4)(1) == 2 && hook_function(f4) == BLSE_HOOK_OK && reinterpret_cast<HookedFn>(f4)(1) == 4);
    // A call site: g(1) = f2(1) + 100; not a call: refused.
    CHECK(reinterpret_cast<HookedFn>(g)(1) == 2);
    CHECK(hook_call(g + 4) == BLSE_HOOK_OK && reinterpret_cast<HookedFn>(g)(1) == 102);
    CHECK(hook_call(g) == BLSE_HOOK_BYTES_DIFFER);
    // Its own patch again: the original is still f2, not its own detour (which would recurse forever).
    CHECK(hook_call(g + 4) == BLSE_HOOK_OK && reinterpret_cast<HookedFn>(g)(1) == 102);
    // A pointer slot, hooked twice the same way.
    CHECK(hook_pointer(&table[0]) == BLSE_HOOK_OK && table[0] != f2 && reinterpret_cast<HookedFn>(table[0])(1) == 1);
    CHECK(hook_pointer(&table[0]) == BLSE_HOOK_OK && reinterpret_cast<HookedFn>(table[0])(1) == 1);
    // Unhooking restores each kind.
    CHECK(unhook(f4) == 1 && reinterpret_cast<HookedFn>(f4)(1) == 2 && unhook(f4) == 0);
    CHECK(unhook(g + 4) == 1 && reinterpret_cast<HookedFn>(g)(1) == 2);
    CHECK(unhook(&table[0]) == 1 && table[0] == f2);
    // prerelease-a: a pointer hook another hook was put over (BLSE chains its game-event slots) is not
    // written back: that would remove the hook on top too. Only its record goes.
    CHECK(hook_pointer(&table[0]) == BLSE_HOOK_OK);
    table[0] = f4;
    CHECK(hook_pointer(&table[0]) == BLSE_HOOK_CONFLICT && table[0] == f4);
    CHECK(unhook(&table[0]) == 0 && table[0] == f4 && !patch_registry().overlapping(reinterpret_cast<std::uintptr_t>(&table[0]), sizeof(void*)));
    table[0] = f2;
    // An external call patch must also survive a repeat registration.
    CHECK(hook_call(g + 4) == BLSE_HOOK_OK);
    const std::int32_t external_rel = static_cast<std::int32_t>(f4 - (g + 9));
    std::memcpy(g + 5, &external_rel, 4);
    CHECK(hook_call(g + 4) == BLSE_HOOK_CONFLICT);
    CHECK(std::memcmp(g + 5, &external_rel, 4) == 0);
    CHECK(unhook(g + 4) == 0);
    // A restored call site can be hooked again after an engine restart.
    std::memcpy(g + 5, &rel, 4);
    CHECK(hook_call(g + 4) == BLSE_HOOK_OK && reinterpret_cast<HookedFn>(g)(1) == 102);
    CHECK(unhook(g + 4) == 1);
    CHECK(unhook(f3) == 0); // BLSE's, not the plugin's
    // Patterns: unique, missing, malformed.
    void* at = nullptr;
    CHECK(find("hook_plugin.dll", "0F 0B 13 37 ?? DE 42 99", &at) == 1 && at == reinterpret_cast<void*>(GetProcAddress(dll, "hook_plugin_marker")));
    CHECK(find("hook_plugin.dll", "0F 0B 13 37 C0 DE 42 98", &at) == 0 && at == nullptr);
    CHECK(find("hook_plugin.dll", "0F 0B 1", &at) == BLSE_HOOK_INVALID && find("hook_plugin.dll", "?? ??", &at) == BLSE_HOOK_INVALID);
    CHECK(find("no_such_module.dll", "0F 0B", &at) == BLSE_HOOK_INVALID);
    CHECK(find("hook_plugin.dll", "C3", &at) == 2 && at == nullptr); // many returns: not unique
    // Gameplay payload helpers.
    GameVariant v = {};
    int type = 4, i = -7;
    std::memcpy(v.bytes, &i, 4); std::memcpy(v.bytes + 16, &type, 4);
    CHECK(variant_text(v) == "-7");
    const char* text = "Tutorial";
    type = 2; std::memcpy(v.bytes, &text, sizeof(text)); std::memcpy(v.bytes + 16, &type, 4);
    CHECK(variant_text(v) == "Tutorial");
    const float vec[3] = {1.5f, -2.0f, 0.0f};
    type = 3; std::memcpy(v.bytes, vec, 12); std::memcpy(v.bytes + 16, &type, 4);
    CHECK(variant_text(v) == "1.5 -2 0");
    type = 0; std::memcpy(v.bytes + 16, &type, 4);
    CHECK(variant_text(v).empty());
    const char* bad = reinterpret_cast<const char*>(0x10);
    type = 2; std::memcpy(v.bytes, &bad, sizeof(bad)); std::memcpy(v.bytes + 16, &type, 4);
    CHECK(variant_text(v).empty()); // unreadable string: contained
}
// ---------------------------------------------------------------- Drawing for plugins (b0.5.49, C31)
struct GrowingDraws { int calls = 0; };
static void growing_draw(void* user, const DrawFrame&) {
    auto& s = *static_cast<GrowingDraws*>(user);
    ++s.calls;
    // Bounded in the test so the old implementation fails instead of hanging the suite.
    if (s.calls < 4) add_draw_callback(9876, draw_before_overlay, growing_draw, user);
}
static void growing_device(void* user, int, void*) {
    auto& s = *static_cast<GrowingDraws*>(user);
    ++s.calls;
    if (s.calls < 4) add_device_callback(9876, growing_device, user);
}
// Another mod's hook in the device's method table, as Weapon Wheel and other overlays put it there.
typedef HRESULT(WINAPI* PresentFn)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
static PresentFn mod_present_original = nullptr;
static int mod_present_calls = 0;
static HRESULT WINAPI mod_present(IDirect3DDevice9* d, const RECT* a, const RECT* b, HWND w, const RGNDATA* r) {
    ++mod_present_calls;
    return mod_present_original(d, a, b, w, r);
}
// BLSE's reused state blocks on a real Direct3D 9 device (skipped without one): every vertex stream comes back
// with its offset, which IDirect3DStateBlock9::Capture does not update, and a Reset works once BLSE let go.
void test_d3d9_state_blocks() {
    std::printf("[Direct3D 9 state blocks on a real device]\n");
    HMODULE dll = LoadLibraryW(L"d3d9.dll");
    auto create = dll ? reinterpret_cast<IDirect3D9*(WINAPI*)(UINT)>(GetProcAddress(dll, "Direct3DCreate9")) : nullptr;
    IDirect3D9* d3d = create ? create(D3D_SDK_VERSION) : nullptr;
    HWND window = CreateWindowW(L"STATIC", L"blse", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = pp.BackBufferHeight = 64;
    pp.hDeviceWindow = window;
    IDirect3DDevice9* d = nullptr;
    if (!d3d || !window ||
        FAILED(d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                 D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_PUREDEVICE | D3DCREATE_FPU_PRESERVE, &pp, &d))) {
        std::printf("  skipped: no Direct3D 9 device here\n");
        if (d3d) d3d->Release();
        if (window) DestroyWindow(window);
        return;
    }
    IDirect3DVertexBuffer9* game = nullptr;
    CHECK(SUCCEEDED(d->CreateVertexBuffer(4096, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &game, nullptr)));
    auto stream_is = [&](UINT stream, UINT want_offset, UINT want_stride) {
        IDirect3DVertexBuffer9* vb = nullptr;
        UINT offset = 0, stride = 0;
        const bool ok = SUCCEEDED(d->GetStreamSource(stream, &vb, &offset, &stride)) && vb == game && offset == want_offset && stride == want_stride;
        if (vb) vb->Release();
        return ok;
    };
    HudElement box;
    box.owner = 1;
    box.id = "b";
    box.kind = HudKind::box;
    box.w = box.h = 0.5f;
    void** const methods = *reinterpret_cast<void***>(d);
    for (int round = 0; round < 2; ++round) { // the second one after a Reset, with new blocks
        // BeginStateBlock writes the method table anew: BLSE's first HUD frame removed other mods' hooks (0.8 to 0.8.3).
        constexpr int kPresent = 17;
        if (methods[kPresent] != reinterpret_cast<void*>(&mod_present)) {
            mod_present_original = reinterpret_cast<PresentFn>(methods[kPresent]);
            DWORD old = 0;
            CHECK(VirtualProtect(methods + kPresent, sizeof(void*), PAGE_EXECUTE_READWRITE, &old));
            methods[kPresent] = reinterpret_cast<void*>(&mod_present);
        }
        std::vector<void*> table_before(methods, methods + 119);
        for (const UINT offset : {48u, 0u, 96u, 16u}) {
            CHECK(SUCCEEDED(d->BeginScene()));
            d->SetStreamSource(0, game, offset, 24);
            d->SetStreamSource(1, game, offset + 32, 16);
            HudD3D9Pass pass;
            CHECK(hud_d3d9_begin(d, 64, 64, pass));
            CHECK(pass.saved.reused);
            CHECK(hud_d3d9_draw_element(pass, box, 100));
            hud_d3d9_end(pass);
            CHECK(stream_is(0, offset, 24) && stream_is(1, offset + 32, 16));
            D3D9SavedState saved; // as around a plugin's draw callback
            CHECK(d3d9_save_state(d, saved) && saved.reused);
            d->SetStreamSource(0, game, 200, 40);
            d->SetStreamSource(1, nullptr, 0, 0);
            D3D9SavedState nested; // one inside the other: a block of its own
            CHECK(d3d9_save_state(d, nested) && !nested.reused);
            d->SetStreamSource(0, nullptr, 0, 0);
            d3d9_restore_state(d, nested);
            CHECK(stream_is(0, 200, 40));
            d3d9_restore_state(d, saved);
            CHECK(stream_is(0, offset, 24) && stream_is(1, offset + 32, 16));
            CHECK(SUCCEEDED(d->EndScene()));
        }
        CHECK(std::equal(table_before.begin(), table_before.end(), methods));
        mod_present_calls = 0;
        d->Present(nullptr, nullptr, nullptr, nullptr);
        CHECK(mod_present_calls == 1);
        simulate_device_release_for_tests();
        CHECK(d->Reset(&pp) == D3D_OK); // fails while BLSE still holds a state block or its vertex buffer
        simulate_device_restore_for_tests();
    }
    simulate_device_release_for_tests();
    simulate_device_restore_for_tests();
    game->Release();
    CHECK(d->Release() == 0); // nothing of BLSE's keeps the device alive
    d3d->Release();
    DestroyWindow(window);
}

static void test_draw_callbacks() {
    SECTION("draw and device callbacks (C31)");
    // audit2: the frame plugins get is ABI too (32-bit layout; struct_size lets it grow at the end).
    CHECK(offsetof(BLSE_DrawFrame, when) == 4 && offsetof(BLSE_DrawFrame, width) == 8 && offsetof(BLSE_DrawFrame, height) == 12 &&
          offsetof(BLSE_DrawFrame, flags) == 16 && offsetof(BLSE_DrawFrame, overlay_alpha) == 20 && offsetof(BLSE_DrawFrame, device) == 24 &&
          offsetof(BLSE_DrawFrame, frame) == 28 && sizeof(BLSE_DrawFrame) == 32);
    CHECK(BLSE_DRAW_LEVEL == draw_level && BLSE_DRAW_HUD == draw_hud && BLSE_DRAW_MENU == draw_menu && BLSE_DRAW_CONSOLE == draw_console &&
          BLSE_DRAW_LOADING == draw_loading && BLSE_DRAW_BEFORE_OVERLAY == draw_before_overlay && BLSE_DRAW_AFTER_OVERLAY == draw_after_overlay &&
          BLSE_DEVICE_LOST == device_lost && BLSE_DEVICE_RESET == device_reset);
    const std::wstring d = dir_of_exe();
    MessageBus bus;
    const std::size_t draws_before = draw_callback_count(), devices_before = device_callback_count();
    GrowingDraws growing, devices;
    CHECK(add_draw_callback(9876, draw_before_overlay, growing_draw, &growing));
    DrawFrame growing_frame;
    run_draw_callbacks(growing_frame);
    CHECK(growing.calls == 1);
    run_draw_callbacks(growing_frame);
    CHECK(growing.calls == 3); // both existing callbacks run; their additions wait
    CHECK(add_device_callback(9876, growing_device, &devices));
    simulate_device_release_for_tests();
    CHECK(devices.calls == 1);
    simulate_device_restore_for_tests();
    CHECK(devices.calls == 3);
    draw_remove_owner(9876);
    CHECK(draw_callback_count() == draws_before && device_callback_count() == devices_before);
    // audit2: the plugin also sets a button sound (C33) and model animations (C32).
    const std::size_t sounds_before = button_sounds().size(), anims_before = model_anim_registrations().size();
    const std::size_t items_before = item_class_registrations().size(); // audit3: and a new item class
    {
        PluginManager pm(bus, count_log, {"b0.5.49", nullptr});
        // A plugin that adds callbacks and declines: they go with it.
        CHECK(pm.load(d + L"draw_reject_plugin.dll") == LoadResult::rejected);
        CHECK(draw_callback_count() == draws_before && device_callback_count() == devices_before);
        CHECK(button_sounds().size() == sounds_before && model_anim_registrations().size() == anims_before &&
              item_class_registrations().size() == items_before);
        CHECK(pm.load(d + L"draw_plugin.dll") == LoadResult::loaded);
        CHECK(draw_callback_count() == draws_before + 2 && device_callback_count() == devices_before + 1);
        HMODULE dll = GetModuleHandleW(L"draw_plugin.dll");
        typedef void (__cdecl* CountsFn)(int*, int*, int*, int*);
        typedef int (__cdecl* ChecksFn)();
        typedef void (__cdecl* ModeFn)(int);
        typedef void (__cdecl* LastFn)(BLSE_DrawFrame*);
        auto counts = reinterpret_cast<CountsFn>(GetProcAddress(dll, "draw_plugin_counts"));
        auto load_checks = reinterpret_cast<ChecksFn>(GetProcAddress(dll, "draw_plugin_load_checks"));
        auto set_mode = reinterpret_cast<ModeFn>(GetProcAddress(dll, "draw_plugin_set_mode"));
        auto last = reinterpret_cast<LastFn>(GetProcAddress(dll, "draw_plugin_last"));
        CHECK(counts && load_checks && set_mode && last);
        if (counts && load_checks && set_mode && last) {
            // Added once per `when`; duplicates, a bad `when` and a NULL callback refused; no device here.
            CHECK(load_checks() == 1023);
            CHECK(button_sounds().size() == sounds_before + 1 && model_anim_registrations().size() == anims_before + 1 &&
                  item_class_registrations().size() == items_before + 1);
            CHECK(draw_callbacks_active() && d3d9_device() == nullptr && *d3d9_unavailable_reason() != '\0');
            int before = 0, after = 0, lost = 0, reset = 0;
            DrawFrame f;
            f.width = 800; f.height = 600; f.flags = draw_level | draw_hud; f.overlay_alpha = 255;
            f.when = draw_before_overlay; run_draw_callbacks(f);
            f.when = draw_after_overlay; run_draw_callbacks(f);
            counts(&before, &after, &lost, &reset);
            CHECK(before == 1 && after == 1 && lost == 0 && reset == 0); // after: the same frame number
            BLSE_DrawFrame seen = {};
            last(&seen);
            CHECK(seen.struct_size == sizeof(BLSE_DrawFrame) && seen.when == BLSE_DRAW_BEFORE_OVERLAY && seen.width == 800 &&
                  seen.height == 600 && seen.flags == (BLSE_DRAW_LEVEL | BLSE_DRAW_HUD) && seen.overlay_alpha == 255 &&
                  seen.device == nullptr && seen.frame != 0);
            // Device loss and reset are passed on once each.
            simulate_device_release_for_tests();
            simulate_device_release_for_tests();
            CHECK(d3d9_device_lost() && d3d9_device() == nullptr);
            simulate_device_restore_for_tests();
            simulate_device_restore_for_tests();
            counts(&before, &after, &lost, &reset);
            CHECK(!d3d9_device_lost() && lost == 1 && reset == 1);
            {
                // A device whose vtable is in heap memory (as Windows' own d3d9.dll makes it) passes when
                // its methods are code; methods pointing at data, or a null device, do not.
                std::vector<void*> vt(119, reinterpret_cast<void*>(&GetTickCount));
                void* fake_device = vt.data();
                void* object = &fake_device;
                CHECK(device_plausible_for_tests(object));
                vt[60] = &vt[0];
                CHECK(!device_plausible_for_tests(object));
                void* null_vtable = nullptr;
                CHECK(!device_plausible_for_tests(&null_vtable));
            }
            // audit2: an engine restart checks the device watch again; the callbacks stay.
            draw_callbacks_engine_restart();
            CHECK(!d3d9_device_lost() && draw_callback_count() == draws_before + 2 && device_callback_count() == devices_before + 1 &&
                  std::strcmp(d3d9_unavailable_reason(), "MaterialSystem.dll is not loaded") == 0);
            // The before callback removes the after one: it is skipped in the same frame.
            set_mode(2);
            f.when = draw_before_overlay; run_draw_callbacks(f);
            f.when = draw_after_overlay; run_draw_callbacks(f);
            counts(&before, &after, &lost, &reset);
            CHECK(before == 2 && after == 1 && draw_callback_count() == draws_before + 1);
            // A crash in a draw callback disables the plugin; its callbacks are gone.
            set_mode(1);
            const std::size_t crashed = pm.crashed_count();
            f.when = draw_before_overlay; run_draw_callbacks(f);
            CHECK(pm.crashed_count() == crashed + 1 && draw_callback_count() == draws_before && device_callback_count() == devices_before);
            CHECK(button_sounds().size() == sounds_before && model_anim_registrations().size() == anims_before);
            // audit3: its item class stays (a save may hold its items; no plugin code runs for it).
            CHECK(item_class_registrations().size() == items_before + 1 && item_class_template("item_w_draw_test_blade") == "item_w_katana");
            set_mode(0);
            run_draw_callbacks(f);
            simulate_device_release_for_tests();
            simulate_device_restore_for_tests();
            counts(&before, &after, &lost, &reset);
            CHECK(before == 3 && lost == 1 && reset == 1);
        }
    }
    CHECK(draw_callback_count() == draws_before && device_callback_count() == devices_before &&
          item_class_registrations().size() == items_before); // the manager's end drops a disabled plugin's classes
    // audit2: a manager destroyed with the plugin still enabled drops all three as well.
    {
        PluginManager pm(bus, count_log, {"b0.5.49", nullptr});
        CHECK(pm.load(d + L"draw_plugin.dll") == LoadResult::loaded);
        CHECK(draw_callback_count() == draws_before + 2 && button_sounds().size() == sounds_before + 1 &&
              model_anim_registrations().size() == anims_before + 1);
    }
    CHECK(draw_callback_count() == draws_before && device_callback_count() == devices_before);
    CHECK(button_sounds().size() == sounds_before && model_anim_registrations().size() == anims_before &&
          item_class_registrations().size() == items_before);
}
// ---------------------------------------------------------------- Main-thread tasks, targets (b0.5.27)
static std::vector<std::string> task_events;
static void BLSE_CALL task_listener(const char*, const void* payload, size_t size, void*) {
    task_events.push_back(std::string(static_cast<const char*>(payload), size));
}
static void test_tasks_and_targets() {
    SECTION("main-thread tasks and player targets");
    MessageBus bus;
    task_events.clear();
    bus.subscribe(internal_owner, "task.ran", task_listener, nullptr);
    {
        PluginManager pm(bus, count_log, {"b0.5.27", nullptr});
        CHECK(pm.load(dir_of_exe() + L"task_plugin.dll") == LoadResult::loaded);
        typedef int (__cdecl* DoneFn)();
        auto done = reinterpret_cast<DoneFn>(GetProcAddress(GetModuleHandleW(L"task_plugin.dll"), "task_plugin_done"));
        CHECK(done != nullptr);
        if (done) {
            // Wait for the worker's three tasks without running them.
            for (int i = 0; i < 100 && pm.queued_tasks() < 3; ++i) Sleep(10);
            CHECK(pm.queued_tasks() == 3 && task_events.empty()); // nothing runs on the worker thread
            pm.run_tasks();
            CHECK(task_events.size() == 3 && task_events[0] == "1 main" && task_events[1] == "2 main" && task_events[2] == "3 main");
            CHECK(pm.crashed_count() == 1 && pm.queued_tasks() == 0); // the third task crashed: the plugin is disabled
            CHECK(done() == 0);                                       // and add_task refuses now
            int worker_result = -1;
            std::thread after_crash([&] { worker_result = done(); });
            after_crash.join();
            CHECK(worker_result == 0 && pm.queued_tasks() == 0);
            pm.run_tasks();
            CHECK(task_events.size() == 3);
        }
        // A plugin that queues a task while loading and then declines: the task is dropped with it
        // (it would call into the unloaded DLL).
        const std::size_t clan_rules_before = chargen_rule_count(), clan_filters_before = chargen_filter_count();
        CHECK(pm.load(dir_of_exe() + L"task_reject_plugin.dll") == LoadResult::rejected);
        CHECK(pm.queued_tasks() == 0);
        // Audit b0.5.49 (appearance): its clan rule and filter went with it (the filter's record was freed).
        CHECK(chargen_rule_count() == clan_rules_before && chargen_filter_count() == clan_filters_before);
        CHECK(button_sounds().empty()); // C33: its button sound went too
        pm.run_tasks();
        CHECK(task_events.size() == 3);
    }
    // Without the game, there are no targets.
    TargetInfo t;
    CHECK(!player_target(TargetKind::look, t) && !player_target(TargetKind::in_use, t));
    t.classname = "npc_VHuman"; t.name = "guard"; t.handle = 12345;
    CHECK(target_payload(t) == std::string("npc_VHuman\0guard\0" "12345", 22));
    fake::reset();
    py::Api api = fake::api();
    MessageBus bus2;
    {
        PythonModule mod(api, bus2, {"b0.5.27", nullptr}, capture);
        CHECK(mod.install());
        for (const char* f : {"look_target", "using_object", "discipline_target"}) {
            Object* r = fake::call(f, {});
            CHECK(r == &fake::none_obj);
            py::decref(r);
        }
    }
    fake::reset();
}

// ---------------------------------------------------------------- Text entry, alignment, sizes (b0.5.25)
static void test_hud_text_entry() {
    SECTION("HUD text entry, alignment and sizes");
    HudAlign a;
    CHECK(parse_align("left", a) && a == HudAlign::left && parse_align("CENTER", a) && a == HudAlign::center && parse_align("right", a) && a == HudAlign::right);
    CHECK(!parse_align("middle", a) && !parse_align(nullptr, a));
    CHECK(narrow(L"été") == "\xC3\xA9t\xC3\xA9" && narrow(L"").empty());
    HudOverlay hud;
    CHECK(hud.set_input(1, "name", 0.3f, 0.4f, 0.3f, 0.05f, "Ab", 20, 5, 0x000000B0u, 0xA0A0A0FFu, 0xFFFFFFFFu) == HudSet::ok);
    const HudElement* e = hud.find(1, "name");
    CHECK(e && e->kind == HudKind::input && e->text == L"Ab" && e->max_chars == 5);
    CHECK(hud.set_input(1, "name", 0.3f, 0.4f, 0.3f, 0.05f, nullptr, 20, 5, 0, 0, 0xFFFFFFFFu) == HudSet::ok && hud.find(1, "name")->text == L"Ab"); // null keeps
    CHECK(hud.set_input(1, "long", 0.1f, 0.1f, 0.1f, 0.1f, "abcdefgh", 20, 3, 0, 0, 0) == HudSet::ok && hud.find(1, "long")->text == L"abc"); // cut
    CHECK(hud.set_input(1, "bad", 0, 0, 0.1f, 0.1f, "", 20, 0, 0, 0, 0) == HudSet::invalid && hud.set_input(1, "bad", 0, 0, 0.1f, 0.1f, "", 20, 1024, 0, 0, 0) == HudSet::invalid);
    CHECK(hud.set_input(1, "bad", 0, 0, 0.1f, 0.1f, "", 7, 10, 0, 0, 0) == HudSet::invalid && hud.set_input(1, "bad", 0, 0, 0, 0.1f, "", 20, 10, 0, 0, 0) == HudSet::invalid);
    // Focus and editing.
    CHECK(!hud.focused() && !hud.type(L"x") && !hud.backspace());
    CHECK(!hud.focus(1, "nope") && !hud.focus(2, "name"));
    CHECK(hud.focus(1, "name") && hud.focused() == hud.find(1, "name"));
    CHECK(hud.type(L"c\x01" L"d") && hud.focused()->text == L"Abcd"); // control characters are dropped
    CHECK(hud.type(L"efg") && hud.focused()->text == L"Abcde");          // max 5
    CHECK(!hud.type(L"z"));
    CHECK(hud.backspace() && hud.focused()->text == L"Abcd");
    CHECK(hud.set_input(1, "name", 0.3f, 0.4f, 0.3f, 0.05f, "", 20, 5, 0, 0, 0) == HudSet::ok && hud.type(L"\U0001F600") && hud.focused()->text.size() == 2);
    CHECK(hud.backspace() && hud.focused()->text.empty()); // a surrogate pair goes at once
    hud.set(1, "name", "now text", 0, 0, 0xFFFFFFFFu, 20);
    CHECK(!hud.focused());                                 // not an input any more
    CHECK(hud.set_input(1, "name", 0.3f, 0.4f, 0.3f, 0.05f, "x", 20, 5, 0, 0, 0) == HudSet::ok && hud.focus(1, "name"));
    CHECK(hud.remove(1, "name") && !hud.focused());
    CHECK(hud.set_input(1, "name", 0.3f, 0.4f, 0.3f, 0.05f, "x", 20, 5, 0, 0, 0) == HudSet::ok && !hud.focused()); // a new one is not focused
    CHECK(hud.focus(1, "name"));
    hud.remove_owner(1);
    CHECK(!hud.focused());
    // Caret, selection and editing (b0.5.26).
    {
        HudOverlay ed;
        using M = HudOverlay::Move;
        CHECK(ed.set_input(1, "f", 0, 0, 0.5f, 0.1f, "hello world", 20, 30, 0, 0, 0) == HudSet::ok && ed.focus(1, "f"));
        HudElement* f = ed.focused();
        CHECK(f->caret == 11 && f->anchor == 11);                                  // new text: caret at the end
        CHECK(ed.move(M::word_left, false) && f->caret == 6);
        CHECK(ed.move(M::word_left, false) && f->caret == 0 && !ed.move(M::left, false));
        CHECK(ed.move(M::word_right, false) && f->caret == 6);
        CHECK(ed.type(L"big ") && f->text == L"hello big world" && f->caret == 10);  // inserted at the caret
        CHECK(ed.move(M::left, true) && ed.move(M::left, true) && ed.selection() == L"g ");
        CHECK(!ed.move(M::left, false) || f->caret == 8);                         // collapses to the selection's left edge
        CHECK(f->caret == 8 && f->anchor == 8 && ed.selection().empty());
        CHECK(ed.move(M::end, true) && ed.selection() == L"g world");
        CHECK(ed.type(L"!") && f->text == L"hello bi!" && f->caret == 9);           // typing replaces the selection
        ed.select_all();
        CHECK(ed.selection() == L"hello bi!" && ed.backspace() && f->text.empty() && f->caret == 0);
        CHECK(ed.type(L"abc") && ed.move(M::home, false) && ed.delete_forward() && f->text == L"bc" && f->caret == 0);
        CHECK(ed.move(M::end, false) && !ed.delete_forward());
        CHECK(ed.type(L"x\r\ny\tz") && f->text == L"bcx  y z");                    // pasted line breaks become spaces
        CHECK(ed.type(std::wstring(40, L'q')) && f->text.size() == 30);             // max 30 characters
        CHECK(ed.set_input(1, "f", 0, 0, 0.5f, 0.1f, "", 20, 4, 0, 0, 0) == HudSet::ok && ed.type(L"ab\U0001F600") && f->text.size() == 4);
        CHECK(ed.move(M::left, false) && f->caret == 2);                           // over the whole surrogate pair
        CHECK(ed.delete_forward() && f->text == L"ab");
        CHECK(ed.set_input(1, "f", 0, 0, 0.5f, 0.1f, "", 20, 3, 0, 0, 0) == HudSet::ok && ed.type(L"ab\U0001F600") && f->text == L"ab"); // no half pair
        f->caret = 99; f->anchor = 99;
        CHECK(ed.type(L"c") && f->text == L"abc");                                 // out-of-range caret is clamped
        ed.click_at(0.25f, 0.5f);
        CHECK(f->click_x == 0.25f && f->click_y == 0.5f && !f->click_extend);
        ed.click_at(0.3f, 0.5f, true); // a drag before the click was drawn: the click stays a plain click
        CHECK(f->click_x == 0.25f && !f->click_extend);
        f->click_x = f->click_y = -1.0f; // drawn
        ed.click_at(0.3f, 0.5f, true); // a drag
        CHECK(f->click_x == 0.3f && f->click_extend);
        // Several lines (b0.5.36): line breaks kept, Up/Down by the lines as drawn.
        CHECK(ed.set_multiline(1, "f", true) && !ed.set_multiline(1, "t", true) && !ed.set_multiline(1, "none", true));
        CHECK(ed.set_input(1, "f", 0, 0, 0.5f, 0.1f, "", 20, 200, 0, 0, 0) == HudSet::ok && f->multiline);
        CHECK(ed.type(L"ab\r\ncd\nef") && f->text == L"ab\ncd\nef" && f->caret == 8);
        f->prefix.clear();
        for (int i = 0; i <= static_cast<int>(f->text.size()); ++i) f->prefix.push_back(i * 10); // 10 pixels each
        f->lines = wrap_lines(f->text, f->prefix, 1000);
        CHECK(f->lines.size() == 3 && f->lines[1].first == 3 && f->lines[1].second == 5);
        CHECK(ed.move(M::up, false) && f->caret == 5);          // the end of "cd" (same distance from the left)
        CHECK(ed.move(M::up, false) && f->caret == 2 && ed.move(M::up, false) && f->caret == 0); // then the start
        CHECK(ed.move(M::down, true) && f->caret == 3 && ed.selection() == L"ab\n");
        CHECK(ed.move(M::end, false) && f->caret == 5 && ed.move(M::home, false) && f->caret == 3); // the line's ends
        CHECK(ed.set_multiline(1, "f", false) && f->text == L"ab cd ef"); // one line again
        // Wrapping: after the last space that fits, else where it does not fit; a final line break gives an empty line.
        {
            std::vector<int> px;
            const std::wstring w = L"one two three\n";
            for (int i = 0; i <= static_cast<int>(w.size()); ++i) px.push_back(i * 10);
            const auto lines = wrap_lines(w, px, 75); // 7 characters fit
            CHECK(lines.size() == 4 && lines[0] == std::make_pair(0, 4) && lines[1] == std::make_pair(4, 8));
            CHECK(lines[2] == std::make_pair(8, 13) && lines[3] == std::make_pair(14, 14));
            const auto last = wrap_lines(L"abcdefghij", std::vector<int>{0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100}, 35);
            CHECK(last.size() == 4 && last[0].second == 3 && last[3].first == 9 && last[3].second == 10);
            CHECK(line_of(last, 3) == 1 && line_of(last, 0) == 0 && line_of(last, 10) == 3);
            CHECK(wrap_lines(L"", std::vector<int>{0}, 50).size() == 1 && wrap_lines(L"a\n", std::vector<int>{0, 10, 10}, 50).size() == 2);
        }
        HudVAlign v;
        CHECK(parse_valign("middle", v) && v == HudVAlign::middle && parse_valign("BOTTOM", v) && v == HudVAlign::bottom && !parse_valign("up", v));
        CHECK(ed.set(1, "t", "Label", 0.5f, 0.5f, 0xFFFFFFFFu, 20) == HudSet::ok && ed.set_valign(1, "t", HudVAlign::bottom) && !ed.set_valign(1, "f", HudVAlign::top));
        ed.set_screen_size(1000, 500);
        HudElement& t = ed.elements_for_drawing()[1];
        t.text_wide = 100; t.text_tall = 50;
        CHECK(ed.top_of(t) == 0.4f && ed.set_clickable(1, "t", true));
        std::string hid;
        Owner ho = 0;
        CHECK(ed.hit_test(0.55f, 0.45f, hid, ho) && hid == "t" && !ed.hit_test(0.55f, 0.55f, hid, ho));
        CHECK(!control_active("+jump") && !control_active(nullptr));
    }
    // Inputs are hit without being marked clickable.
    std::string id;
    Owner owner = 0;
    CHECK(hud.set_input(3, "field", 0.3f, 0.4f, 0.3f, 0.05f, "", 20, 5, 0, 0, 0) == HudSet::ok && hud.hit_test(0.35f, 0.42f, id, owner) && id == "field");
    // Alignment and sizes.
    CHECK(hud.set(3, "title", "Centered", 0.5f, 0.1f, 0xFFFFFFFFu, 24) == HudSet::ok && hud.set_align(3, "title", HudAlign::center));
    CHECK(hud.set_align(3, "field", HudAlign::center) && !hud.set_align(3, "missing", HudAlign::left));
    float w = 0, h = 0;
    CHECK(!hud.size_of(3, "title", w, h));                 // not drawn yet
    CHECK(hud.size_of(3, "field", w, h) && w == 0.3f && h == 0.05f);
    hud.set_screen_size(1000, 500);
    HudElement& t = hud.elements_for_drawing()[1];
    t.text_wide = 200; t.text_tall = 25;
    CHECK(hud.size_of(3, "title", w, h) && w == 0.2f && h == 0.05f);
    CHECK(hud.left_of(t) == 0.4f);
    CHECK(hud.set_clickable(3, "title", true) && hud.hit_test(0.45f, 0.12f, id, owner) && id == "title" && !hud.hit_test(0.65f, 0.12f, id, owner));
    CHECK(hud.set_align(3, "title", HudAlign::right) && hud.left_of(t) == 0.3f && hud.hit_test(0.35f, 0.12f, id, owner) && id == "title");
    // Python
    fake::reset();
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.25", nullptr}, capture);
        CHECK(mod.install());
        HudOverlay ph;
        mod.set_hud(&ph);
        Object* r = fake::call("hud_input", {fake::str("q"), fake::real(0.1), fake::real(0.1), fake::real(0.3), fake::real(0.05)});
        CHECK(as_int(r) == 1 && ph.find(python_owner, "q") && ph.find(python_owner, "q")->max_chars == 64 && ph.find(python_owner, "q")->size == 20); py::decref(r);
        r = fake::call("hud_input", {fake::str("q"), fake::real(0.1), fake::real(0.1), fake::real(0.3), fake::real(0.05), fake::str("hi"), fake::integer(24), fake::integer(10)});
        CHECK(as_int(r) == 1 && ph.find(python_owner, "q")->text == L"hi"); py::decref(r);
        CHECK(!fake::call("hud_input", {fake::str("q"), fake::real(0.1), fake::real(0.1), fake::real(0.3), fake::real(0.05), fake::str(""), fake::integer(24), fake::integer(0)}) && fake::error == fake::p_value_error); fake::ErrClear();
        r = fake::call("hud_input_text", {fake::str("q")}); CHECK(r && fake::as(r)->s == "hi"); py::decref(r);
        CHECK(!fake::call("hud_input_text", {fake::str("none")}) && fake::error == fake::p_value_error); fake::ErrClear();
        r = fake::call("hud_focus", {fake::str("q")}); CHECK(as_int(r) == 1 && ph.focused()); py::decref(r);
        r = fake::call("hud_focus", {}); CHECK(as_int(r) == 1 && !ph.focused()); py::decref(r);
        ph.set_input(9, "other", 0, 0, 0.1f, 0.1f, "", 20, 5, 0, 0, 0);
        ph.focus(9, "other");
        r = fake::call("hud_focus", {fake::str("")}); CHECK(as_int(r) == 1 && ph.focused()); py::decref(r); // another mod's focus stays
        r = fake::call("hud_focus", {fake::str("missing")}); CHECK(as_int(r) == 0); py::decref(r);
        r = fake::call("hud_set", {fake::str("t"), fake::str("x"), fake::real(0.5), fake::real(0), fake::str("#FFFFFF"), fake::integer(24), fake::str("center")});
        CHECK(as_int(r) == 1 && ph.find(python_owner, "t")->align == HudAlign::center); py::decref(r);
        CHECK(!fake::call("hud_set", {fake::str("t"), fake::str("x"), fake::real(0.5), fake::real(0), fake::str("#FFFFFF"), fake::integer(24), fake::str("up")}) && fake::error == fake::p_value_error); fake::ErrClear();
        r = fake::call("hud_align", {fake::str("t"), fake::str("right")}); CHECK(as_int(r) == 1 && ph.find(python_owner, "t")->align == HudAlign::right); py::decref(r);
        r = fake::call("hud_align", {fake::str("q"), fake::str("right")}); CHECK(as_int(r) == 1 && ph.find(python_owner, "q")->align == HudAlign::right); py::decref(r);
        r = fake::call("hud_align", {fake::str("t"), fake::str("left"), fake::str("middle")});
        CHECK(as_int(r) == 1 && ph.find(python_owner, "t")->valign == HudVAlign::middle); py::decref(r);
        CHECK(!fake::call("hud_align", {fake::str("t"), fake::str("left"), fake::str("up")}) && fake::error == fake::p_value_error); fake::ErrClear();
        r = fake::call("hud_set", {fake::str("t"), fake::str("x"), fake::real(0.5), fake::real(0), fake::str("#FFFFFF"), fake::integer(24), fake::str("center"), fake::str("bottom")});
        CHECK(as_int(r) == 1 && ph.find(python_owner, "t")->valign == HudVAlign::bottom); py::decref(r);
        // Updating the text without alignment arguments keeps the alignment.
        r = fake::call("hud_set", {fake::str("t"), fake::str("y"), fake::real(0.5), fake::real(0)});
        CHECK(as_int(r) == 1 && ph.find(python_owner, "t")->align == HudAlign::center && ph.find(python_owner, "t")->valign == HudVAlign::bottom); py::decref(r);
        CHECK(!fake::call("is_control_down", {fake::str("+jump")}) && fake::error == fake::p_runtime_error); fake::ErrClear(); // no input hooks in tests
        r = fake::call("plugin_version", {fake::str("nothere")}); CHECK(r == &fake::none_obj); py::decref(r);
        r = fake::call("plugins", {}); CHECK(r && fake::as(r)->items.empty()); py::decref(r);
        r = fake::call("hud_size", {fake::str("q")});
        CHECK(r && fake::as(r)->items.size() == 2 && std::fabs(fake::as(fake::as(r)->items[0])->f - 0.3) < 1e-6); py::decref(r);
        r = fake::call("hud_size", {fake::str("t")}); CHECK(r == &fake::none_obj); py::decref(r); // not drawn yet
        mod.set_hud(nullptr);
    }
    fake::reset();
}

// ---------------------------------------------------------------- Input (b0.5.24)
static int test_key_events = 0;
static void __cdecl count_key_event(int, int) { ++test_key_events; }
static void test_input() {
    SECTION("Input");
    CHECK(key_from_name("a") == 'a' && key_from_name("A") == 'a' && key_from_name("5") == '5' && key_from_name("[") == '[');
    CHECK(key_from_name("F5") == 139 && key_from_name("f5") == 139 && key_from_name("MOUSE1") == key_mouse1 && key_from_name("mouse5") == key_mouse5);
    CHECK(key_from_name("SPACE") == 32 && key_from_name("ENTER") == 13 && key_from_name("KP_ENTER") == 169 && key_from_name("MWHEELUP") == key_wheel_up);
    CHECK(key_from_name("SEMICOLON") == ';' && key_from_name("PAUSE") == 255 && key_from_name("SHIFT") == 134);
    CHECK(key_from_name("") == -1 && key_from_name(nullptr) == -1 && key_from_name("F13") == -1 && key_from_name(" ") == -1 && key_from_name("\x7f") == -1);
    CHECK(!std::strcmp(key_name('a'), "a") && !std::strcmp(key_name(139), "F5") && !std::strcmp(key_name(241), "MOUSE1") && !std::strcmp(key_name(32), "SPACE"));
    CHECK(key_name('A') == nullptr && key_name(0) == nullptr && key_name(200) == nullptr && !std::strcmp(key_name(';'), "SEMICOLON"));
    // Every name maps back to its key.
    int named = 0;
    for (int k = 0; k < key_count; ++k) if (const char* n = key_name(k)) { ++named; CHECK(key_from_name(n) == k); }
    CHECK(named > 150);
    CHECK(is_mouse_key(key_mouse1) && is_mouse_key(key_wheel_down) && !is_mouse_key('a') && !is_mouse_key(246));
    KeyBlocks blocks;
    blocks.set(1, 'k', true);
    blocks.set(1, 'k', true); // once per owner
    blocks.set(2, 'k', true);
    CHECK(blocks.size() == 2 && blocks.blocked('k') && !blocks.blocked('j'));
    blocks.set(1, 'k', false);
    CHECK(blocks.blocked('k'));           // still blocked by owner 2
    blocks.remove_owner(2);
    CHECK(!blocks.blocked('k') && blocks.size() == 0);
    CursorRequests cursor;
    cursor.set(1, true); cursor.set(2, true); cursor.set(1, true);
    CHECK(cursor.active());
    cursor.set(1, false);
    CHECK(cursor.active());
    cursor.remove_owner(2);
    CHECK(!cursor.active());
    cursor.set(3, true); cursor.clear();
    CHECK(!cursor.active());
    // 0.7: the pointer is drawn while any owner in cursor mode did not hide it.
    cursor.set(1, true);
    CHECK(cursor.pointer_shown());
    cursor.set_pointer(1, false);
    CHECK(cursor.active() && !cursor.pointer_shown());
    cursor.set(2, true);
    CHECK(cursor.pointer_shown());            // owner 2 still wants it
    cursor.remove_owner(2);
    CHECK(!cursor.pointer_shown());
    cursor.set(1, false);
    CHECK(!cursor.active() && !cursor.pointer_shown());
    cursor.set(1, true);                      // owner 1's choice is kept while its cursor mode was off
    CHECK(!cursor.pointer_shown());
    cursor.set_pointer(1, true);
    CHECK(cursor.pointer_shown());
    cursor.clear();
    CHECK(!cursor.active() && !cursor.pointer_shown());
    // 0.7: skill attempt take-over rules.
    {
        const auto list = split_class_list(" prop_doorknob, prop_padlock ,,item_container_lock ");
        CHECK(list.size() == 3 && list[0] == "prop_doorknob" && list[1] == "prop_padlock" && list[2] == "item_container_lock");
        CHECK(split_class_list("").empty() && split_class_list(nullptr).empty() && split_class_list(" , ").empty());
        // audit 7: 'use' only when PlayerUse ended it with Use pressed (its per-frame CanAttempt check also ends
        // attempts: the lockpicks gone, the lock unlocked by a map input); skill_result's word always wins.
        CHECK(std::string(skill_end_reason(nullptr, true, true)) == "use");
        CHECK(std::string(skill_end_reason(nullptr, true, false)) == "game");
        CHECK(std::string(skill_end_reason(nullptr, false, true)) == "game");
        CHECK(std::string(skill_end_reason("cancel", true, true)) == "cancel");
        // The game's vtables hold jmp stubs (E9 rel32), not the functions: jump_target follows them.
        {
            unsigned char code[16] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x51, 0xA1, 0, 0};
            code[0] = 0xE9; // jmp +2 -> code[7]
            code[1] = 2; code[2] = 0; code[3] = 0; code[4] = 0;
            code[7] = 0xE9; // jmp +0 -> code[12]
            code[8] = 0; code[9] = 0; code[10] = 0; code[11] = 0;
            CHECK(jump_target(code) == code + 12);
            CHECK(jump_target(code + 12) == code + 12);
            CHECK(jump_target(nullptr) == nullptr);
        }
        // 0.7: game speed requests (the slowest applies; 1 withdraws).
        {
            TimeScales ts;
            CHECK(!ts.active() && ts.applied() == 1.0f);
            CHECK(ts.set(5, 0.3f) && ts.set(7, 0.01f) && ts.applied() == 0.01f && ts.of(5) == 0.3f);
            CHECK(ts.set(7, 1.0f) && ts.applied() == 0.3f && ts.of(7) == 1.0f); // withdrawn
            CHECK(ts.set(5, 2.0f) && ts.applied() == 2.0f);                  // one owner: its own value, faster too
            CHECK(!ts.set(5, 0.0f) && !ts.set(5, -1.0f) && !ts.set(5, 11.0f) && ts.applied() == 2.0f);
            CHECK(ts.set(5, 0.001f) && ts.applied() == 0.001f && ts.set(5, 10.0f));
            ts.remove_owner(5);
            CHECK(!ts.active() && ts.applied() == 1.0f);
            CHECK(format_time_scale(0.01f) == "0.01" && format_time_scale(0.3f) == "0.3" && format_time_scale(2.0f) == "2" &&
                  format_time_scale(0.001f) == "0.001");
        }
        // 0.7: hiding the game's HUD (hidden while any owner asks; asking twice counts once).
        {
            HudHides h;
            CHECK(!h.active() && !h.of(5));
            CHECK(h.set(5, true) && !h.set(5, true) && h.count() == 1 && h.active() && h.of(5));
            CHECK(h.set(7, true) && h.count() == 2);
            CHECK(h.set(5, false) && h.active() && !h.of(5) && h.of(7)); // 7 still asks: stays hidden
            CHECK(!h.set(5, false));                                      // nothing to withdraw
            h.remove_owner(7);
            CHECK(!h.active() && h.count() == 0);
            h.set(1, true); h.clear();
            CHECK(!h.active());
            CHECK(hidehud_while_hidden(0) == 4 && hidehud_while_hidden(1) == 5 && hidehud_while_hidden(4) == 4 &&
                  hidehud_while_hidden(-3) == 4);
        }
        // 0.8: part-only requests (HUD replacements) never ask for the full hide; the full hide wins.
        {
            HudHides h;
            CHECK(h.set_request(3, 0x202F) && !h.full() && h.parts() == 0x202F && h.active());
            CHECK(!h.set_request(3, 0x202F));                              // same request: no change
            CHECK(h.set_request(4, 0x1000) && h.parts() == 0x302F && !h.full());
            CHECK(h.set_request(3, 0x0001) && h.parts() == 0x1001);       // a newer request replaces the owner's
            CHECK(h.set(9, true) && h.full() && h.parts() == (hud_parts_full | 0x1001));
            CHECK(h.set(9, false) && !h.full() && h.parts() == 0x1001);
            CHECK(h.set_request(3, 0) && h.set_request(4, 0) && !h.active() && h.parts() == 0);
            CHECK(h.set_request(5, 0x7FFFFFFF) && h.parts() == hud_parts_known); // unknown bits dropped
            CHECK(h.set(6, true) && h.full());
            CHECK(hud_parts_full == 0x13FEFF && (hud_parts_full & BLSE_HUD_PART_DIALOG) == 0 &&
                  (hud_parts_full & BLSE_HUD_PART_SIGN) == 0 && (hud_parts_full & BLSE_HUD_PART_CREDITS) == 0);
            CHECK(game_hud_parts_request(0) == 0 && game_hud_parts_request(-5) == 0 && game_hud_parts_request(0x80000000LL) == 0 &&
                  game_hud_parts_request(0x800000) == 0x800000 && game_hud_parts_request(0x1000000) == 0x1000000 &&
                  game_hud_parts_request(0x2000000) == 0x2000000 && game_hud_parts_request(0x4000000) == 0x4000000 &&
                  game_hud_parts_request(0x8000000) == 0x8000000 && game_hud_parts_request(0x10000000) == 0x10000000 &&
                  game_hud_parts_request(0x20000000) == 0x20000000 && game_hud_parts_request(0x40000000) == 0x40000000 &&
                  game_hud_parts_request(0x202F) == 0x202F && game_hud_parts_request(0x80000001LL) == 0x1);
            // CProgBar restore guard: never re-enable/unhide an ended or textless progress bar.
            CHECK(game_hud_progress_can_restore(0x01u | 0x04u) && game_hud_progress_can_restore(0x01u | 0x20u) &&
                  game_hud_progress_can_restore(0x01u | 0x80u));
            CHECK(!game_hud_progress_can_restore(0x00u) && !game_hud_progress_can_restore(0x01u) &&
                  !game_hud_progress_can_restore(0x04u) && !game_hud_progress_can_restore(0x04u | 0x08u) &&
                  !game_hud_progress_can_restore(0x20u | 0x40u));
        }
        // 0.8: the weapon selection list is a part too (not a CHudManager one); only weapon lists hide.
        {
            CHECK(BLSE_HUD_PART_WEAPON_LIST == hud_part_weapon_list && (hud_parts_known & hud_part_weapon_list) &&
                  (hud_parts_full & hud_part_weapon_list) == 0);
            CHECK(game_hud_parts_request(0x400000) == 0x400000 && game_hud_parts_request(0x40202F) == 0x40202F);
            CHECK(!weapon_list_paint_skipped(false, 1) && weapon_list_paint_skipped(true, 1) && weapon_list_paint_skipped(true, 2) &&
                  weapon_list_paint_skipped(true, 6) && !weapon_list_paint_skipped(true, 0) && !weapon_list_paint_skipped(true, 7) &&
                  !weapon_list_paint_skipped(true, -1));
            char n[8];
            lower_stat_name("Blood_Healing", n, sizeof(n));
            CHECK(!std::strcmp(n, "blood_h"));
            lower_stat_name("Celerity", n, sizeof(n));
            CHECK(!std::strcmp(n, "celerit"));
            lower_stat_name(nullptr, n, sizeof(n));
            CHECK(n[0] == 0);
            BLSE_WeaponSelection ws = {};
            ws.struct_size = sizeof(ws);
            CHECK(!read_weapon_selection(ws) && ws.highlighted == -1 && ws.item_count == 0 && ws.struct_size == sizeof(ws) &&
                  ws.active[0] == 0); // no level
            BLSE_WeaponAmmo rounds = {sizeof(rounds), 5, 6, 7};
            CHECK(!read_weapon_ammo("item_w_thirtyeight", rounds) && rounds.clip == -1 && rounds.clip_size == -1 && rounds.reserve == -1 &&
                  rounds.struct_size == sizeof(rounds) && !read_weapon_ammo(nullptr, rounds) && !read_weapon_ammo("", rounds));
            int lv = 5;
            CHECK(!read_selected_discipline(n, sizeof(n), lv) && n[0] == 0 && lv == 0);
            // Available Disciplines list (slot1 / category 0) and camera_turn
            CHECK(!discipline_list_paint_skipped(false, false, 0) && !discipline_list_paint_skipped(true, false, 0) &&
                  discipline_list_paint_skipped(false, true, 0) && discipline_list_paint_skipped(true, true, 0) &&
                  discipline_list_paint_skipped(true, false, 1) && !discipline_list_paint_skipped(false, true, 1) &&
                  !discipline_list_paint_skipped(true, true, 7));
            BLSE_DisciplineList dl = {};
            dl.struct_size = sizeof(dl);
            CHECK(!read_discipline_list(dl) && dl.highlighted == -1 && dl.count == 0 && dl.struct_size == sizeof(dl));
            CHECK(!set_discipline_list_hidden(42, true) && !discipline_list_hidden());
            float ang[3] = {80.0f, 170.0f, 0.0f};
            apply_view_turn(ang, 25.0f, 20.0f);
            CHECK(ang[0] == 89.0f && std::fabs(ang[1] - (-165.0f)) < 0.01f && ang[2] == 0.0f);
            apply_view_turn(ang, -30.0f, -200.0f);
            CHECK(ang[0] == -89.0f && std::fabs(ang[1] - 165.0f) < 0.01f);
            CHECK(!camera_turn(1.0f, 0.0f)); // no level running
        }
        // 0.8: the dialogue box: reply kinds as the game picks its fonts, the skill dots, UTF-8 texts.
        {
            CHECK(hud_part_dialog == BLSE_HUD_PART_DIALOG && (hud_parts_known & hud_part_dialog));
            CHECK(hud_part_use_loot == BLSE_HUD_PART_USE_LOOT && (hud_parts_known & hud_part_use_loot) &&
                  (hud_parts_full & hud_part_use_loot) == 0);
            CHECK(hud_part_use_talk == BLSE_HUD_PART_USE_TALK && (hud_parts_known & hud_part_use_talk) &&
                  (hud_parts_full & hud_part_use_talk) == 0);
            CHECK(hud_part_use_grab == BLSE_HUD_PART_USE_GRAB && (hud_parts_known & hud_part_use_grab) &&
                  (hud_parts_full & hud_part_use_grab) == 0);
            CHECK(dialog_reply_kind(0, -1) == BLSE_DIALOG_REPLY_NORMAL && dialog_reply_kind(8, 7) == BLSE_DIALOG_REPLY_NORMAL &&
                  dialog_reply_kind(2, 7) == BLSE_DIALOG_REPLY_PERSUASION && dialog_reply_kind(2, 6) == BLSE_DIALOG_REPLY_INTIMIDATION &&
                  dialog_reply_kind(2 | 8, 8) == BLSE_DIALOG_REPLY_SEDUCTION && dialog_reply_kind(2, 3) == BLSE_DIALOG_REPLY_SKILL &&
                  dialog_reply_kind(1, 6) == BLSE_DIALOG_REPLY_DOMINATE && dialog_reply_kind(1, 5) == BLSE_DIALOG_REPLY_DEMENTATION &&
                  dialog_reply_kind(1, 10) == BLSE_DIALOG_REPLY_PRESENCE && dialog_reply_kind(1, 9) == BLSE_DIALOG_REPLY_SKILL &&
                  dialog_reply_kind(3, 7) == BLSE_DIALOG_REPLY_PERSUASION);
            int level = -1;
            CHECK(!std::strcmp(dialog_reply_text("\x7f\x7f\x7f  Let me in.", level), "Let me in.") && level == 3);
            CHECK(!std::strcmp(dialog_reply_text("Hello.", level), "Hello.") && level == 0);
            CHECK(!std::strcmp(dialog_reply_text("\x7f", level), "") && level == 1);
            CHECK(!std::strcmp(dialog_reply_text(nullptr, level), "") && level == 0);
            char u[8];
            dialog_text_utf8("abc", u, sizeof(u));
            CHECK(!std::strcmp(u, "abc"));
            dialog_text_utf8("abcdefghij", u, sizeof(u));
            CHECK(!std::strcmp(u, "abcdefg"));
            dialog_text_utf8(nullptr, u, sizeof(u));
            CHECK(u[0] == 0);
            if (GetACP() == 1252) {
                dialog_text_utf8("caf\xe9 \x85", u, sizeof(u)); // e acute (2 bytes) and an ellipsis (3) do not fit whole
                CHECK(!std::strcmp(u, "caf\xc3\xa9 "));
            }
            auto ds = std::make_unique<BLSE_DialogState>();
            std::memset(ds.get(), 0x55, sizeof(BLSE_DialogState));
            ds->struct_size = sizeof(BLSE_DialogState);
            CHECK(!read_dialog_state(*ds) && ds->struct_size == sizeof(BLSE_DialogState) && ds->active == 0 && ds->picked == -1 &&
                  ds->reply_count == 0 && ds->npc_text[0] == 0); // no level
            CHECK(!pick_dialog_reply(0) && !pick_dialog_reply(-1) && !pick_dialog_reply(4));
            CHECK(dialog_reply_exists(2, false, 3) && !dialog_reply_exists(3, false, 3) && !dialog_reply_exists(0, false, 0) &&
                  dialog_reply_exists(3, true, 3) && dialog_reply_exists(-2, false, 0));
            // Scrolled back, and then the next conversation, which starts with only the lines said now.
            CHECK(dialog_history_scrolled(2, 9, 2) && !dialog_history_scrolled(0, 9, 2) && !dialog_history_scrolled(2, 2, 2) &&
                  dialog_history_scrolled(2, 4, 2));
        }
        // 0.8: main menu / loading screen backdrops (cover-fit), loading progress without the engine.
        {
            float u0, v0, u1, v1;
            backdrop_cover_uv(1920, 1080, 1920, 1080, u0, v0, u1, v1);
            CHECK(u0 == 0.0f && v0 == 0.0f && u1 == 1.0f && v1 == 1.0f);
            backdrop_cover_uv(1920, 1080, 1440, 1080, u0, v0, u1, v1); // 4:3 screen: the sides go
            CHECK(std::fabs(u0 - 0.125f) < 1e-4f && std::fabs(u1 - 0.875f) < 1e-4f && v0 == 0.0f && v1 == 1.0f);
            backdrop_cover_uv(1920, 1080, 2560, 1080, u0, v0, u1, v1); // ultrawide: top and bottom go
            CHECK(u0 == 0.0f && u1 == 1.0f && std::fabs((v1 - v0) - (1920.0f / 1080.0f) / (2560.0f / 1080.0f)) < 1e-4f &&
                  std::fabs(v0 + v1 - 1.0f) < 1e-4f);
            backdrop_cover_uv(0, 0, 1920, 1080, u0, v0, u1, v1);
            CHECK(u0 == 0.0f && u1 == 1.0f);
            CHECK(backdrop_screen_index("game_menu") == 0 && backdrop_screen_index("loading") == 1 &&
                  backdrop_screen_index("inventory") == -1 && backdrop_screen_index(nullptr) == -1 &&
                  backdrop_screen_index("character") == 2 && backdrop_screen_index("character_creation") == 3);
            std::string why;
            CHECK(!set_menu_backdrop(91, "inventory", "materials/x.jpg", &why) && !why.empty());
            CHECK(set_menu_backdrop(91, "game_menu", "materials/x.jpg") && set_menu_backdrop(91, "game_menu", nullptr) &&
                  set_menu_backdrop(91, "loading", "materials/y.png"));
            menu_backdrop_remove_owner(91);
            CHECK(loading_progress() == -1); // no engine
        }
        // audit 7 #3: an engine start drops the requests and sets host_timescale back (an engine that is not
        // loaded again keeps it); a restore that could not be written is tried again at the next chance.
        {
            static FakeConVar timescale;
            static MessageBus ts_bus;
            timescale.parent = &timescale;
            timescale.name = "host_timescale";
            timescale.set_value("1");
            static bool timescale_bound = true;
            timescale_bound = true;
            set_cvar_finder([](const char* name) -> void* {
                return timescale_bound && !std::strcmp(name, "host_timescale") ? &timescale : nullptr;
            }, GetCurrentThreadId());
            init_time_scale(ts_bus, GetCurrentThreadId(), nullptr);
            CHECK(set_time_scale(9, 0.3f) && timescale.stored == "0.3" && time_scale_of(9) == 0.3f);
            init_time_scale(ts_bus, GetCurrentThreadId(), nullptr); // _restart from the main menu: no level end before
            CHECK(timescale.stored == "1" && time_scale_of(9) == 1.0f);
            CHECK(set_time_scale(9, 0.5f) && timescale.stored == "0.5");
            timescale_bound = false;                                 // the console variables not bound yet
            init_time_scale(ts_bus, GetCurrentThreadId(), nullptr);
            CHECK(timescale.stored == "0.5" && time_scale_of(9) == 1.0f);
            timescale_bound = true;
            init_time_scale(ts_bus, GetCurrentThreadId(), nullptr); // the next call writes it
            CHECK(timescale.stored == "1");
            CHECK(set_time_scale(9, 0.25f) && timescale.stored == "0.25");
            ts_bus.publish(BLSE_MSG_LEVEL_SHUTDOWN, nullptr, 0);
            CHECK(timescale.stored == "1" && time_scale_of(9) == 1.0f);
            set_cvar_finder(nullptr, 0);
        }
        SkillTakers takers;
        Owner who = 0;
        CHECK(!takers.active() && !takers.find("prop_doorknob", who));
        takers.set(5, {"prop_doorknob"});
        takers.set(6, {"*"});
        CHECK(takers.find("PROP_DOORKNOB", who) && who == 5); // the first taker, names case-insensitive
        CHECK(takers.find("prop_padlock", who) && who == 6);  // "*" takes the rest
        takers.set(5, {});                                    // an empty list stops
        CHECK(takers.find("prop_doorknob", who) && who == 6 && takers.classes_of(5).empty());
        takers.remove_owner(6);
        CHECK(!takers.active() && !takers.find("prop_doorknob", who));
        takers.set(7, {"prop_padlock"});
        takers.set(7, {"prop_doorknob"});                     // replaces, keeps its place
        CHECK(takers.classes_of(7).size() == 1 && takers.find("prop_doorknob", who) && who == 7 && !takers.find("prop_padlock", who));
        takers.clear();
        CHECK(!takers.active());
    }
    const std::string p = key_payload(139, "game");
    CHECK(p == std::string("F5\0game", 7) && key_payload(200, "menu") == std::string("KEY200\0menu", 11));
    // Unnamed keys are reported as KEY<n> and accepted back.
    CHECK(key_from_name("KEY200") == 200 && key_from_name("key5") == 5 && key_from_name("KEY0") == 0);
    CHECK(key_from_name("KEY256") == -1 && key_from_name("KEY") == -1 && key_from_name("KEYx") == -1 && key_from_name("KEY99999999999") == -1);
    const std::string c = click_payload("ok_button", key_mouse1, 0.25f, 0.5f, "python");
    CHECK(c == std::string("ok_button\0MOUSE1\0" "0.2500\0" "0.5000\0python", 37));
    CHECK(click_payload("", key_mouse1 + 1, 1, 0, "") == std::string("\0MOUSE2\0" "1.0000\0" "0.0000\0", 22));
    // Without the engine hooks everything reports that input is unavailable.
    std::string binding;
    CHECK(!input_available() && !cursor_available() && key_state('a') == -1 && !key_binding('a', binding) && !press_key('a', 2));
    CHECK(keys_bound_to("+jump").empty() && !set_cursor_mode(1, true) && !cursor_mode());
    MessageBus bus;
    CHECK(!install_input(nullptr, bus, GetCurrentThreadId(), capture).installed); CHECK(!input_pending() && !input_available());
    CHECK(!install_input("other-build", bus, GetCurrentThreadId(), capture).installed);
    // fix-reload (audit5 finding 7): an engine restart that loaded engine.dll again drops every pointer
    // into the old copy before scripts run; one that kept it (Steam) changes nothing.
    {
        static volatile int down[key_count] = {};
        static char* binds[key_count] = {};
        static char jump[] = "+jump";
        static char use_lo[] = "+use";
        static char use_hi[] = "+USE";
        binds[' '] = jump;
        binds['e'] = use_lo;
        binds['f'] = use_hi;
        down['w'] = 1;
        test_key_events = 0;
        input_test_bind(down, binds, count_key_event, GetCurrentThreadId());
        CHECK(input_available() && key_state('w') == 1 && key_state('a') == 0 && key_binding(' ', binding) && binding == "+jump");
        CHECK(first_key_bound_to("+jump") == ' ' && first_key_bound_to("+USE") == 'e' && first_key_bound_to("+nope") == -1);
        const auto use_keys = keys_bound_to("+use");
        CHECK(use_keys.size() == 2 && use_keys[0] == 'e' && use_keys[1] == 'f');
        binds['e'] = nullptr;
        CHECK(first_key_bound_to("+use") == 'f');
        binds['e'] = use_lo;
        CHECK(press_key('a', 2) && press_key('b', 1) && input_test_pending() == 2 && test_key_events == 2);
        input_engine_restart(false);
        CHECK(input_available() && input_test_pending() == 2 && key_state('w') == 1 && !cursor_mode());
        CHECK(!input_pending());
        input_engine_restart(true);
        CHECK(input_pending()); // scripts that run again may block keys
        CHECK(!input_available() && key_state('w') == -1 && !key_binding(' ', binding) && !press_key('a', 2));
        CHECK(input_test_pending() == 0 && !game_ui_active() && !cursor_mode() && keys_bound_to("+jump").empty() && first_key_bound_to("+jump") == -1);
        input_tick(true);
        CHECK(test_key_events == 2); // nothing released into the old engine
    }
}

// ---------------------------------------------------------------- Discipline control
static int discipline_filter_calls = 0;
static void BLSE_CALL halve_potence(BLSE_Discipline* d, void*) {
    ++discipline_filter_calls;
    if (!std::strcmp(d->discipline, "potence")) d->cost_factor *= 0.5f;
    if (!std::strcmp(d->discipline, "celerity") && !std::strcmp(d->owner_class, "npc_VCop")) d->allow = 0;
}
static void BLSE_CALL bad_cost(BLSE_Discipline* d, void*) { d->cost_factor = -3.0f; }
static void test_disciplines() {
    SECTION("Discipline control");
    CHECK(scale_cost(-1, 0.0f) == 0 && scale_cost(-1, 2.0f) == -2 && scale_cost(-1, 0.5f) == -1 && scale_cost(-3, 0.5f) == -2);
    CHECK(scale_cost(-2, 0.25f) == -1 && scale_cost(-1, 0.4f) == 0 && scale_cost(4, 0.5f) == 2 && scale_cost(-1, 1e9f) == -1000000);
    CHECK(scale_cost(0, std::numeric_limits<float>::infinity()) == 0 &&
          scale_cost(-1, std::numeric_limits<float>::quiet_NaN()) == 0);
    CHECK(scale_cost(-1, std::numeric_limits<float>::infinity()) == -1000000);
    DisciplineRules rules;
    bool allow; float cost;
    auto check = [&](const char* d, const char* cls, const char* name) { allow = true; cost = 1.0f; rules.apply(d, cls, name, allow, cost); };
    CHECK(rules.set(1, "potence", "player", false, 1.0f) && rules.size() == 1);
    check("potence", "player", ""); CHECK(!allow && cost == 1.0f);
    check("Potence", "PLAYER", ""); CHECK(!allow);                                // case-insensitive
    check("celerity", "player", ""); CHECK(allow);
    check("potence", "npc_VCop", "cop"); CHECK(allow);
    CHECK(rules.set(1, "*", "cop", true, 2.0f));                                   // a targetname
    check("potence", "npc_VCop", "cop"); CHECK(allow && cost == 2.0f);
    CHECK(rules.set(2, "potence", "*", true, 0.5f));
    check("potence", "npc_VCop", "cop"); CHECK(allow && cost == 1.0f);             // costs multiply
    CHECK(rules.set(1, "potence", "player", true, 1.0f) && rules.size() == 2);     // neutral removes
    CHECK(!rules.set(1, "", "*", false, 1.0f) && !rules.set(1, "x", std::string(64, 'a').c_str(), false, 1.0f));
    CHECK(!rules.set(1, "x", "*", true, -1.0f) && !rules.set(1, "x", "*", true, std::numeric_limits<float>::infinity()));
    rules.clear(2);
    CHECK(rules.size() == 1 && rules.size() == 1);
    // decide_activation: rules first, then filters (which see the rules' result).
    DisciplineFilters filters;
    set_discipline_control(&rules, &filters);
    CHECK(discipline_control_active());
    DisciplineRequest q;
    q.owner_class = "npc_VCop"; q.owner_name = "cop"; q.discipline = "potence"; q.owner_index = 40; q.level = 2;
    CHECK(decide_activation(q, cost) && cost == 2.0f && discipline_filter_calls == 0);
    CHECK(filters.add(7, halve_potence, nullptr) && !filters.add(0, halve_potence, nullptr) && !filters.add(7, nullptr, nullptr));
    CHECK(decide_activation(q, cost) && cost == 1.0f && discipline_filter_calls == 1);
    q.discipline = "celerity";
    CHECK(!decide_activation(q, cost));                                            // the filter blocks
    q.owner_class = "player"; q.owner_name = "";
    CHECK(decide_activation(q, cost) && cost == 1.0f);
    filters.add(8, bad_cost, nullptr);
    CHECK(decide_activation(q, cost) && cost == 0.0f);                             // invalid factors become 0
    filters.remove_owner(8); filters.remove_owner(7); rules.clear(1);
    CHECK(!discipline_control_active());
    set_discipline_control(nullptr, nullptr);
    CHECK(decide_activation(q, cost) && cost == 1.0f && !discipline_control_active());
    // blse.set_discipline_rule / clear_discipline_rules
    fake::reset();
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.21", nullptr}, capture);
        CHECK(mod.install());
        CHECK(!fake::call("set_discipline_rule", {fake::str("potence")}) && fake::error == fake::p_runtime_error); fake::ErrClear();
        DisciplineRules pr;
        mod.set_discipline_rules(&pr);
        Object* r = fake::call("set_discipline_rule", {fake::str("potence"), fake::str("player"), fake::integer(0)});
        CHECK(as_int(r) == 1 && pr.size() == 1); py::decref(r);
        check("potence", "player", "");
        r = fake::call("set_discipline_rule", {fake::str("celerity"), fake::str("*"), fake::integer(1), fake::integer(0)});
        CHECK(as_int(r) == 1 && pr.size() == 2); py::decref(r);
        bool a = true; float c = 1.0f; pr.apply("celerity", "player", "", a, c);
        CHECK(a && c == 0.0f);
        CHECK(!fake::call("set_discipline_rule", {fake::str("")}) && fake::error == fake::p_value_error); fake::ErrClear();
        pr.set(9, "auspex", "*", false, 1.0f);
        r = fake::call("clear_discipline_rules", {}); py::decref(r);
        CHECK(pr.size() == 1);                                                     // only Python's rules
        mod.set_discipline_rules(nullptr);
    }
    fake::reset();
}

// ---------------------------------------------------------------- dialogue control
static int dialog_filter_calls = 0;
static void BLSE_CALL dialog_filter(BLSE_DialogLine* d, void*) {
    ++dialog_filter_calls;
    if (d->line == 30 && d->is_reply) d->visible = 0;
    if (d->line == 31) d->replace_text = "From a plugin";
    if (d->line == 32 && d->is_reply) d->visible = 1; // a filter may show a reply a rule hid
}

static void test_dialog_control() {
    SECTION("dialogue control");
    const char* jack = "dlg/main characters/Jack_Tutorial.dlg";
    CHECK(dialog_file_matches("jack_tutorial.dlg", jack) && dialog_file_matches("main characters/jack_tutorial.dlg", jack));
    CHECK(dialog_file_matches("dlg/main characters/jack_tutorial.dlg", "dlg\\main characters\\jack_tutorial.dlg"));
    CHECK(dialog_file_matches("*", jack) && !dialog_file_matches("ack_tutorial.dlg", jack) && !dialog_file_matches("therese.dlg", jack));
    CHECK(reply_prefix_length("\x7f\x7f\x7f  Hello") == 5 && reply_prefix_length("Hello") == 0 && reply_prefix_length(nullptr) == 0);
    CHECK(reply_prefix_length("\x7f" "Hi") == 1);
    DialogControl c;
    BLSE_DialogLine d = {sizeof(BLSE_DialogLine), jack, "npc_V", "jack", 25, 1, "m", "f", 1, nullptr};
    bool visible; std::string text;
    auto decide = [&](int line, int reply) { d.line = line; d.is_reply = reply; c.decide(d, visible, text); };
    CHECK(!c.active());
    CHECK(c.hide(1, "Jack_Tutorial.dlg", 25, true) && c.active());
    decide(25, 1); CHECK(!visible && text.empty());
    decide(25, 0); CHECK(visible);                                                // NPC lines are never hidden
    decide(26, 1); CHECK(visible);
    CHECK(c.set_text(1, "jack_tutorial.dlg", 25, "New text"));
    decide(25, 1); CHECK(!visible && text == "New text");
    CHECK(c.set_text(2, "*", 25, "Other") );
    decide(25, 1); CHECK(text == "New text");                                     // the earliest text rule wins
    CHECK(c.hide(1, "jack_tutorial.dlg", 25, false));
    decide(25, 1); CHECK(visible && text == "New text");
    CHECK(c.set_text(1, "jack_tutorial.dlg", 25, nullptr));
    decide(25, 1); CHECK(visible && text == "Other");
    c.clear(2);
    CHECK(!c.active());                                                           // empty rules are removed
    CHECK(!c.hide(1, "", 3, true) && !c.hide(1, "x.dlg", 0, true) && !c.set_text(1, std::string(260, 'a').c_str(), 3, "t"));
    CHECK(!c.set_text(1, "x.dlg", 3, std::string(max_dialog_text + 1, 'a').c_str()) && c.set_text(1, "x.dlg", 3, std::string(max_dialog_text, 'a').c_str()));
    c.clear(1);
    // Filters run after the rules and see their decision.
    CHECK(c.add_filter(7, dialog_filter, nullptr) && !c.add_filter(0, dialog_filter, nullptr) && !c.add_filter(7, nullptr, nullptr));
    c.hide(1, "*", 32, true);
    decide(30, 1); CHECK(!visible && dialog_filter_calls == 1);
    decide(31, 0); CHECK(visible && text == "From a plugin");
    decide(32, 1); CHECK(visible);
    c.remove_owner(7); c.clear(1);
    CHECK(!c.active());
    // blse.hide_dialog_reply / set_dialog_text / clear_dialog_rules
    fake::reset();
    py::Api api = fake::api();
    MessageBus bus;
    {
        PythonModule mod(api, bus, {"b0.5.22", nullptr}, capture);
        CHECK(mod.install());
        CHECK(!fake::call("hide_dialog_reply", {fake::str("a.dlg"), fake::integer(3)}) && fake::error == fake::p_runtime_error); fake::ErrClear();
        mod.set_dialog_control(&c);
        Object* r = fake::call("hide_dialog_reply", {fake::str("jack_tutorial.dlg"), fake::integer(25)});
        CHECK(as_int(r) == 1); py::decref(r);
        decide(25, 1); CHECK(!visible);
        r = fake::call("set_dialog_text", {fake::str("jack_tutorial.dlg"), fake::integer(26), fake::str("Hi")});
        CHECK(as_int(r) == 1); py::decref(r);
        decide(26, 1); CHECK(visible && text == "Hi");
        r = fake::call("set_dialog_text", {fake::str("jack_tutorial.dlg"), fake::integer(26), (py::incref(api.None), api.None)});
        CHECK(as_int(r) == 1); py::decref(r);
        decide(26, 1); CHECK(text.empty());
        CHECK(!fake::call("hide_dialog_reply", {fake::str("a.dlg"), fake::integer(0)}) && fake::error == fake::p_value_error); fake::ErrClear();
        c.hide(9, "*", 40, true);
        r = fake::call("clear_dialog_rules", {}); py::decref(r);
        decide(25, 1); CHECK(visible);
        decide(40, 1); CHECK(!visible);                                           // only Python's rules
        mod.set_dialog_control(nullptr);
    }
    fake::reset();
}

// ---------------------------------------------------------------- crash report
static std::string crash_text;
static void __cdecl crash_print(void* file, const char* format, ...) {
    if (file != reinterpret_cast<void*>(0x1234)) { crash_text += "<wrong file>"; return; }
    char buffer[1024];
    va_list ap; va_start(ap, format);
    vsnprintf(buffer, sizeof(buffer), format, ap);
    va_end(ap);
    crash_text += buffer;
}
struct CrashProbe { CrashReportInfo info; };
static void crash_from_handler(const char*, const void*, std::size_t, void* user) {
    crash_text.clear();
    write_crash_section(crash_print, reinterpret_cast<void*>(0x1234), static_cast<CrashProbe*>(user)->info, GetCurrentThreadId());
}
static void nested_publish(const char*, const void*, std::size_t, void* user) {
    static_cast<MessageBus*>(user)->publish("test.inner", "", 0);
}
// BLSE's own crash log: a real access violation, written from inside the exception filter.
static std::wstring thread_crash_path;
static bool thread_crash_written = false;
static int write_from_filter(EXCEPTION_POINTERS* ex) {
    thread_crash_written = write_thread_crash_log(ex, thread_crash_path.c_str());
    return EXCEPTION_EXECUTE_HANDLER;
}
static __declspec(noinline) void fault_write() { *static_cast<volatile int*>(nullptr) = 7; }
static void cause_fault() {
    __try { fault_write(); } __except (write_from_filter(GetExceptionInformation())) {}
}
static std::string read_file(const std::wstring& path) {
    std::string out;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        char buf[4096];
        std::size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
        fclose(f);
    }
    return out;
}
static void test_thread_crash_log() {
    SECTION("thread crash log");
    thread_crash_path = dir_of_exe() + L"thread_crash_test.log";
    DeleteFileW(thread_crash_path.c_str());
    cause_fault();
    CHECK(thread_crash_written);
    const std::string t = read_file(thread_crash_path);
    CHECK(t.find("BLSE crash log") == 0);
    CHECK(t.find("Exception 0xC0000005 (access violation): writing address 0x00000000") != std::string::npos);
    CHECK(t.find("unit_tests.exe+0x") != std::string::npos);                      // the faulting module and offset
    CHECK(t.find("The crash is in the code of the BLSE plugin") == std::string::npos);
    CHECK(t.find("Registers (") != std::string::npos && t.find("EIP=") != std::string::npos);
    CHECK(t.find("EIP=") != std::string::npos && t.find("code unit_tests.exe+0x") != std::string::npos); // EIP described as code
    CHECK(t.find("Objects and text on the stack") != std::string::npos);
    // What values point to (b0.5.25).
    {
        struct Base { virtual ~Base() {} int v = 1; };
        struct DescribedThing : Base { int w = 2; };
        static DescribedThing thing;
        static const char words[] = "hello crash log";
        char d[160];
        describe_crash_value(reinterpret_cast<std::uintptr_t>(&thing), d, sizeof(d));
        CHECK(std::strstr(d, "object of class") && std::strstr(d, "DescribedThing"));
        describe_crash_value(reinterpret_cast<std::uintptr_t>(words), d, sizeof(d));
        CHECK(!std::strcmp(d, "text \"hello crash log\""));
        describe_crash_value(0, d, sizeof(d));
        CHECK(!d[0]);
        describe_crash_value(0x1234, d, sizeof(d));
        CHECK(!d[0]);
        describe_crash_value(reinterpret_cast<std::uintptr_t>(&test_thread_crash_log), d, sizeof(d));
        CHECK(std::strstr(d, "code unit_tests.exe+0x") == d);
        int plain = 5;
        describe_crash_value(reinterpret_cast<std::uintptr_t>(&plain), d, sizeof(d));
        CHECK(!d[0]);
    }
    CHECK(t.find("[esp+0x") != std::string::npos);                                // return addresses found
    CHECK(t.find("-----[ BLSE ]-----") != std::string::npos && t.find("Last BLSE log lines:") != std::string::npos);
    std::string lower = t;
    for (char& ch : lower) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    CHECK(t.find("Modules:") != std::string::npos && lower.find("kernel32.dll") != std::string::npos);
    CHECK(!write_thread_crash_log(nullptr, thread_crash_path.c_str()));
    DeleteFileW(thread_crash_path.c_str());
}

static void test_crash_report() {
    SECTION("crash report");
    const CrashReportInfo info = {"b0.5.8", "vtmb-test", GetCurrentThreadId()};
    log::write("crash report probe line");
    crash_text.clear();
    write_crash_section(crash_print, reinterpret_cast<void*>(0x1234), info, GetCurrentThreadId());
    CHECK(crash_text.find("BLSE b0.5.8, build vtmb-test\n") == 0);
    CHECK(crash_text.find("Crashed on the game's main thread.") != std::string::npos);
    CHECK(crash_text.find("Map: (no level running)") != std::string::npos);
    CHECK(crash_text.find("Mod code running: none") != std::string::npos);
    CHECK(crash_text.find("BLSE events being delivered: none") != std::string::npos);
    CHECK(crash_text.find("] crash report probe line\n") != std::string::npos);  // recent log lines, with time
    CHECK(crash_text.find("<wrong file>") == std::string::npos);
    write_crash_section(nullptr, nullptr, info, 0);                                // no printer: nothing happens
    crash_text.clear();
    write_crash_section(crash_print, reinterpret_cast<void*>(0x1234), info, GetCurrentThreadId() + 1);
    CHECK(crash_text.find("Crashed on another thread") != std::string::npos && crash_text.find("Mod code running: none") != std::string::npos);
    // While mod code runs inside nested event deliveries.
    MessageBus bus;
    CrashProbe probe = {info};
    bus.subscribe(python_owner, "test.inner", crash_from_handler, &probe);
    bus.subscribe(7, "test.outer", nested_publish, &bus);
    bus.publish("test.outer", "", 0);
    CHECK(crash_text.find("Mod code running: Python") != std::string::npos);
    CHECK(crash_text.find("BLSE events being delivered (outermost first): test.outer test.inner\n") != std::string::npos);
    crash_text.clear();
    write_crash_section(crash_print, reinterpret_cast<void*>(0x1234), info, GetCurrentThreadId());
    CHECK(crash_text.find("BLSE events being delivered: none") != std::string::npos); // popped again
    // Plugins are listed with their state (a manager with one healthy and one crashed plugin).
    {
        MessageBus b;
        PluginManager pm(b, count_log, {"b0.5.8", nullptr});
        CHECK(pm.load(dir_of_exe() + L"hello_plugin.dll") == LoadResult::loaded);
        CHECK(pm.load(dir_of_exe() + L"crash_load_plugin.dll") == LoadResult::crashed);
        crash_text.clear();
        write_crash_section(crash_print, reinterpret_cast<void*>(0x1234), info, GetCurrentThreadId());
        CHECK(crash_text.find("Plugins:\n  hello_plugin\n  crash_load_plugin (disabled after a crash)\n") != std::string::npos);
    }
    crash_text.clear();
    write_crash_section(crash_print, reinterpret_cast<void*>(0x1234), info, GetCurrentThreadId());
    CHECK(crash_text.find("Plugins:\n  (none)\n") != std::string::npos);            // managers remove theirs
    // The log keeps the last 24 lines.
    for (int i = 0; i < 30; ++i) log::writef("ring %d", i);
    crash_text.clear();
    write_crash_section(crash_print, reinterpret_cast<void*>(0x1234), info, GetCurrentThreadId());
    CHECK(crash_text.find("] ring 5\n") == std::string::npos && crash_text.find("] ring 6\n") != std::string::npos);
    CHECK(crash_text.find("] ring 29\n") != std::string::npos && crash_text.find("probe line") == std::string::npos);
    log::close(); // the writes above opened the fallback log; test_log opens its own
}

// ---------------------------------------------------------------- log
static void test_log() {
    SECTION("log");
    const std::wstring path = dir_of_exe() + L"unit_test.log";
    DeleteFileW(path.c_str()); DeleteFileW((path + L".old").c_str());
    log::open(path);
    CHECK(log::path() == path);
    log::write("first line");
    log::writef("number %d", 42);
    log::close();
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    char buf[256] = {}; DWORD n = 0;
    CHECK(f != INVALID_HANDLE_VALUE && ReadFile(f, buf, sizeof(buf) - 1, &n, nullptr));
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    CHECK(std::strstr(buf, "] first line\r\n") && std::strstr(buf, "] number 42\r\n"));
    log::open(path); // reopening rotates the previous file to .old
    log::close();
    CHECK(GetFileAttributesW((path + L".old").c_str()) != INVALID_FILE_ATTRIBUTES);
}

// Mods' conversations (dialog_content.h): parsing, merging, numbering.
static void test_dialog_content() {
    SECTION("dialogue content");
    std::vector<DialogRow> rows;
    std::string error;
    const char* dlg =
        "{\t1\t}{\tHalt! Who goes there?\t}{\tHalt, lady!\t}{\t#\t}{\t}{\t}{\t}{\t}{\t}{\t}{\t}{\t}{\t}\r\n"
        "{\t2\t}{\tA friend.\t}{\tA friend.\t}{\t5\t}{\tIsClan(pc,\"Brujah\")\t}{\tG.Guard = 1\t}{\t}{\t}{\t}{\t}{\t}{\t}{\tA fiend.\t}\r\n"
        "{\t3\t}{\t}{\t}{\t#\t}{\t}{\t}{\t}{\t}{\t}{\t}{\t}{\t}{\t}\r\n" // no text: skipped, as the game does
        "{ 5 }{ Pass. }{ Pass. }{ # }{ }{ }\n";                                // short rows are fine (6 columns)
    CHECK(parse_dlg_rows(dlg, rows, error) && rows.size() == 3);
    CHECK(rows.size() == 3 && rows[0].line == 1 && rows[0].next == -1 && rows[0].text[2] == "Halt, lady!");
    CHECK(rows.size() == 3 && rows[1].next == 5 && rows[1].text[4] == "IsClan(pc,\"Brujah\")" && rows[1].text[5] == "G.Guard = 1" && rows[1].text[12] == "A fiend.");
    CHECK(rows.size() == 3 && rows[2].line == 5 && rows[2].text[12].empty());
    CHECK(!parse_dlg_rows("{ 1 }{ a }{ a }{ # }{ }", rows, error));               // 5 columns
    CHECK(!parse_dlg_rows("{ x }{ a }{ a }{ # }{ }{ }", rows, error));            // bad number
    CHECK(!parse_dlg_rows("{ 1 }{ a }{ a }{ # }{ }{ }\n{ 1 }{ b }{ b }{ # }{ }{ }", rows, error)); // twice
    // A reply's own number does not count; two rows are seen as two (add_reply then says "exactly one row").
    CHECK(parse_dlg_rows("{ 0 }{ a }{ a }{ 5 }{ }{ }\n{ 0 }{ b }{ b }{ 5 }{ }{ }", rows, error, true) && rows.size() == 2);
    CHECK(!parse_dlg_rows("{ 1 }{ a }{ a }{ # }{ }{ " + std::string(300, 'x') + " }", rows, error)); // the game cuts actions at 255
    CHECK(!parse_dlg_rows("{ 1 }{ a {b} }{ a }{ # }{ }{ }", rows, error) && !parse_dlg_rows("{ 1 }{ a ", rows, error));
    CHECK(normalized_dialog_name(" DLG\\Mods\\Guard.DLG ") == "dlg/mods/guard.dlg");
    CHECK(valid_virtual_dialog_name("blse/mymod/guard.dlg") && !valid_virtual_dialog_name("guard.txt") && !valid_virtual_dialog_name("../x.dlg"));

    DialogContent c;
    const Owner a = 11, b = 12;
    CHECK(c.empty());
    CHECK(c.define(a, "BLSE/Test/Guard.dlg", dlg, error) && c.is_virtual("blse/test/guard.dlg"));
    CHECK(c.define(b, "blse/test/guard.dlg", dlg, error));                     // another mod: the later one wins (b0.5.48)
    CHECK(c.define(a, "blse/test/guard.dlg", dlg, error));                     // again: replaced
    CHECK(!c.define(a, "guard", dlg, error) && !c.define(a, "x.dlg", "", error));
    DialogBuild v = c.build("blse/test/guard.dlg", {});
    CHECK(v.is_virtual && v.rows.size() == 3 && v.offers.empty());
    // Extending a real file: numbers from 10000 on; a clash: the later registration wins (b0.5.48).
    CHECK(!c.extend(a, "jack.dlg", "{ 50 }{ a }{ a }{ # }{ }{ }", error));
    CHECK(c.extend(a, "jack.dlg", "{ 10001 }{ Mod line }{ Mod line }{ # }{ }{ }\n{ 10002 }{ Back }{ Back }{ 21 }{ }{ }", error));
    CHECK(c.extend(b, "main characters/jack.dlg", "{ 10002 }{ Clash }{ Clash }{ 21 }{ }{ }\n{ 20000 }{ Other }{ Other }{ # }{ }{ }", error));
    CHECK(!c.add_reply(a, "jack.dlg", 21, "{ 1 }{ a }{ a }{ # }{ }{ }", false, error)); // a reply leads to a line
    CHECK(!c.add_reply(a, "jack.dlg", 0, "{ 1 }{ a }{ a }{ 5 }{ }{ }", false, error));
    CHECK(c.add_reply(a, "jack.dlg", 21, "{ 0 }{ Tell me more. }{ Tell me more. }{ 10001 }{ }{ }", false, error)); // its number is ignored
    CHECK(c.add_reply(a, "jack.dlg", 21, "{ 1 }{ Tell me more. }{ Tell me more. }{ 10001 }{ }{ }", false, error));
    CHECK(c.add_reply(b, "JACK.DLG", 21, "{ 1 }{ First! }{ First! }{ 10001 }{ }{ }", true, error));
    const std::vector<int> jack = {11, 12, 21, 22, 26, 1968};
    DialogBuild j = c.build("dlg/main characters/jack.dlg", jack);
    CHECK(!j.is_virtual && j.notes.size() == 1);                                 // 10002 of the second mod
    // rows: barrier 1969, links 1970 (first) and 1971, then 10001, 10002 (mod b's, the later), 20000 (mod b)
    CHECK(j.rows.size() == 6 && j.rows[0].line == 1969 && j.rows[0].next == -1 && j.rows[1].line == 1970 && j.rows[2].line == 1971);
    CHECK(j.rows.size() == 6 && j.rows[1].text[1] == "First!" && j.rows[2].text[1] == "Tell me more." && j.rows[4].text[1] == "Clash" && j.rows[5].line == 20000);
    CHECK(j.offers.size() == 2 && j.offers[0].reply_line == 1970 && j.offers[0].first && j.offers[1].reply_line == 1971 && j.offers[1].npc_line == 21);
    CHECK(c.build("dlg/santa monica/therese.dlg", {1, 2}).rows.empty());     // untouched files get nothing
    c.clear(b);
    CHECK(c.build("dlg/main characters/jack.dlg", jack).rows.size() == 4 && c.remove_dialog(a, "blse/test/guard.dlg") && !c.is_virtual("blse/test/guard.dlg"));
    c.clear(a);
    CHECK(c.empty());

    // The plugin table: the dialogue block (with set_keyvalue) follows the mod folder block.
    CHECK(offsetof(BLSE_HostAPI, set_keyvalue) == offsetof(BLSE_HostAPI, add_dialog) + 3 * sizeof(void*) &&
          offsetof(BLSE_HostAPI, set_companion) == offsetof(BLSE_HostAPI, set_keyvalue) + sizeof(void*));
    CHECK(!set_keyvalue(1, "targetname", "x") && !set_keyvalue(1, "bad key", "x")); // no level in tests
}

// Audit (mod files area, b0.5.49): the same reply or nodes registered again by one mod are kept once.
static void test_audit_modfiles_dialog_content() {
    SECTION("audit: dialogue content registered again");
    DialogContent c;
    std::string error;
    const Owner a = 21, b = 22;
    const char* reply = "{ 1 }{ Again? }{ Again? }{ 10001 }{ }{ }";
    const char* nodes = "{ 10001 }{ Mod line }{ Mod line }{ # }{ }{ }";
    for (int i = 0; i < 3; ++i) CHECK(c.add_reply(a, "jack.dlg", 21, reply, false, error) && c.extend(a, "jack.dlg", nodes, error));
    CHECK(c.add_reply(b, "jack.dlg", 21, reply, false, error));                 // another mod: its own link
    CHECK(c.add_reply(a, "jack.dlg", 21, reply, true, error));                  // first=1 is another registration
    const DialogBuild j = c.build("dlg/main characters/jack.dlg", {11, 21, 22});
    CHECK(j.offers.size() == 3 && j.notes.empty()); // a's link (first and not), b's link; 10001 once, no clash note
    c.clear(a);
    c.clear(b);
    CHECK(c.empty());
}

// Animation (b0.5.49): the pure parts; the game functions are unavailable in tests.
void test_animation() {
    SECTION("animation: options, rules, sequence tables, refusals without the game");
    bool ok = false;
    CHECK(parse_animation_options("loop still", ok) == (anim_loop | anim_still) && ok);
    CHECK(parse_animation_options("", ok) == 0 && ok && parse_animation_options(nullptr, ok) == 0 && ok);
    CHECK(parse_animation_options("LOOP,once", ok) == 0 && ok);
    parse_animation_options("loop dance", ok);
    CHECK(!ok);
    const std::vector<std::string> seqs = split_sequences(" walk_a, walk_b  walk_c;");
    CHECK(seqs.size() == 3 && seqs[0] == "walk_a" && seqs[2] == "walk_c" && split_sequences(nullptr).empty());

    std::vector<AnimationRule> rules(5);
    rules[0].who = "#1234"; rules[0].activity = 9;
    rules[1].who = "model:Prostitute/"; rules[1].activity = 9;
    rules[2].who = "npc_VPedestrian"; rules[2].activity = 9;
    rules[3].who = "Bob"; rules[3].activity = 1;
    rules[4].who = "*"; rules[4].activity = 19;
    const char* model = "character/npc/common/prostitute/prostitute_1/prostitute_1.mdl";
    CHECK(match_animation_rule(rules, 9, 9, 1234, "npc_VPedestrian", "", model) == &rules[0]);   // one entity first
    CHECK(match_animation_rule(rules, 9, 9, 99, "npc_VPedestrian", "", model) == &rules[1]);     // then the model
    CHECK(match_animation_rule(rules, 9, 9, 99, "NPC_VPEDESTRIAN", "", "x.mdl") == &rules[2]);   // class, any case
    CHECK(match_animation_rule(rules, 9, 9, 99, "npc_VCop", "", "x.mdl") == nullptr);
    CHECK(match_animation_rule(rules, 2, 1, 99, "npc_VCop", "bob", nullptr) == &rules[3]);        // translated activity, name
    CHECK(match_animation_rule(rules, 19, 300, 5, "", "", nullptr) == &rules[4]);
    CHECK(match_animation_rule(rules, 1, 1, 5, "x", "", nullptr) == nullptr);

    // A studiohdr with three own sequences, then one with included models.
    std::vector<unsigned char> hdr(0x4000, 0);
    auto put = [&](std::size_t o, int v) { std::memcpy(&hdr[o], &v, 4); };
    put(0x110, 3);
    put(0x114, 0x400);
    const char* names[3] = {"idle", "walk_injured", "dance"};
    for (int i = 0; i < 3; ++i) {
        const std::size_t d = 0x400 + static_cast<std::size_t>(i) * 0x2fc;
        put(d, 0x200); put(d + 4, 0x220); put(d + 8, i == 2 ? 1 : 0); put(d + 12, -1);
        strcpy_s(reinterpret_cast<char*>(&hdr[d + 0x200]), 32, names[i]);
        strcpy_s(reinterpret_cast<char*>(&hdr[d + 0x220]), 32, i == 2 ? "ACT_DANCE" : "ACT_IDLE");
    }
    CHECK(header_sequence_count(hdr.data()) == 3 && header_sequence_count(nullptr) == -1);
    std::string name, act;
    int flags = 0;
    CHECK(header_sequence(hdr.data(), 2, name, act, flags) && name == "dance" && act == "ACT_DANCE" && flags == 1);
    CHECK(header_sequence(hdr.data(), 1, name, act, flags) && name == "walk_injured" && flags == 0);
    CHECK(!header_sequence(hdr.data(), 3, name, act, flags) && !header_sequence(hdr.data(), -1, name, act, flags));
    put(0x194, 2);
    put(0x198, 0x3000);
    put(0x3000 + 0x74 + 8, 5); put(0x3000 + 0x74 + 0xc, 7);       // the last include: sequences 5..11
    CHECK(header_sequence_count(hdr.data()) == 12);
    put(0x3000 + 0x74 + 8, 0x7fffffff); put(0x3000 + 0x74 + 0xc, 0); // as in the file, before the game loads it
    CHECK(header_sequence_count(hdr.data()) == -1);

    // Nothing works without the game; nothing is hooked.
    CHECK(!animation_available() && !play_animation(2, "idle", 1.0f, 0) && !stop_animation(2) && lookup_sequence(2, "idle") == -1);
    AnimationState state;
    std::vector<SequenceInfo> list;
    CHECK(!animation_state(2, state) && !list_sequences(2, list) && activity_id("ACT_WALK") == -1 && activity_name(9).empty());
    // Before init_animation (scripts at their top): kept, not refused; a plugin that goes takes its own along.
    CHECK(!animation_on_main_thread() && !set_animation_rule(python_owner, "*", "ACT_WALK", "walk_injured")); // main thread unknown
    animation_set_main_thread(GetCurrentThreadId());
    {
        bool other = true;
        std::thread t([&] {
            other = set_animation_rule(python_owner, "*", "ACT_WALK", "x") || set_anim_event_rule(python_owner, "*", 2050, "block") ||
                    animation_on_main_thread();
        });
        t.join();
        CHECK(!other); // review: another thread is refused before anything is kept
    }
    CHECK(set_animation_rule(python_owner, "*", "ACT_WALK", "walk_injured") && animation_rules().empty());
    CHECK(set_animation_rule(python_owner, "*", "ACT_WALK", "walk_injured2") && set_animation_rule(7, "*", "ACT_RUN", "run2"));
    CHECK(!set_animation_rule(python_owner, "", "ACT_WALK", "x") && !set_animation_rule(python_owner, "*", "", "x"));
    CHECK(add_animation_filter_ex(7, [](void*, std::uint32_t, int, int, int s, int) { return s; }, nullptr, pick_all));
    CHECK(!add_animation_filter_ex(7, [](void*, std::uint32_t, int, int, int s, int) { return s; }, nullptr, 0));
    CHECK(set_anim_event_rule(python_owner, "*", 2050, "block") && set_anim_event_rule(7, "*", 2051, "") &&
          !set_anim_event_rule(python_owner, "*", 2050, "bad action") && anim_event_rules().empty());
    animation_tick();
    animation_remove_owner(7);
    {
        // Animation unavailable (no recognized build): what was kept is dropped, and later calls refuse.
        MessageBus anim_bus;
        CHECK(!init_animation(nullptr, nullptr, anim_bus, GetCurrentThreadId(), nullptr).installed);
        CHECK(animation_rules().empty() && anim_event_rules().empty() && !animation_picks_installed());
        CHECK(!set_animation_rule(python_owner, "*", "ACT_WALK", "walk_injured") && !set_anim_event_rule(python_owner, "*", 2050, "block"));
    }
    animation_remove_owner(python_owner);
    {
        // audit5: the level clean-up (mods' plays, one entity's rules: animation's and C35's) is
        // subscribed at BLSE's start, before any plugin or script, once. The bus calls subscribers in
        // order, so a play or entity rule made in a mod's own level_init handler comes after it.
        MessageBus level_bus;
        std::vector<std::string> order;
        CHECK(animation_subscribe_level(level_bus) && level_bus.subscriber_count(BLSE_MSG_LEVEL_INIT) == 2);
        CHECK(!animation_subscribe_level(level_bus) && !anim_events_subscribe_level(level_bus) &&
              level_bus.subscriber_count(BLSE_MSG_LEVEL_INIT) == 2); // init_animation's later call adds nothing
        CHECK(level_bus.subscribe(7, BLSE_MSG_LEVEL_INIT, [](const char*, const void*, std::size_t, void* u) {
            static_cast<std::vector<std::string>*>(u)->push_back("mod");
        }, &order) != 0);
        const char payload[] = "map\0\0\0" "0";
        CHECK(level_bus.publish(BLSE_MSG_LEVEL_INIT, payload, sizeof(payload) - 1) && order.size() == 1);
        CHECK(animation_rules().empty() && anim_event_rules().empty());
        level_bus.remove_owner(7);
        level_bus.remove_owner(internal_owner);
    }

    // The plugin table: the animation block follows mod_info.
    CHECK(offsetof(BLSE_HostAPI, list_sequences) == offsetof(BLSE_HostAPI, hud_font) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, activity_name) == offsetof(BLSE_HostAPI, list_sequences) + 8 * sizeof(void*) &&
          offsetof(BLSE_HostAPI, screen_size) == offsetof(BLSE_HostAPI, activity_name) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, set_chargen_clan_rule) == offsetof(BLSE_HostAPI, screen_size) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, add_chargen_clan_filter) == offsetof(BLSE_HostAPI, set_chargen_clan_rule) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, set_button_sound) == offsetof(BLSE_HostAPI, add_chargen_clan_filter) + sizeof(void*));
    // b0.5.49 (C31): drawing with Direct3D 9 follows the menu sounds.
    CHECK(offsetof(BLSE_HostAPI, add_draw_callback) == offsetof(BLSE_HostAPI, play_ui_sound) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, remove_draw_callback) == offsetof(BLSE_HostAPI, add_draw_callback) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, d3d9_device) == offsetof(BLSE_HostAPI, remove_draw_callback) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, add_device_callback) == offsetof(BLSE_HostAPI, d3d9_device) + sizeof(void*));
    // C32: animations added to models follow the drawing functions.
    CHECK(offsetof(BLSE_HostAPI, add_model_animations) == offsetof(BLSE_HostAPI, add_device_callback) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, model_animations) == offsetof(BLSE_HostAPI, add_model_animations) + sizeof(void*));
    // New item classes follow the model animations.
    CHECK(offsetof(BLSE_HostAPI, add_item_class) == offsetof(BLSE_HostAPI, model_animations) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, item_classes) == offsetof(BLSE_HostAPI, add_item_class) + sizeof(void*));
    // C34: player outfits follow the item classes, in this order, at the end.
    CHECK(offsetof(BLSE_HostAPI, add_outfit) == offsetof(BLSE_HostAPI, item_classes) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, wear_outfit) == offsetof(BLSE_HostAPI, add_outfit) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, worn_outfit) == offsetof(BLSE_HostAPI, wear_outfit) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, list_outfits) == offsetof(BLSE_HostAPI, worn_outfit) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, set_player_model) == offsetof(BLSE_HostAPI, list_outfits) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, player_model) == offsetof(BLSE_HostAPI, set_player_model) + sizeof(void*));
    // 0.6.3: how the build was recognized, after the outfits.
    CHECK(offsetof(BLSE_HostAPI, build_edited) == offsetof(BLSE_HostAPI, player_model) + sizeof(void*));
    // C18b/C35: more animation choices and model animation events, after build_edited, at the end.
    CHECK(offsetof(BLSE_HostAPI, add_animation_filter_ex) == offsetof(BLSE_HostAPI, build_edited) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, set_anim_event_rule) == offsetof(BLSE_HostAPI, add_animation_filter_ex) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, add_anim_event_filter) == offsetof(BLSE_HostAPI, set_anim_event_rule) + sizeof(void*));
    // (phase 2a: the scene functions follow; test_scenes checks them and the structure's end)
    CHECK(sizeof(BLSE_AnimEvent) == 84 && offsetof(BLSE_AnimEvent, options) == 20 && offsetof(BLSE_AnimEvent, layer) == 16);
    CHECK(BLSE_ANIM_PICK_ACTIVITY == (1u << pick_activity) && BLSE_ANIM_PICK_GESTURE == (1u << pick_gesture) &&
          BLSE_ANIM_PICK_MELEE == (1u << pick_melee) && BLSE_ANIM_PICK_KNOCKBACK == (1u << pick_knockback) &&
          BLSE_ANIM_PICK_PLAYER == (1u << pick_player) && BLSE_ANIM_PICK_ALL == pick_all);
    CHECK(std::strcmp(BLSE_MSG_ANIM_EVENT, "blse.anim_event") == 0);
    {
        // C18b: the player is matched only by its classname, name or handle; "*" and "model:" are NPCs'.
        std::vector<AnimationRule> r(3);
        r[0].who = "*"; r[0].activity = 1;
        r[1].who = "model:character/pc/"; r[1].activity = 1;
        r[2].who = "player"; r[2].activity = 2;
        const char* pc = "models/character/pc/male/brujah/armor0/brujah_m_0.mdl";
        CHECK(match_animation_rule(r, 1, 1, 1, "player", "", pc, true) == nullptr && match_animation_rule(r, 1, 1, 1, "player", "", pc) == &r[0]);
        CHECK(match_animation_rule(r, 2, 2, 1, "PLAYER", "", pc, true) == &r[2] && match_animation_rule(r, 7, 2, 1, "player", "", pc, true) == &r[2]);
        r[0].who = "model:CHARACTER\\PC";
        CHECK(match_animation_rule(r, 1, 1, 1, "npc_VHuman", "", pc) == &r[0] && match_animation_rule(r, 1, 1, 1, "player", "", pc, true) == nullptr);
        CHECK(animation_who_matches("*", 5, "player", "", pc, true, true) && !animation_who_matches("*", 5, "player", "", pc, true, false) &&
              animation_who_matches("#5", 5, "player", "", pc, true, false) && animation_who_matches("model:pc/male", 5, "player", "", pc, true, true) &&
              !animation_who_matches("model:", 5, "x", "", pc, false, true) && animation_who_matches("Bob", 6, "x", "bob", nullptr, false, false) &&
              !animation_who_matches("Bob", 6, "x", "", nullptr, false, false));
        CHECK(player_melee_choice(true, 0) && player_melee_choice(true, 42) &&
              !player_melee_choice(true, -1) && !player_melee_choice(false, 42) && !player_melee_choice(false, -1));
        CHECK(accept_filter_choice(3, 7, 10) == 3 && accept_filter_choice(-1, 7, 10) == 7 && accept_filter_choice(10, 7, 10) == 7 &&
              accept_filter_choice(0, 7, 0) == 7);
        CHECK(std::strcmp(animation_pick_name(pick_melee), "melee") == 0 && std::strcmp(animation_pick_name(pick_player), "player") == 0 &&
              *animation_pick_name(pick_kinds) == 0 && *animation_pick_name(-1) == 0);

        // C36: the first-person kind. Kinds 0-4 keep their numbers; the old ALL (0x1f) excludes it.
        CHECK(pick_viewmodel == 5 && pick_kinds == 6 && BLSE_ANIM_PICK_VIEWMODEL == (1u << pick_viewmodel) && BLSE_ANIM_PICK_VIEWMODEL == 0x20u &&
              BLSE_ANIM_PICK_ALL == 0x3fu && pick_before_viewmodel == 0x1fu && (0x1fu & BLSE_ANIM_PICK_VIEWMODEL) == 0 &&
              std::strcmp(animation_pick_name(pick_viewmodel), "viewmodel") == 0);
        CHECK(viewmodel_who_channel("viewmodel") == 0 && viewmodel_who_channel("ViewModel:item_w_colt_anaconda") == 0 &&
              viewmodel_who_channel("viewmodel:") == 0 && viewmodel_who_channel("hands") == 1 && viewmodel_who_channel("HANDS:brujah") == 1 &&
              viewmodel_who_channel("viewmodels") == -1 && viewmodel_who_channel("handsome") == -1 && viewmodel_who_channel("*") == -1 &&
              viewmodel_who_channel("model:viewmodel") == -1 && viewmodel_who_channel("#5") == -1 && viewmodel_who_channel("player") == -1);
        {
            const char* vpistol = "weapons/V_Pistol.mdl";
            const char* hands_mdl = "models/weapons/hands/Brujah_Hands.mdl";
            CHECK(viewmodel_who_matches("viewmodel", 0, "item_w_colt_anaconda", vpistol) &&
                  viewmodel_who_matches("viewmodel:ITEM_W_COLT_ANACONDA", 0, "item_w_colt_anaconda", vpistol) &&
                  viewmodel_who_matches("viewmodel:v_pistol", 0, "item_w_colt_anaconda", vpistol) &&
                  viewmodel_who_matches("viewmodel:weapons\\v_pistol", 0, "x", vpistol) &&
                  !viewmodel_who_matches("viewmodel:item_w_baseball_bat", 0, "item_w_colt_anaconda", vpistol) &&
                  !viewmodel_who_matches("viewmodel:", 0, "item_w_colt_anaconda", vpistol) &&
                  !viewmodel_who_matches("viewmodel", 1, "viewmodel", hands_mdl) && !viewmodel_who_matches("hands", 0, "item_w_x", vpistol) &&
                  viewmodel_who_matches("hands", 1, "viewmodel", hands_mdl) && viewmodel_who_matches("hands:brujah", 1, "viewmodel", hands_mdl) &&
                  !viewmodel_who_matches("hands:viewmodel", 1, "viewmodel", hands_mdl) && !viewmodel_who_matches("hands:gangrel", 1, "viewmodel", hands_mdl) &&
                  !viewmodel_who_matches("*", 0, "x", vpistol) && !viewmodel_who_matches("item_w_colt_anaconda", 0, "item_w_colt_anaconda", vpistol));
            // A plain 'hands' rule also changes other weapons' hands; 'hands:<text>' can
            // name the weapon the hands hold (classname, or text in its model path).
            const char* shared = "models/hands/male/shared/v_shared_male_hands.mdl";
            const char* v38 = "models/weapons/thirtyeight/v_thirtyeight.mdl";
            CHECK(viewmodel_who_matches("hands:item_w_thirtyeight", 1, "viewmodel", shared, "item_w_thirtyeight", v38) &&
                  viewmodel_who_matches("hands:v_thirtyeight", 1, "viewmodel", shared, "item_w_thirtyeight", v38) &&
                  viewmodel_who_matches("hands:v_shared", 1, "viewmodel", shared, "item_w_thirtyeight", v38) &&
                  !viewmodel_who_matches("hands:item_w_thirtyeight", 1, "viewmodel", shared, "item_w_flamethrower", "models/weapons/v_flame.mdl") &&
                  !viewmodel_who_matches("hands:item_w_thirtyeight", 1, "viewmodel", shared) &&
                  !viewmodel_who_matches("viewmodel:item_w_thirtyeight", 0, "item_w_flamethrower", "v_flame.mdl", "item_w_thirtyeight", v38) &&
                  viewmodel_who_matches("hands", 1, "viewmodel", shared, "item_w_flamethrower", "v_flame.mdl"));
            // Kind 5 sees only the first-person forms; the old forms never match there.
            std::vector<AnimationRule> vr(7);
            vr[0].who = "*"; vr[1].who = "#5"; vr[2].who = "model:weapons"; vr[3].who = "item_w_colt_anaconda"; vr[4].who = "viewmodel";
            vr[5].who = "hands:brujah"; vr[6].who = "player";
            for (auto& r : vr) r.activity = 188;
            CHECK(match_viewmodel_rule(vr, 0, 188, 188, "item_w_colt_anaconda", vpistol) == &vr[4] &&
                  match_viewmodel_rule(vr, 1, 188, 300, "viewmodel", hands_mdl) == &vr[5] &&
                  match_viewmodel_rule(vr, 1, 7, 188, "viewmodel", hands_mdl) == &vr[5] && // the hands activity is the translated one
                  match_viewmodel_rule(vr, 0, 189, 189, "item_w_colt_anaconda", vpistol) == nullptr);
            std::vector<AnimationRule> old(vr.begin(), vr.begin() + 4);
            old.push_back(vr[6]);
            CHECK(match_viewmodel_rule(old, 0, 188, 188, "item_w_colt_anaconda", vpistol) == nullptr &&
                  match_viewmodel_rule(old, 1, 188, 188, "viewmodel", hands_mdl) == nullptr);
            // Kinds 0-4 keep reading "viewmodel" and "hands" as a classname or name, as before C36.
            std::vector<AnimationRule> npc(3);
            npc[0].who = "viewmodel"; npc[1].who = "hands"; npc[2].who = "viewmodel:x";
            for (auto& r : npc) r.activity = 1;
            CHECK(match_animation_rule(npc, 1, 1, 9, "viewmodel", "", "x.mdl") == &npc[0] &&
                  match_animation_rule(npc, 1, 1, 9, "npc_VHuman", "Hands", "x.mdl") == &npc[1] &&
                  match_animation_rule(npc, 1, 1, 9, "npc_VHuman", "bob", "models/viewmodel/x.mdl") == nullptr);
            // Pairing: equal list lengths take the weapon's position, else the hands pick on their own.
            CHECK(viewmodel_paired_index(3, 1, 3) == 1 && viewmodel_paired_index(3, 1, 2) == -1 && viewmodel_paired_index(0, -1, 3) == -1 &&
                  viewmodel_paired_index(2, 5, 2) == -1 && viewmodel_paired_index(1, 0, 1) == 0 && viewmodel_paired_index(2, -1, 2) == -1);
            // The 11-bit network field and the model's own count.
            CHECK(viewmodel_accept_choice(2047, 7, 3000) == 2047 && viewmodel_accept_choice(2048, 7, 3000) == 7 &&
                  viewmodel_accept_choice(5, 7, 4) == 7 && viewmodel_accept_choice(-1, 7, 10) == 7 && viewmodel_accept_choice(3, -1, 10) == 3 &&
                  viewmodel_accept_choice(0, -1, 0) == -1 && max_viewmodel_sequences == 2048);
            // The two SendWeaponAnim sites (analyzed build): windows, calls and redirection.
            const std::uint32_t targets[2] = {0x125c1, 0x6a4b}, calls[2] = {0x253491, 0x2536a8};
            for (int ch = 0; ch < 2; ++ch) {
                const CallSite& vs = viewmodel_call_site(ch);
                CHECK(vs.patch_size == 5 && call_site_target(vs) == targets[ch] && vs.window + vs.call_at == calls[ch] && vs.size <= 128);
                std::vector<unsigned char> win(vs.bytes, vs.bytes + vs.size);
                const std::uintptr_t wat = 0x10000000 + vs.window, wdetour = 0x30000000;
                CHECK(compare_call_site(win.data(), wat, vs, wdetour) == SiteState::original);
                const std::int32_t wrel = static_cast<std::int32_t>(wdetour - (wat + vs.call_at + 5));
                std::memcpy(win.data() + vs.call_at + 1, &wrel, 4);
                CHECK(compare_call_site(win.data(), wat, vs, wdetour) == SiteState::ours);
                win[0] ^= 0xff; // another build or mod: refused
                CHECK(compare_call_site(win.data(), wat, vs, wdetour) == SiteState::differs);
            }
            CHECK(viewmodel_call_site(0).bytes[0] == 0x5F && viewmodel_call_site(1).bytes[0] == 0x55);
            // Without the game: no request is accepted and no view models are found.
            std::uint32_t w = 0, v = 0, h = 0;
            CHECK(!viewmodel_entities(w, v, h) && w == no_viewmodel_entity && v == no_viewmodel_entity && h == no_viewmodel_entity);
            CHECK(!report_viewmodel_picks(python_owner, true) && !(animation_picks_installed() & BLSE_ANIM_PICK_VIEWMODEL));
            CHECK(report_viewmodel_picks(python_owner, false));
        }

        // Call sites: every byte but the call's own must match; the call is the game's or ours.
        const unsigned char site[8] = {0x6A, 0xFF, 0x57, 0xE8, 0x10, 0x00, 0x00, 0x00};
        const CallSite cs = {"test", 0x1000, site, sizeof(site), 3, 5};
        CHECK(call_site_target(cs) == 0x1000 + 3 + 5 + 0x10);
        unsigned char code[8];
        std::memcpy(code, site, 8);
        const std::uintptr_t at = 0x20000000, detour = 0x30000000;
        CHECK(compare_call_site(code, at, cs, detour) == SiteState::original);
        const std::int32_t rel = static_cast<std::int32_t>(detour - (at + 3 + 5));
        code[3] = 0xE8;
        std::memcpy(code + 4, &rel, 4);
        CHECK(compare_call_site(code, at, cs, detour) == SiteState::ours && compare_call_site(code, at, cs, detour + 1) == SiteState::differs);
        code[2] = 0x56; // another instruction before the call: another build
        CHECK(compare_call_site(code, at, cs, detour) == SiteState::differs);
        // An indirect call (FF 92 disp32) becomes a rel32 call and a nop.
        const unsigned char vcall[8] = {0x50, 0x8B, 0x11, 0xFF, 0x92, 0x0C, 0x04, 0x00};
        const unsigned char vcall_full[9] = {0x50, 0x8B, 0x11, 0xFF, 0x92, 0x0C, 0x04, 0x00, 0x00};
        const CallSite vs = {"test", 0x2000, vcall_full, sizeof(vcall_full), 3, 6};
        unsigned char vcode[9];
        std::memcpy(vcode, vcall_full, 9);
        CHECK(compare_call_site(vcode, at, vs, detour) == SiteState::original && call_site_target(vs) == 0 && vcall[0] == 0x50);
        const std::int32_t vrel = static_cast<std::int32_t>(detour - (at + 3 + 5));
        vcode[3] = 0xE8;
        std::memcpy(vcode + 4, &vrel, 4);
        vcode[8] = 0x90;
        CHECK(compare_call_site(vcode, at, vs, detour) == SiteState::ours);
        vcode[8] = 0x00;
        CHECK(compare_call_site(vcode, at, vs, detour) == SiteState::differs);
        const CallSite bad = {"test", 0x2000, vcall_full, sizeof(vcall_full), 5, 6};
        CHECK(compare_call_site(vcall_full, at, bad, detour) == SiteState::differs && compare_call_site(nullptr, at, vs, detour) == SiteState::differs);

        // C35: event actions.
        AnimEventAction a;
        CHECK(parse_anim_event_action("block", a) && a.block && parse_anim_event_action("  BLOCK", a) && a.block);
        CHECK(parse_anim_event_action("2051", a) && !a.block && a.event == 2051 && !a.set_options);
        CHECK(parse_anim_event_action("1004 ambience/x.wav", a) && a.event == 1004 && a.set_options && a.options == "ambience/x.wav");
        CHECK(parse_anim_event_action("* Bip01 Head", a) && a.event == -1 && a.set_options && a.options == "Bip01 Head");
        CHECK(!parse_anim_event_action("*", a) && !parse_anim_event_action("", a) && !parse_anim_event_action(nullptr, a) &&
              !parse_anim_event_action("x", a) && !parse_anim_event_action("12x", a) && !parse_anim_event_action("1000000", a) &&
              !parse_anim_event_action("12 ", a) && !parse_anim_event_action(("1 " + std::string(64, 'a')).c_str(), a) &&
              parse_anim_event_action(("1 " + std::string(63, 'a')).c_str(), a));
        CHECK(parse_anim_event_action("* a b", a) && describe_anim_event_action(a) == "* a b" && parse_anim_event_action("7", a) &&
              describe_anim_event_action(a) == "7" && parse_anim_event_action("block", a) && describe_anim_event_action(a) == "block");
        int ev = 2050;
        std::string opt = "x";
        CHECK(parse_anim_event_action("2052", a) && apply_anim_event_action(a, ev, opt) && ev == 2052 && opt == "x");
        CHECK(parse_anim_event_action("* y", a) && apply_anim_event_action(a, ev, opt) && ev == 2052 && opt == "y");
        CHECK(parse_anim_event_action("block", a) && !apply_anim_event_action(a, ev, opt));
        std::vector<AnimEventRule> er(2);
        er[0].who = "npc_VHuman"; er[0].event = 2050;
        er[1].who = "*"; er[1].event = 2050;
        CHECK(match_anim_event_rule(er, 2050, 3, "NPC_VHUMAN", "", "x.mdl", false) == &er[0] &&
              match_anim_event_rule(er, 2050, 1, "player", "", "x.mdl", true) == &er[1] && match_anim_event_rule(er, 2051, 3, "npc_VHuman", "", "", false) == nullptr);
        // Without the game nothing is hooked and everything refuses.
        CHECK(!set_anim_event_rule(python_owner, "*", 2050, "block") && anim_event_rules().empty() && !anim_events_installed() &&
              !add_animation_filter_ex(python_owner, [](void*, std::uint32_t, int, int, int s, int) { return s; }, nullptr, pick_all) &&
              animation_picks_installed() == 0);
        anim_events_tick();
        anim_events_remove_owner(python_owner);
    }
    {
        // b0.5.49: clan rules while a character is made; the later rule for a clan wins.
        std::vector<ChargenClanRule> rules(3);
        rules[0].owner = 1; rules[0].clan = "Brujah"; rules[0].replacement = "Gangrel";
        rules[1].owner = 2; rules[1].clan = "brujah"; rules[1].replacement = "Toreador";
        rules[2].owner = 2; rules[2].clan = "Malkavian"; rules[2].block = true;
        CHECK(apply_chargen_clan_rules(rules, "BRUJAH") == "Toreador" && apply_chargen_clan_rules(rules, "Malkavian") == "-" &&
              apply_chargen_clan_rules(rules, "Ventrue").empty());
        CHECK(apply_chargen_clan_rules(rules, "Player_Brujah") == "Toreador" && apply_chargen_clan_rules(rules, "Player_Malkavian") == "-" &&
              clan_name_matches("player_brujah", "Player_Brujah") && !clan_name_matches("Bru", "Player_Brujah") && !clan_name_matches("", "x"));
        CHECK(clan_step(3, 2, 7) == 1 && clan_step(1, 2, 7) == -1 && clan_step(0, 6, 7) == 1 && clan_step(6, 0, 7) == -1 &&
              clan_step(4, 2, 7) == 0 && clan_step(3, -1, 7) == 0);
        // Shared schedules: the name table's index 43 (SCHED_DIE_RAGDOLL) is number 44, index 44
        // (SCHED_WAIT_FOR_SCRIPT) number 45; only the base schedules (indexes 0..66) are used.
        CHECK(shared_schedule_number(0) == 0 && shared_schedule_number(2) == 2 && shared_schedule_number(3) == 4 &&
              shared_schedule_number(43) == 44 && shared_schedule_number(44) == 45 && shared_schedule_number(66) == 67 &&
              shared_schedule_number(67) == -1 && shared_schedule_number(-1) == -1);
        CHECK(set_chargen_clan_rule(7, "Brujah", "Gangrel") && set_chargen_clan_rule(7, "Nosferatu", nullptr) &&
              set_chargen_clan_rule(7, "Brujah", "") && !set_chargen_clan_rule(7, "", "Gangrel") && !set_chargen_clan_rule(7, nullptr, nullptr));
        chargen_remove_owner(7);
    }
    {
        // Audit b0.5.49 (appearance/chargen): the sheet keeps its creating mode after Cancel, so no
        // creation starts in a game loaded from a save; a fresh map start (New Game, the menu, `map`)
        // allows it again, a level change keeps what the game was.
        CHECK(chargen_game_from_save(false, true, false) && chargen_game_from_save(true, false, true) &&
              !chargen_game_from_save(false, false, true) && !chargen_game_from_save(true, false, false));
        CHECK(chargen_may_start(1, false, false) && !chargen_may_start(1, false, true) && !chargen_may_start(0, false, false) &&
              !chargen_may_start(1, true, false));
        // Arrows counted in the ring of player clans: the wrap from the last to the first is one step.
        CHECK(clan_step(0, 6, 7) == 1 && clan_step(6, 0, 7) == -1 && clan_step(0, 1, 2) == 0);
        const std::size_t r = chargen_rule_count();
        CHECK(set_chargen_clan_rule(9, "Brujah", nullptr) && set_chargen_clan_rule(9, "brujah", "Gangrel") && chargen_rule_count() == r + 1);
        chargen_remove_owner(9);
        CHECK(chargen_rule_count() == r);
    }
    CHECK(std::strcmp(BLSE_MSG_ANIM_STARTED, "blse.anim_started") == 0 && std::strcmp(BLSE_MSG_ANIM_ENDED, "blse.anim_ended") == 0);
}

// C33: menu sounds' rules (matching, conflicts, owners) and the plugin table; nothing is attached
// without the game.
static void test_menu_sounds() {
    std::printf("[menu sounds: rules, conflicts, owners]\n");
    // The plugin table: the menu sounds block ends it.
    CHECK(offsetof(BLSE_HostAPI, set_button_sound) == offsetof(BLSE_HostAPI, add_chargen_clan_filter) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, clear_button_sounds) == offsetof(BLSE_HostAPI, set_button_sound) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, play_ui_sound) == offsetof(BLSE_HostAPI, clear_button_sounds) + sizeof(void*));
    CHECK(std::strcmp(BLSE_MSG_MENU_HOVER, "blse.menu_hover") == 0);

    // Kinds.
    ButtonEvent e = ButtonEvent::click;
    CHECK(button_event_from_name("HOVER", e) && e == ButtonEvent::hover && button_event_from_name("leave", e) && e == ButtonEvent::leave &&
          button_event_from_name("press", e) && e == ButtonEvent::press && button_event_from_name("click", e) && e == ButtonEvent::click);
    CHECK(!button_event_from_name("release", e) && !button_event_from_name("", e) && !button_event_from_name(nullptr, e));
    CHECK(std::strcmp(button_event_name(ButtonEvent::hover), "hover") == 0 && std::strcmp(button_event_name(ButtonEvent::click), "click") == 0);

    // Button patterns: the whole path, or (without '/') the button's own name; '*' crosses '/'.
    CHECK(button_pattern_matches("Panel/LoadGame", "Panel/LoadGame") && button_pattern_matches("loadgame", "Panel/LoadGame") &&
          button_pattern_matches("Load*", "Panel/LoadGame") && button_pattern_matches("*", "a/b/c") && button_pattern_matches("Panel/*", "Panel/x/y") &&
          button_pattern_matches("#?", "Sheet/#3") && button_pattern_matches("Load????", "Panel/LoadGame"));
    CHECK(!button_pattern_matches("Panel", "Panel/LoadGame") && !button_pattern_matches("Other/LoadGame", "Panel/LoadGame") &&
          !button_pattern_matches("", "x") && !button_pattern_matches("Load", "Panel/LoadGame") && !button_pattern_matches("x/Load*", "Panel/LoadGame"));

    // Conflicts: an exact button beats a wildcard (whenever it was set); among equals the later wins.
    auto rule = [](Owner o, const char* screen, const char* button, ButtonEvent k, const char* file) {
        ButtonSoundRule r;
        r.owner = o; r.screen = screen; r.button = button; r.kind = k; r.file = file;
        return r;
    };
    std::vector<ButtonSoundRule> v;
    v.push_back(rule(1, "game_menu", "LoadGame", ButtonEvent::hover, "exact_early.wav"));
    v.push_back(rule(2, "*", "*", ButtonEvent::hover, "any.wav"));
    v.push_back(rule(2, "game_menu", "*", ButtonEvent::hover, "menu_any.wav"));
    v.push_back(rule(3, "game_menu", "*", ButtonEvent::click, "click.wav"));
    ButtonPlaces load = {{"game_menu", "Panel/LoadGame"}};
    ButtonPlaces quit = {{"game_menu", "Panel/Quit"}};
    ButtonPlaces opt = {{"options", "Sheet/OK"}};
    CHECK(best_button_sound(v, load, ButtonEvent::hover) == 0);    // exact, set first
    CHECK(best_button_sound(v, quit, ButtonEvent::hover) == 2);    // the later of two wildcards
    CHECK(best_button_sound(v, opt, ButtonEvent::hover) == 1);     // only '*' matches that screen
    CHECK(best_button_sound(v, load, ButtonEvent::click) == 3 && best_button_sound(v, opt, ButtonEvent::click) == -1);
    CHECK(best_button_sound(v, load, ButtonEvent::leave) == -1 && best_button_sound(v, ButtonPlaces(), ButtonEvent::hover) == -1);
    v.push_back(rule(4, "GAME_MENU", "panel/loadgame", ButtonEvent::hover, "exact_late.wav"));
    CHECK(best_button_sound(v, load, ButtonEvent::hover) == 4);    // two exact rules: the later
    v.push_back(rule(5, "game_menu", "Load*", ButtonEvent::hover, "wild_late.wav"));
    CHECK(best_button_sound(v, load, ButtonEvent::hover) == 4);    // a later wildcard does not beat it
    // A button in two open screens (the journal, a tab of the character screen): either place.
    ButtonPlaces tab = {{"journal", "List/Quest1"}, {"character", "Tabs/QuestLogPanel/List/Quest1"}};
    std::vector<ButtonSoundRule> w;
    w.push_back(rule(1, "character", "Quest*", ButtonEvent::press, "a.wav"));
    CHECK(best_button_sound(w, tab, ButtonEvent::press) == 0);

    // The stored rules: replaced (and made the latest) when set again, removed with '', per owner.
    const Owner a = 9001, b = 9002;
    CHECK(!button_sounds_exist() && button_sounds().empty());
    const unsigned g = button_sounds_generation();
    CHECK(set_button_sound(a, "game_menu", "*", "hover", "a1.wav", 0.5f, 100) && button_sounds_exist() && button_sounds_generation() != g);
    CHECK(set_button_sound(b, "game_menu", "*", "hover", "b1.wav", 2.0f, 999));
    std::string file;
    float volume = 0;
    int pitch = 0;
    CHECK(button_sound_for(quit, ButtonEvent::hover, file, volume, pitch) && file == "b1.wav" && volume == 1.0f && pitch == 255);
    CHECK(set_button_sound(a, "GAME_MENU", "*", "hover", "a2.wav", -1.0f, 0)); // a's rule again: now the latest
    CHECK(button_sound_for(quit, ButtonEvent::hover, file, volume, pitch) && file == "a2.wav" && volume == 0.0f && pitch == 1);
    CHECK(button_sounds().size() == 2 && button_sounds("game_menu").size() == 2 && button_sounds("options").empty());
    CHECK(button_screen_named("game_menu") && !button_screen_named("options") && !button_screen_named(nullptr));
    CHECK(button_named(quit) && !button_named(opt));
    CHECK(set_button_sound(a, "game_menu", "*", "hover", "", 1.0f, 100) && button_sounds().size() == 1); // '' removes
    CHECK(button_sound_for(quit, ButtonEvent::hover, file, volume, pitch) && file == "b1.wav");
    CHECK(!set_button_sound(a, "", "*", "hover", "x.wav", 1, 100) && !set_button_sound(a, "s", "", "hover", "x.wav", 1, 100) &&
          !set_button_sound(a, "s", "b", "release", "x.wav", 1, 100) && !set_button_sound(a, "s", "b", "hover", nullptr, 1, 100) &&
          !set_button_sound(a, nullptr, "b", "hover", "x.wav", 1, 100) && !set_button_sound(a, "s", "b", "hover", std::string(300, 'x').c_str(), 1, 100) &&
          !set_button_sound(a, std::string(256, 's').c_str(), "b", "hover", "x.wav", 1, 100));
    CHECK(set_button_sound(a, "options", "OK", "click", "ok.wav", 1, 100) && button_sounds().size() == 2);
    {
        float nan = std::numeric_limits<float>::quiet_NaN();
        CHECK(set_button_sound(a, "options", "Cancel", "click", "c.wav", nan, 100));
        const auto all = button_sounds();
        CHECK(all.size() == 3 && all.back().volume == 0.0f && all.back().owner == a && all.back().kind == ButtonEvent::click);
    }
    clear_button_sounds(a);
    CHECK(button_sounds().size() == 1 && button_sounds()[0].owner == b);
    clear_button_sounds(b);
    CHECK(!button_sounds_exist() && button_sounds().empty() && !button_sound_for(quit, ButtonEvent::hover, file, volume, pitch));
    // At most 512 rules.
    int stored = 0;
    for (int i = 0; i < 512; ++i) stored += set_button_sound(a, "s", ("b" + std::to_string(i)).c_str(), "hover", "x.wav", 1, 100) ? 1 : 0;
    CHECK(stored == 512);
    CHECK(!set_button_sound(a, "s", "one_more", "hover", "x.wav", 1, 100) && button_sounds().size() == 512);
    CHECK(set_button_sound(a, "s", "b0", "hover", "y.wav", 1, 100)); // replacing one still works at the limit
    clear_button_sounds(a);
    CHECK(button_sounds().empty());

    // Without the game: no sound, no swaps.
    CHECK(!play_ui_sound("interface/mm_click_on.wav", 1.0f, 100, 0) && !ui_sound_uses_ambient());

    // audit2: the Python functions (argument forms, the list, None removes, gone at an engine restart).
    fake::reset();
    py::Api api = fake::api();
    MessageBus pybus;
    {
        PythonModule mod(api, pybus, {"b0.5.49", nullptr}, count_log);
        CHECK(mod.install());
        CHECK(set_button_sound(b, "options", "*", "click", "other.wav", 1, 100)); // another mod's rule
        Object* r = fake::call("set_button_sound", {fake::str("game_menu"), fake::str("BTN_*"), fake::str("hover"), fake::str("ui/h.wav")});
        CHECK(as_int(r) == 1); py::decref(r);
        r = fake::call("set_button_sound", {fake::str("game_menu"), fake::str("Quit"), fake::str("click"), fake::str("ui/q.wav"), fake::real(0.25), fake::integer(90)});
        CHECK(as_int(r) == 1); py::decref(r);
        r = fake::call("set_button_sound", {fake::str("game_menu"), fake::str("Quit"), fake::str("release"), fake::str("ui/q.wav")});
        CHECK(as_int(r) == 0); py::decref(r); // not a kind
        r = fake::call("button_sounds", {});
        CHECK(r && fake::as(r)->items.size() == 3);
        if (r && fake::as(r)->items.size() == 3) {
            const auto* other = fake::as(fake::as(r)->items[0]);
            const auto* quit_rule = fake::as(fake::as(r)->items[2]);
            CHECK(other->items.size() == 7 && fake::as(other->items[6])->i == 0 && fake::as(other->items[3])->s == "other.wav");
            CHECK(quit_rule->items.size() == 7 && fake::as(quit_rule->items[0])->s == "game_menu" && fake::as(quit_rule->items[1])->s == "Quit" &&
                  fake::as(quit_rule->items[2])->s == "click" && fake::as(quit_rule->items[4])->f == 0.25 && fake::as(quit_rule->items[5])->i == 90 &&
                  fake::as(quit_rule->items[6])->i == 1);
        }
        py::decref(r);
        r = fake::call("button_sounds", {fake::str("options")});
        CHECK(r && fake::as(r)->items.size() == 1); py::decref(r);
        r = fake::call("set_button_sound", {fake::str("game_menu"), fake::str("Quit"), fake::str("click"), &fake::none_obj});
        CHECK(as_int(r) == 1 && button_sounds().size() == 2); py::decref(r); // None removes
        r = fake::call("play_ui_sound", {fake::str("ui/q.wav")});
        CHECK(as_int(r) == 0); py::decref(r); // no game
        fake::modules.clear(); // the game drops sys.modules at an engine restart
        CHECK(mod.reinstall_after_restart() && button_sounds().size() == 1 && button_sounds()[0].owner == b); // Python's rules go
    }
    clear_button_sounds(b);
    CHECK(button_sounds().empty());
}

// C32: a small synthetic version 2531 studio file: 3 bones, 2 own sequences, `includes` include
// entries (each with its bone table), strings at the end.
namespace {
void put_i32(std::vector<unsigned char>& f, std::size_t o, int v) { std::memcpy(&f[o], &v, 4); }
int get_i32(const std::vector<unsigned char>& f, std::size_t o) { int v; std::memcpy(&v, &f[o], 4); return v; }
std::size_t put_text(std::vector<unsigned char>& f, const char* text) {
    const std::size_t at = f.size();
    f.insert(f.end(), text, text + std::strlen(text) + 1);
    return at;
}
std::string text_at(const std::vector<unsigned char>& f, std::size_t at) { return reinterpret_cast<const char*>(&f[at]); }
std::vector<unsigned char> synthetic_model(int includes) {
    std::vector<unsigned char> f(0x19c, 0);
    std::memcpy(&f[0], "IDST", 4);
    put_i32(f, 4, 2531);
    put_i32(f, 8, 0x12345678); // checksum
    std::memcpy(&f[0xc], "character/test/test.mdl", 24);
    put_i32(f, 0xf0, 3);
    const std::size_t seqs = f.size();
    f.resize(seqs + 2 * 0x2fc, 0);
    const std::size_t inc = f.size();
    f.resize(inc + static_cast<std::size_t>(includes) * 0x74, 0);
    const std::size_t tables = f.size();
    f.resize(tables + static_cast<std::size_t>(includes) * 3 * 0x38, 0x11);
    const char* names[2] = {"Idle", "Walk"};
    const std::size_t act = put_text(f, "ACT_IDLE");
    for (int k = 0; k < 2; ++k) {
        const std::size_t d = seqs + static_cast<std::size_t>(k) * 0x2fc;
        const std::size_t n = put_text(f, names[k]);
        put_i32(f, d, static_cast<int>(n - d));
        put_i32(f, d + 4, static_cast<int>(act - d));
        put_i32(f, d + 0xc, 5);
        put_i32(f, d + 0x10, 1);
    }
    for (int k = 0; k < includes; ++k) {
        const std::size_t e = inc + static_cast<std::size_t>(k) * 0x74;
        const std::size_t p = put_text(f, k == 0 ? "models/character/shared/male/npc_allsequences.mdl" : "models/character/shared/male/frenzy.mdl");
        put_i32(f, e, static_cast<int>(p - e));
        put_i32(f, e + 8, 0x7fffffff);
        put_i32(f, e + 0x10, static_cast<int>(tables + static_cast<std::size_t>(k) * 3 * 0x38 - e));
        for (std::size_t j = 0x14; j < 0x74; ++j) f[e + j] = 0xff;
    }
    while (f.size() % 4) f.push_back(0);
    put_i32(f, 0x110, 2);
    put_i32(f, 0x114, static_cast<int>(seqs));
    put_i32(f, 0x194, includes);
    put_i32(f, 0x198, includes ? static_cast<int>(inc) : 0);
    put_i32(f, 0x8c, static_cast<int>(f.size()));
    return f;
}
std::string* model_anims_sink = nullptr;
}

// New item classes from mods (docs/content/new-items.md): the pure parts and the registry.
void test_item_classes() {
    std::string n;
    CHECK(valid_item_class_name("item_w_MyMod_Sword", n) && n == "item_w_mymod_sword");
    CHECK(!valid_item_class_name("item_", n) && !valid_item_class_name("npc_sword", n) && !valid_item_class_name("item_w sword", n) &&
          !valid_item_class_name("item_w-sword", n) && !valid_item_class_name(nullptr, n) && n.empty());
    CHECK(valid_item_class_name(std::string("item_" + std::string(58, 'a')).c_str(), n) &&
          !valid_item_class_name(std::string("item_" + std::string(59, 'a')).c_str(), n));
    // The katana's create function as vampire.dll has it (rva 0x3e62d0).
    const unsigned char katana[52] = {0x56, 0x68, 0x10, 0x09, 0x00, 0x00, 0xE8, 0xAE, 0x78, 0xC2, 0xFF, 0x8B, 0xF0, 0x83, 0xC4, 0x04, 0x85, 0xF6,
                                      0x74, 0x20, 0x8B, 0xCE, 0xE8, 0x71, 0x32, 0xC2, 0xFF, 0xC7, 0x06, 0xE4, 0x73, 0x4D, 0x10, 0x8B, 0x06, 0x68,
                                      0x68, 0x76, 0x58, 0x10, 0x8B, 0xCE, 0xFF, 0x90, 0xA8, 0x01, 0x00, 0x00, 0x8B, 0xC6, 0x5E, 0xC3};
    CreateShape c;
    CHECK(parse_create_function(katana, sizeof(katana), 0x103e62d0, c) && c.size == 0x910 && c.allocator == 0x1000db89 &&
          c.constructor == 0x1000955c && c.vtable == 0x104d73e4 && c.name == 0x10587668);
    unsigned char changed[52];
    std::memcpy(changed, katana, sizeof(changed));
    changed[44] = 0xAC; // another vtable slot than PostConstructor
    CHECK(!parse_create_function(changed, sizeof(changed), 0x103e62d0, c) && c.size == 0);
    CHECK(!parse_create_function(katana, 51, 0x103e62d0, c) && !parse_create_function(nullptr, 52, 0, c));
    std::memcpy(changed, katana, sizeof(changed));
    changed[2] = 0x10; changed[3] = 0x00; // size 0x10: no entity
    CHECK(!parse_create_function(changed, sizeof(changed), 0x103e62d0, c));
    // blse/items.txt
    std::vector<std::string> errors;
    const auto lines = parse_item_class_list("\xEF\xBB\xBF# new weapons\r\nitem_w_mymod_sword item_w_katana // a sword\r\n\r\n"
                                             "ITEM_G_MYMOD_PACK, item_g_bloodpack\nitem_w_x\nsword item_w_katana\nitem_w_aaa item_w_aaa\n"
                                             "item_w_bbb item_w_katana extra\n", errors);
    CHECK(lines.size() == 2 && lines[0].classname == "item_w_mymod_sword" && lines[0].template_class == "item_w_katana" &&
          lines[1].classname == "item_g_mymod_pack" && lines[1].template_class == "item_g_bloodpack");
    CHECK(errors.size() == 4 && errors[0].find("line 5:") == 0 && errors[1].find("line 6:") == 0 && errors[2].find("line 7:") == 0 &&
          errors[3].find("line 8:") == 0);
    // audit3: a template registered after the class that names it (resolved at init): followed to the
    // game's class, also over several steps; a loop ends on a registered name.
    {
        std::vector<ItemClassRegistration> regs(4);
        regs[0].classname = "item_w_a"; regs[0].template_class = "item_w_b";
        regs[1].classname = "item_w_b"; regs[1].template_class = "item_w_c";
        regs[2].classname = "item_w_c"; regs[2].template_class = "item_w_katana";
        regs[3].classname = "item_w_loop"; regs[3].template_class = "item_w_loop";
        CHECK(final_item_template(regs, "item_w_b") == "item_w_katana" && final_item_template(regs, "item_w_knife") == "item_w_knife" &&
              final_item_template(regs, "item_w_loop") == "item_w_loop");
    }
    // The registry before vampire.dll is known (tests): kept, checked at init.
    const std::size_t before = item_class_registrations().size();
    std::string why;
    CHECK(add_item_class(77, "item_w_test_blade", "item_w_katana", "test", &why) == 1);
    CHECK(add_item_class(77, "item_w_test_blade", "item_w_knife", "test2", &why) == 1); // the later registration wins
    CHECK(add_item_class(77, "item_w_test_axe", "item_w_test_blade", "test", &why) == 1 && item_class_template("item_w_test_axe") == "item_w_knife");
    CHECK(add_item_class(77, "sword", "item_w_katana", "test", &why) == 0 && !why.empty());
    CHECK(add_item_class(77, "item_w_test_c", "item_w_test_c", "test", &why) == 0);
    CHECK(item_class_registrations().size() == before + 2 && item_class_template("ITEM_W_TEST_BLADE") == "item_w_knife" &&
          item_class_template("item_w_nothing").empty());
    CHECK(item_classes_report().find("item_w_test_blade\titem_w_knife\ttest2\t0\n") != std::string::npos && !item_classes_available());
    std::string printed;
    static std::string* sink = nullptr;
    sink = &printed;
    item_classes_console([](const char* t) { *sink += t; });
    CHECK(printed.find("item_w_test_axe as item_w_knife (test), 0 created") != std::string::npos && printed.find("2 new item class(es)") != std::string::npos);
    item_classes_remove_owner(77);
    CHECK(item_class_registrations().size() == before);
    // A class from a mod folder's blse/items.txt (BLSE's own owner) stays when a script registers it
    // again and then goes away; a script's own class goes with it.
    CHECK(add_item_class(internal_owner, "item_w_test_mod", "item_w_katana", "mod test", &why) == 1);
    CHECK(add_item_class(python_owner, "item_w_test_mod", "item_w_knife", "python", &why) == 1);
    CHECK(add_item_class(python_owner, "item_w_test_script", "item_w_katana", "python", &why) == 1);
    item_classes_remove_owner(python_owner);
    CHECK(item_class_registrations().size() == before + 1 && item_class_template("item_w_test_mod") == "item_w_knife" &&
          item_class_template("item_w_test_script").empty());
    item_classes_remove_owner(internal_owner);
    CHECK(item_class_registrations().size() == before);
}

void test_model_anims() {
    // Paths: one spelling per model.
    std::string key;
    CHECK(normalize_model_path("Models\\Character\\Shared\\Male\\NPC_AllSequences.MDL", key) && key == "models/character/shared/male/npc_allsequences.mdl");
    CHECK(normalize_model_path("character/x.mdl", key) && key == "models/character/x.mdl");
    CHECK(normalize_model_path("./models//mymod/a.mdl", key) && key == "models/mymod/a.mdl");
    CHECK(!normalize_model_path("models/x.txt", key) && !normalize_model_path("../x.mdl", key) && !normalize_model_path("C:/x.mdl", key) &&
          !normalize_model_path("", key) && !normalize_model_path(nullptr, key) && !normalize_model_path(".mdl", key));
    CHECK(is_shared_folder("models/character/shared/female/frenzy.mdl") && !is_shared_folder("models/character/npc/x.mdl"));

    // The rewriter: two includes added, one sequence hidden.
    const std::vector<unsigned char> base = synthetic_model(1);
    std::vector<std::string> inc, names;
    CHECK(studio_includes(base.data(), base.size(), inc) && inc.size() == 1 && inc[0] == "models/character/shared/male/npc_allsequences.mdl");
    CHECK(studio_sequence_names(base.data(), base.size(), names) && names.size() == 2 && names[1] == "Walk");
    std::vector<unsigned char> out;
    std::vector<std::string> hidden;
    std::string error;
    const std::vector<std::string> add = {"models/mymod/a.mdl", "models/mymod/b.mdl"};
    CHECK(rewrite_studio_file(base.data(), base.size(), add, {"walk"}, out, &hidden, &error));
    const std::size_t old_len = base.size();
    CHECK(!out.empty() && static_cast<std::size_t>(get_i32(out, 0x8c)) == out.size() && out.size() % 4 == 0 && out.size() > old_len);
    CHECK(get_i32(out, 8) == 0x12345678 && get_i32(out, 4) == 2531 && get_i32(out, 0x194) == 3);
    const std::size_t array = static_cast<std::size_t>(get_i32(out, 0x198));
    CHECK(array >= old_len && array % 4 == 0 && array + 3 * 0x74 <= out.size());
    // The old entry, moved: its path and bone table are the same as before.
    const std::size_t old_entry = static_cast<std::size_t>(get_i32(base, 0x198));
    const std::size_t old_table = old_entry + get_i32(base, old_entry + 0x10);
    CHECK(text_at(out, array + get_i32(out, array)) == "models/character/shared/male/npc_allsequences.mdl" &&
          array + get_i32(out, array + 0x10) == old_table && get_i32(out, array + 8) == 0x7fffffff && out[array + 0x14] == 0xff);
    // The new entries: path, first sequence 0x7fffffff, count 0, -1 fill, a bone table each.
    std::size_t tables[2] = {};
    for (int k = 0; k < 2; ++k) {
        const std::size_t e = array + static_cast<std::size_t>(k + 1) * 0x74;
        CHECK(text_at(out, e + get_i32(out, e)) == add[static_cast<std::size_t>(k)]);
        CHECK(get_i32(out, e + 4) == 0 && get_i32(out, e + 8) == 0x7fffffff && get_i32(out, e + 0xc) == 0);
        bool filled = true;
        for (std::size_t j = 0x14; j < 0x74; ++j) filled = filled && out[e + j] == 0xff;
        CHECK(filled);
        tables[k] = e + static_cast<std::size_t>(get_i32(out, e + 0x10));
        CHECK(tables[k] >= array + 3 * 0x74 && tables[k] + 3 * 0x38 <= out.size());
        const unsigned char first[8] = {0xff, 0xff, 0, 0, 0xff, 0xff, 0xff, 0xff};
        bool record = true;
        for (int b = 0; b < 3; ++b) {
            const std::size_t r = tables[k] + static_cast<std::size_t>(b) * 0x38;
            record = record && std::memcmp(&out[r], first, 8) == 0;
            for (std::size_t j = 8; j < 0x38; ++j) record = record && out[r + j] == 0;
        }
        CHECK(record);
    }
    CHECK(tables[1] == tables[0] + 3 * 0x38);
    CHECK(studio_includes(out.data(), out.size(), inc) && inc.size() == 3 && inc[1] == add[0] && inc[2] == add[1]);
    // The hidden sequence: renamed, no activity, weight 0; the other one untouched.
    CHECK(hidden.size() == 1 && hidden[0] == "Walk");
    CHECK(studio_sequence_names(out.data(), out.size(), names) && names.size() == 2 && names[0] == "Idle" && names[1] == "Walk@orig");
    const std::size_t seq0 = static_cast<std::size_t>(get_i32(out, 0x114)), seq1 = seq0 + 0x2fc;
    CHECK(text_at(out, seq1 + get_i32(out, seq1 + 4)).empty() && get_i32(out, seq1 + 0xc) == -1 && get_i32(out, seq1 + 0x10) == 0);
    CHECK(text_at(out, seq0 + get_i32(out, seq0 + 4)) == "ACT_IDLE" && get_i32(out, seq0 + 0xc) == 5 && get_i32(out, seq0 + 0x10) == 1);
    // The rest of the original is unchanged.
    bool same = true;
    for (std::size_t i = 0; i < old_len; ++i) {
        const bool header_field = (i >= 0x8c && i < 0x90) || (i >= 0x194 && i < 0x19c);
        const bool walk_fields = i >= seq1 && i < seq1 + 0x14 && !(i >= seq1 + 8 && i < seq1 + 0xc);
        if (!header_field && !walk_fields) same = same && out[i] == base[i];
    }
    CHECK(same);
    // Hiding only (no includes added): the include table stays where it was.
    CHECK(rewrite_studio_file(base.data(), base.size(), {}, {"idle", "missing"}, out, &hidden, &error) && hidden.size() == 1 &&
          get_i32(out, 0x194) == 1 && get_i32(out, 0x198) == get_i32(base, 0x198));
    // A model without includes gets its first one; nothing to do leaves it alone; bad files are refused.
    const std::vector<unsigned char> bare = synthetic_model(0);
    CHECK(rewrite_studio_file(bare.data(), bare.size(), {"models/mymod/a.mdl"}, {}, out, nullptr, &error) &&
          studio_includes(out.data(), out.size(), inc) && inc.size() == 1 && inc[0] == "models/mymod/a.mdl");
    CHECK(!rewrite_studio_file(base.data(), base.size(), {}, {"nothing"}, out, &hidden, &error) && out.empty());
    std::vector<unsigned char> wrong = base;
    put_i32(wrong, 4, 2530);
    error.clear();
    CHECK(!rewrite_studio_file(wrong.data(), wrong.size(), add, {}, out, nullptr, &error) && !error.empty());
    wrong = base;
    put_i32(wrong, 0x194, 900);
    CHECK(!rewrite_studio_file(wrong.data(), wrong.size(), add, {}, out, nullptr, &error));
    CHECK(!rewrite_studio_file(base.data(), 0x100, add, {}, out, nullptr, &error));

    // Which registrations a model gets, in which order.
    const std::string shared = "models/character/shared/male/npc_allsequences.mdl", lacroix = "models/character/npc/lacroix.mdl";
    std::vector<ModelAnimRegistration> regs(6);
    const char* files[6] = {"models/m/a.mdl", "models/m/b.mdl", "models/m/c.mdl", "models/m/d.mdl", "models/m/a.mdl", "models/m/e.mdl"};
    const bool replace[6] = {false, true, true, true, false, false};
    const std::string targets[6] = {shared, lacroix, shared, shared, lacroix, "models/character/npc/other.mdl"};
    for (std::size_t k = 0; k < 6; ++k) {
        regs[k].target = targets[k];
        regs[k].file = files[k];
        regs[k].replace = replace[k];
        regs[k].order = static_cast<unsigned>(k + 1);
    }
    auto plan = plan_model_includes(lacroix, {shared}, false, regs);
    CHECK(plan.size() == 4 && plan[0]->file == "models/m/d.mdl" && plan[1]->file == "models/m/c.mdl" && plan[2]->file == "models/m/b.mdl" &&
          plan[3]->file == "models/m/a.mdl");
    CHECK(plan_model_includes(shared, {"models/character/shared/male/frenzy.mdl"}, true, regs).empty()); // never into an include
    plan = plan_model_includes("models/character/npc/bob.mdl", {shared, "models/m/c.mdl"}, false, regs); // c already included
    CHECK(plan.size() == 2 && plan[0]->file == "models/m/d.mdl" && plan[1]->file == "models/m/a.mdl");
    CHECK(plan_model_includes("models/character/npc/bob.mdl", {"models/x.mdl"}, false, regs).empty());
    // A replacer that applies whatever its target (the model's tree uses a file where it hides names).
    plan = plan_model_includes("models/character/pc/player.mdl", {"models/x.mdl"}, false, regs, {3});
    CHECK(plan.size() == 1 && plan[0]->file == "models/m/c.mdl");
    CHECK(plan_model_includes(shared, {}, true, regs, {3}).empty());

    // Include trees, read from the files: cycles and unknown files are fine.
    std::map<std::string, std::vector<std::string>> graph = {
        {"t", {"a", "b"}}, {"a", {"leaf"}}, {"b", {"leaf", "t"}}, {"pc", {"pcidles"}}, {"pcidles", {"b"}}};
    const IncludesOf of = [&graph](const std::string& m) -> const std::vector<std::string>* {
        const auto it = graph.find(m);
        return it == graph.end() ? nullptr : &it->second;
    };
    const std::set<std::string> tree = include_closure({"t"}, of);
    CHECK(tree.size() == 4 && tree.count("t") && tree.count("a") && tree.count("b") && tree.count("leaf"));
    const std::set<std::string> pc = include_closure({"pcidles"}, of);
    CHECK(pc.count("leaf") && pc.count("t") && !pc.count("pc") && include_closure({"unknown"}, of).size() == 1 && include_closure({"t"}, of, 2).size() == 2);

    // blse/animations.txt
    std::vector<std::string> errors;
    const auto lines = parse_animation_list("\xEF\xBB\xBF# comment\r\nmodels/a.mdl models/b.mdl\r\n\r\n\"models/with space.mdl\"\tmodels/c.mdl  REPLACE // note\n"
                                            "models/a.mdl\nmodels/a.mdl models/b.mdl sometimes\nmodels/a.mdl \"models/b.mdl\nx.mdl y.mdl add",
                                            errors);
    CHECK(lines.size() == 3 && lines[0].target == "models/a.mdl" && lines[0].file == "models/b.mdl" && !lines[0].replace &&
          lines[1].target == "models/with space.mdl" && lines[1].replace && lines[2].file == "y.mdl" && !lines[2].replace);
    CHECK(errors.size() == 3 && errors[0].find("line 5") == 0 && errors[1].find("line 6") == 0 && errors[2].find("line 7") == 0);

    // Registrations without the game: kept until the build is known; per owner.
    const std::size_t before = model_anim_registrations().size();
    CHECK(add_model_animations(77, "Models\\Character\\NPC\\Bob.mdl", "models/mymod/bob_anims.mdl", model_anims_replace, "test") == 1);
    CHECK(add_model_animations(77, "models/character/npc/bob.mdl", "models/mymod/bob_anims.mdl", 0, "test") == 1); // same pair: mode changed
    CHECK(add_model_animations(77, "bob.txt", "models/a.mdl", 0, "test") == 0 && add_model_animations(77, "models/a.mdl", "models/A.mdl", 0, "test") == 0);
    const auto now = model_anim_registrations();
    CHECK(now.size() == before + 1 && now.back().target == "models/character/npc/bob.mdl" && !now.back().replace && now.back().who == "test");
    const std::string report = model_anims_report("BOB");
    CHECK(report == "registered\tmodels/character/npc/bob.mdl\tmodels/mymod/bob_anims.mdl\tadd\ttest\n" && model_anims_report("nothing").empty());
    std::string printed;
    model_anims_sink = &printed;
    model_anims_console([](const char* t) { *model_anims_sink += t; }, "bob");
    CHECK(printed.find("bob_anims.mdl add test") != std::string::npos && printed.find("1 registration(s)") != std::string::npos);
    model_anims_remove_owner(77);
    CHECK(model_anim_registrations().size() == before && !model_anims_available());
    CHECK(BLSE_ANIMS_REPLACE == model_anims_replace);
    std::size_t seen = 1, files_read = 1;
    model_anims_counts(seen, files_read);
    CHECK(seen == 0 && files_read == 0); // audit2 (blse_debug): no model load without the game
    CHECK(menu_sound_copy_count() == 0);

    // After a load: sequence numbers past a model's end.
    CHECK(sequence_out_of_range(10, 10) && sequence_out_of_range(-1, 3) && !sequence_out_of_range(9, 10) && !sequence_out_of_range(50, -1) &&
          !sequence_out_of_range(50, 0));
}

void test_outfits() {
    // ids and model paths
    std::string s;
    CHECK(valid_outfit_id("Leather_Jacket2", s) && s == "leather_jacket2");
    CHECK(!valid_outfit_id("", s) && !valid_outfit_id("a b", s) && !valid_outfit_id("jacket-1", s) && !valid_outfit_id(nullptr, s) &&
          !valid_outfit_id(std::string(64, 'a').c_str(), s));
    CHECK(outfit_model_path(" Models\\Character\\PC\\Male\\Jacket.MDL ", s) && s == "Models/Character/PC/Male/Jacket.MDL");
    CHECK(outfit_model_path("character/pc/a.mdl", s) && s == "models/character/pc/a.mdl");
    CHECK(!outfit_model_path("models/a.txt", s) && !outfit_model_path("../a.mdl", s) && !outfit_model_path("c:/a.mdl", s) &&
          !outfit_model_path("", s) && !outfit_model_path("models/a\tb.mdl", s) && !outfit_model_path("models/" + std::string(130, 'a') + ".mdl", s));
    CHECK(same_model("models/Character/PC/x.mdl", "character\\pc\\X.MDL") && !same_model("models/a.mdl", "models/b.mdl") && !same_model("", ""));
    // fields
    OutfitDef d;
    std::string why;
    CHECK(parse_outfit_field(d, "male", "models/m.mdl", why) && d.male == "models/m.mdl");
    CHECK(parse_outfit_field(d, " Female ", " f.mdl ", why) && d.female == "models/f.mdl");
    CHECK(parse_outfit_field(d, "male.Nosferatu", "models/nos.mdl", why) && d.clan_male.size() == 1 && d.clan_male[0].first == "Nosferatu");
    CHECK(parse_outfit_field(d, "male.nosferatu", "models/nos2.mdl", why) && d.clan_male.size() == 1 && d.clan_male[0].second == "models/nos2.mdl");
    CHECK(parse_outfit_field(d, "skin", "2", why) && d.skin == 2);
    CHECK(!parse_outfit_field(d, "skin", "-1", why) && !parse_outfit_field(d, "skin", "x", why) && !parse_outfit_field(d, "skin", "1024", why) && d.skin == 2);
    CHECK(parse_outfit_field(d, "body.Hair", "1", why) && parse_outfit_field(d, "body.hair", "3", why) && d.body.size() == 1 && d.body[0].second == 3);
    CHECK(!parse_outfit_field(d, "body", "1", why) && !parse_outfit_field(d, "body.x", "256", why));
    CHECK(parse_outfit_field(d, "material.models/character/pc/male/jacket", "models/mymod/jacket_red", why) && d.materials.size() == 1);
    CHECK(parse_outfit_field(d, "material.hat", "", why) && d.materials.size() == 2 && d.materials[1].second.empty());
    CHECK(parse_outfit_field(d, "name", "Leather jacket", why) && d.name == "Leather jacket");
    CHECK(!parse_outfit_field(d, "colour", "red", why) && why.find("unknown key") != std::string::npos);
    CHECK(!parse_outfit_field(d, "male", "jacket.txt", why) && d.male == "models/m.mdl");
    // the model for a clan and gender
    CHECK(outfit_model_for(d, "Player_Nosferatu", true) == "models/nos2.mdl" && outfit_model_for(d, "Nosferatu", true) == "models/nos2.mdl");
    CHECK(outfit_model_for(d, "Player_Brujah", true) == "models/m.mdl" && outfit_model_for(d, "Player_Nosferatu", false) == "models/f.mdl");
    OutfitDef only;
    only.id = "only";
    CHECK(!outfit_is_complete(only, why));
    only.female = "models/f.mdl";
    CHECK(outfit_is_complete(only, why) && outfit_model_for(only, "Player_Brujah", true).empty());
    // blse/outfits.txt
    std::vector<std::string> errors;
    const auto defs = parse_outfit_file("\xEF\xBB\xBF; a store\r\nstray = 1\r\n[Leather_Jacket]\r\nname = \"Leather jacket\"\r\nmale = models/a/m.mdl\r\n"
                                        "female = models/a/f.mdl\r\nskin = 1\r\nbody.hair = 2\r\n\r\n[bad id!]\r\nmale = models/x.mdl\r\n"
                                        "[nomodel]\r\nskin = 1\r\n[partly]\r\nmale = models/p.mdl\r\ncolor = red\r\n", errors);
    CHECK(defs.size() == 2 && defs[0].id == "leather_jacket" && defs[0].name == "Leather jacket" && defs[0].male == "models/a/m.mdl" &&
          defs[0].female == "models/a/f.mdl" && defs[0].skin == 1 && defs[0].body.size() == 1 && defs[1].id == "partly");
    CHECK(errors.size() == 5); // stray key, bad id, no model, unknown key, "registered without the bad keys"
    // clan models
    std::vector<ClanModels> clans(2);
    clans[0].clan = "Player_Brujah";
    clans[0].male[0] = "models/character/pc/male/brujah/armor0/brujah_male_armor_0.mdl";
    clans[0].female[3] = "models/character/pc/female/brujah/armor3/brujah_female_armor_3.mdl";
    clans[1].clan = "Player_Nosferatu";
    clans[1].male[5] = "models/character/pc/male/nosferatu/armor5/nos.mdl";
    bool male = false;
    CHECK(match_clan_model(clans, "Models\\Character\\PC\\Male\\Brujah\\Armor0\\Brujah_Male_Armor_0.mdl", male) == 0 && male);
    CHECK(match_clan_model(clans, "character/pc/female/brujah/armor3/brujah_female_armor_3.mdl", male) == 0 && !male);
    CHECK(match_clan_model(clans, "models/character/pc/male/nosferatu/armor5/nos.mdl", male) == 1 && male);
    CHECK(match_clan_model(clans, "models/character/npc/other.mdl", male) == -1 && match_clan_model(clans, "", male) == -1);
    // the player's own clan first when several clans list the model (audit4 finding 5)
    std::vector<ClanModels> shared(3);
    shared[0].clan = "NPC_Brujah";
    shared[0].male[0] = "models/character/pc/male/brujah/armor0/brujah_male_armor_0.mdl";
    shared[1].clan = "Player_Brujah";
    shared[1].male[0] = "models/character/pc/male/brujah/armor0/brujah_male_armor_0.mdl";
    shared[2].clan = "Player_Gangrel";
    shared[2].female[1] = "models/character/pc/female/gangrel/armor1/gangrel_female_armor_1.mdl";
    male = false;
    CHECK(match_clan_model_for(shared, "models/character/pc/male/brujah/armor0/brujah_male_armor_0.mdl", "player_brujah", male) == 1 && male);
    CHECK(match_clan_model_for(shared, "models/character/pc/male/brujah/armor0/brujah_male_armor_0.mdl", "", male) == 0);
    CHECK(match_clan_model_for(shared, "models/character/pc/male/brujah/armor0/brujah_male_armor_0.mdl", "Player_Gangrel", male) == 0); // ChangeClan: not the player's clan yet
    CHECK(match_clan_model_for(shared, "models/character/pc/female/gangrel/armor1/gangrel_female_armor_1.mdl", "Player_Gangrel", male) == 2 && !male);
    CHECK(match_clan_model_for(shared, "models/character/npc/other.mdl", "Player_Brujah", male) == -1 && match_clan_model_for(shared, "", "Player_Brujah", male) == -1);
    // the model a save names (audit4 finding 2)
    std::string armor[6];
    CHECK(clan_model_for_save(armor, "") == "" && clan_model_for_save(armor, "models/x.mdl") == "");
    armor[0] = "models/character/pc/male/brujah/armor0/brujah_male_armor_0.mdl";
    armor[2] = "models/character/pc/male/brujah/armor2/brujah_male_armor_2.mdl";
    CHECK(clan_model_for_save(armor, "Models/Character/PC/Male/Brujah/Armor2/Brujah_Male_Armor_2.mdl") == "Models/Character/PC/Male/Brujah/Armor2/Brujah_Male_Armor_2.mdl");
    CHECK(clan_model_for_save(armor, "") == armor[0]);
    CHECK(clan_model_for_save(armor, "models/character/pc/male/gangrel/armor0/gangrel_male_armor_0.mdl") == armor[0]); // another character's
    CHECK(clan_model_for_save(armor, "models/character/npc/unique/stalker.mdl") == armor[0]);
    // save records
    OutfitRecord r, back;
    r.kind = "outfit"; r.value = "leather_jacket"; r.skin_before = 0; r.body_before = 4;
    CHECK(format_outfit_record(r) == "outfit\tleather_jacket\t0\t4");
    CHECK(parse_outfit_record(format_outfit_record(r), back) && back.kind == "outfit" && back.value == "leather_jacket" && back.skin_before == 0 && back.body_before == 4);
    CHECK(parse_outfit_record("model\tmodels/x.mdl", back) && back.kind == "model" && back.skin_before == -1);
    CHECK(!parse_outfit_record("", back) && !parse_outfit_record("hat\tx", back) && !parse_outfit_record("outfit\t", back));
    CHECK(format_outfit_record(OutfitRecord()).empty());
    // options
    bool ok = false;
    CHECK(parse_outfit_options("keep", ok) == outfit_keep && ok && parse_outfit_options("", ok) == 0 && ok && parse_outfit_options(nullptr, ok) == 0 && ok);
    parse_outfit_options("keep forever", ok);
    CHECK(!ok);
    // the registry before vampire.dll is known (tests): later registrations win; owners
    const std::size_t before = outfit_registrations().size();
    OutfitDef a;
    a.id = "Test_Coat"; a.male = "models/c/m.mdl"; a.who = "test";
    CHECK(register_outfit(77, a, &why) == 1);
    a.female = "models/c/f.mdl"; a.who = "test2";
    CHECK(register_outfit(77, a, &why) == 1 && outfit_registrations().size() == before + 1);
    OutfitDef found;
    CHECK(find_outfit("TEST_COAT", found) && found.female == "models/c/f.mdl" && found.who == "test2" && !find_outfit("nothing", found));
    OutfitDef bad;
    bad.id = "no_model";
    CHECK(register_outfit(77, bad, &why) == 0 && why.find("no model") != std::string::npos);
    CHECK(register_outfit_text(78, "text_coat", "male=models/t/m.mdl\r\nskin = 3\n\nbody.hood=1", "plugin", &why) == 1 && find_outfit("text_coat", found) &&
          found.skin == 3 && found.body.size() == 1 && found.who == "plugin");
    CHECK(register_outfit_text(78, "text_bad", "male models/t/m.mdl", "plugin", &why) == 0 && register_outfit_text(78, "text_bad", "hat=1", "plugin", &why) == 0);
    CHECK(outfits_report().find("test_coat\ttest2\t\tmodels/c/m.mdl\tmodels/c/f.mdl\n") != std::string::npos);
    std::string printed;
    static std::string* sink = nullptr;
    sink = &printed;
    outfits_console([](const char* t) { *sink += t; });
    CHECK(printed.find("test_coat (test2)") != std::string::npos && printed.find("player model override: none") != std::string::npos);
    // a mod folder's outfit stays BLSE's when a script registers it again
    OutfitDef m;
    m.id = "mod_coat"; m.male = "models/m/m.mdl"; m.who = "mod test";
    CHECK(register_outfit(internal_owner, m, &why) == 1);
    m.who = "python";
    CHECK(register_outfit(python_owner, m, &why) == 1);
    outfits_forget_owner(python_owner);
    CHECK(find_outfit("mod_coat", found) && found.who == "python");
    outfits_remove_owner(77);
    outfits_remove_owner(78);
    outfits_remove_owner(internal_owner);
    CHECK(outfit_registrations().size() == before && worn_outfit().empty() && player_model_override().empty());
    // without the game nothing can be worn
    CHECK(wear_outfit("nothing", &why) == 0 && !take_off_outfit() && set_player_model(nullptr, 0, &why) == 1);
    CHECK(wear_outfit("nothing", &why) == 0);
}

// ---------------------------------------------------------------- 3D scenes (phase 2a)
namespace scenefs {
struct File { const char* name; const char* text; std::size_t at; };
File files[] = {{"models/weapons/lockpicks/world/w_lockpicks.mdl", "IDST\x2c", 0}, {"models/props/not_a_model.mdl", "XXXXXXXX", 0}};
void* open(const char* path) {
    for (auto& f : files) if (!_stricmp(f.name, path)) { f.at = 0; return &f; }
    return nullptr;
}
void close(void*) {}
int read(void* buffer, int size, void* h) {
    auto* f = static_cast<File*>(h);
    const int left = static_cast<int>(std::strlen(f->text) - f->at);
    const int n = left < size ? left : size;
    std::memcpy(buffer, f->text + f->at, static_cast<std::size_t>(n));
    f->at += static_cast<std::size_t>(n);
    return n;
}
unsigned size(void* h) { return static_cast<unsigned>(std::strlen(static_cast<File*>(h)->text)); }
const char* find_first(const char*, int* handle) { *handle = 1; return nullptr; }
const char* find_next(int) { return nullptr; }
void find_close(int) {}
}

void test_scenes() {
    SECTION("scenes: model paths, ids, modes");
    std::string path;
    CHECK(scene_model_path("models/weapons/lockpicks/world/w_lockpicks.mdl", path) && path == "models/weapons/lockpicks/world/w_lockpicks.mdl");
    CHECK(scene_model_path("Weapons\\LockPicks\\World\\W_LockPicks.MDL", path) && path == "models/weapons/lockpicks/world/w_lockpicks.mdl");
    CHECK(!scene_model_path(nullptr, path) && path.empty());
    CHECK(!scene_model_path("", path));
    CHECK(!scene_model_path("models/x.txt", path));
    CHECK(!scene_model_path("models/../x.mdl", path));
    CHECK(!scene_model_path("models/maps/x.bsp/y.mdl", path)); // the loader would take it for a map
    CHECK(!scene_model_path("models/a.spr.mdl", path) && !scene_model_path("models/a.vmt.mdl", path));
    CHECK(scene_model_path(("models/" + std::string(116, 'a') + ".mdl").c_str(), path) && path.size() == 127);
    CHECK(!scene_model_path(("models/" + std::string(117, 'a') + ".mdl").c_str(), path)); // 128: the engine keeps 127
    CHECK(valid_scene_id("lp") && valid_scene_id(std::string(63, 'a').c_str()));
    CHECK(!valid_scene_id("") && !valid_scene_id(nullptr) && !valid_scene_id(std::string(64, 'a').c_str()) && !valid_scene_id("a\tb"));
    SceneLoop loop = SceneLoop::loop;
    CHECK(parse_scene_loop(nullptr, loop) && loop == SceneLoop::model);
    CHECK(parse_scene_loop("LOOP", loop) && loop == SceneLoop::loop && parse_scene_loop("hold", loop) && loop == SceneLoop::hold);
    CHECK(parse_scene_loop("auto", loop) && loop == SceneLoop::model && !parse_scene_loop("forever", loop));
    CHECK(std::string(scene_loop_name(SceneLoop::hold)) == "hold" && std::string(scene_loop_name(SceneLoop::model)) == "model");
    CHECK(std::string(describe(SceneResult::missing_model)).find("not found") != std::string::npos);

    SECTION("scenes: cycle, body groups, framing");
    bool finished = false;
    CHECK(std::fabs(advance_cycle(0.0f, 1.0f, 0.5, 2.0f, true, finished) - 0.25f) < 1e-5f && !finished);
    CHECK(std::fabs(advance_cycle(0.9f, 1.0f, 0.4, 2.0f, true, finished) - 0.1f) < 1e-5f && !finished); // wraps
    CHECK(advance_cycle(0.9f, 1.0f, 0.4, 2.0f, false, finished) == 1.0f && finished);                   // holds at the end
    finished = false;
    CHECK(advance_cycle(0.1f, -1.0f, 0.4, 2.0f, false, finished) == 0.0f && finished);                  // backwards to the start
    finished = false;
    CHECK(std::fabs(advance_cycle(0.1f, -1.0f, 0.4, 2.0f, true, finished) - 0.9f) < 1e-5f);             // backwards, looping
    CHECK(advance_cycle(0.3f, 1.0f, 0.5, 0.0f, true, finished) == 0.3f);                                // no duration: unchanged
    CHECK(advance_cycle(0.3f, 0.0f, 0.5, 1.0f, true, finished) == 0.3f);                                // posed
    CHECK(advance_cycle(0.3f, 2.0f, 2.5, 1.0f, true, finished) < 1.0f);                                 // many loops at once
    int body = -1;
    CHECK(set_body_group_value(0, 1, 3, 2, body) && body == 2);
    CHECK(set_body_group_value(2, 3, 2, 1, body) && body == 5); // group 2 (base 3) set to 1, group 1 keeps 2
    CHECK(set_body_group_value(5, 3, 2, 0, body) && body == 2);
    CHECK(!set_body_group_value(0, 1, 3, 3, body) && !set_body_group_value(0, 0, 3, 1, body) && !set_body_group_value(0, 1, 0, 0, body) &&
          !set_body_group_value(-1, 1, 3, 1, body));
    const float mins[3] = {-10, -2, 0}, maxs[3] = {10, 2, 4};
    float camera[3] = {}, angles[3] = {}, radius = 0;
    frame_bounds(mins, maxs, 40.0f, 1.0f, camera, angles, radius);
    CHECK(std::fabs(radius - std::sqrt(100.0f + 4.0f + 4.0f)) < 1e-3f);
    CHECK(camera[0] > 10.0f + radius && std::fabs(camera[1]) < 1e-5f && std::fabs(camera[2] - 2.0f) < 1e-5f);
    CHECK(angles[0] == 0 && angles[1] == 180 && angles[2] == 0);
    // audit5: a wide rectangle (3:1) has a third of the vertical view; the sphere must still fit it.
    const float square_distance = camera[0]; // the centre is at x 0
    frame_bounds(mins, maxs, 40.0f, 3.0f, camera, angles, radius);
    const float wide_distance = camera[0];
    const float half_vertical = std::atan(std::tan(20.0f * 3.14159265f / 180.0f) / 3.0f);
    CHECK(wide_distance * std::sin(half_vertical) >= radius);              // fits top to bottom
    CHECK(square_distance * std::sin(half_vertical) < radius);             // the old distance did not
    frame_bounds(mins, maxs, 40.0f, 0.5f, camera, angles, radius);         // tall: the horizontal view decides
    CHECK(std::fabs(camera[0] - square_distance) < 1e-3f);
    frame_bounds(mins, maxs, 40.0f, std::numeric_limits<float>::quiet_NaN(), camera, angles, radius);
    CHECK(std::fabs(camera[0] - square_distance) < 1e-3f);
    // audit5: studio header tables must lie inside the model (cabbie.mdl: includes 0 at 0x320c, length 764292;
    // blood_dollasp.mdl: 1 include of 0x74 bytes at 0x4148).
    CHECK(studio_table_fits(0, 0x320C, 0x74, 764292) && studio_table_fits(1, 0x4148, 0x74, 627052) && studio_table_fits(0, 0, 16, 0));
    CHECK(studio_table_fits(2, 100, 16, 132) && !studio_table_fits(2, 100, 16, 131));         // ends exactly at the end / one past
    CHECK(!studio_table_fits(19, 627000, 0x74, 627052));                                      // runs past the end
    CHECK(!studio_table_fits(-1, 100, 16, 1000) && !studio_table_fits(1, 0, 16, 1000) && !studio_table_fits(1, 1000, 16, 1000) &&
          !studio_table_fits(1, -5, 16, 1000));
    CHECK(!studio_table_fits(255, 0x7FFFFF00, 0x74, 0x7FFFFFFF));                              // no overflow
    // audit5: the automatic camera uses each model's box turned with the model (Source's AngleMatrix).
    {
        const float box_min[3] = {0, -1, -2}, box_max[3] = {10, 1, 2}, origin[3] = {100, 0, 0};
        float out_min[3] = {}, out_max[3] = {};
        const float yaw90[3] = {0, 90, 0}, pitch90[3] = {90, 0, 0}, roll90[3] = {0, 0, 90}, none[3] = {0, 0, 0};
        auto close_to = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
        scene_object_box(box_min, box_max, origin, none, 2.0f, out_min, out_max); // scaled, moved
        CHECK(close_to(out_min[0], 100) && close_to(out_max[0], 120) && close_to(out_min[1], -2) && close_to(out_max[1], 2) && close_to(out_min[2], -4) && close_to(out_max[2], 4));
        scene_object_box(box_min, box_max, origin, yaw90, 1.0f, out_min, out_max); // +X turns to +Y
        CHECK(close_to(out_min[0], 99) && close_to(out_max[0], 101) && close_to(out_min[1], 0) && close_to(out_max[1], 10) && close_to(out_min[2], -2) && close_to(out_max[2], 2));
        scene_object_box(box_min, box_max, origin, pitch90, 1.0f, out_min, out_max); // pitch down: +X turns to -Z
        CHECK(close_to(out_min[2], -10) && close_to(out_max[2], 0) && close_to(out_min[0], 98) && close_to(out_max[0], 102));
        scene_object_box(box_min, box_max, origin, roll90, 1.0f, out_min, out_max); // roll: +Y turns to +Z
        CHECK(close_to(out_min[0], 100) && close_to(out_max[0], 110) && close_to(out_min[2], -1) && close_to(out_max[2], 1) && close_to(out_min[1], -2) && close_to(out_max[1], 2));
    }
    const float dot_min[3] = {0, 0, 0};
    frame_bounds(dot_min, dot_min, 500.0f, 1.0f, camera, angles, radius); // a point, an invalid fov
    CHECK(radius == 0.5f && camera[0] > 0.5f && std::isfinite(camera[0]));

    SECTION("scenes: code, RTTI and scope checks");
    const unsigned char code[] = {0x56, 0x8B, 0xF1, 0x8B, 0x46, 0x28, 0xC2, 0x08, 0x00};
    CHECK(code_matches(code, "56 8B F1 8B 46 28"));
    CHECK(code_matches(code, "56 ?? F1 ?? ?? 28 C2 08 00"));
    CHECK(!code_matches(code, "56 8B F1 8B 46 2C"));
    CHECK(!code_matches(code, "") && !code_matches(code, "5") && !code_matches(code, "zz") && !code_matches(nullptr, "56"));
    CHECK(!code_matches(reinterpret_cast<const void*>(16), "56")); // unreadable memory: no crash
    // A fake module: type descriptor (vtable, spare, name), complete object locator, vtable.
    struct FakeImage {
        std::uint32_t td[2];
        char name[32];
        std::uint32_t col[5];
        std::uint32_t locator;
        std::uint32_t vtable[2];
        unsigned char scope[8];
        char scope_name[32];
    };
    static FakeImage img = {};
    std::memset(&img, 0, sizeof(img));
    std::strcpy(img.name, ".?AVCGUIClientRenderable@@");
    img.col[0] = 0; img.col[1] = 4; img.col[3] = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&img.td));
    img.locator = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&img.col));
    const std::uintptr_t lo = reinterpret_cast<std::uintptr_t>(&img), hi = lo + sizeof(img);
    CHECK(rtti_class_is(img.vtable, ".?AVCGUIClientRenderable@@", 4, lo, hi));
    CHECK(!rtti_class_is(img.vtable, ".?AVCGUIClientRenderable@@", 0, lo, hi)); // another subobject
    CHECK(!rtti_class_is(img.vtable, ".?AVCStudiomodelPanel@@", 4, lo, hi));
    CHECK(!rtti_class_is(img.vtable, ".?AVCGUIClientRenderable@@", 4, lo + 64, hi)); // outside the image
    img.col[0] = 1; // not an x86 locator
    CHECK(!rtti_class_is(img.vtable, ".?AVCGUIClientRenderable@@", 4, lo, hi));
    img.col[0] = 0;
    std::strcpy(img.scope_name, "CEngineClient::LoadModel");
    img.scope[2] = 0xC7; img.scope[3] = 0x01;
    const std::uint32_t text = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(img.scope_name));
    std::memcpy(img.scope + 4, &text, 4);
    CHECK(scope_name_is(img.scope, 2, "CEngineClient::LoadModel", lo, hi));
    CHECK(!scope_name_is(img.scope, 2, "CModelRender::DestroyInstance", lo, hi));
    CHECK(!scope_name_is(img.scope, 0, "CEngineClient::LoadModel", lo, hi));
    CHECK(!scope_name_is(img.scope, 2, "CEngineClient::LoadModel", lo, lo + 16)); // the text outside the image

    SECTION("scenes: the store");
    HudOverlay hud;
    SceneStore store;
    const Owner a = 41, b = 42;
    CHECK(hud.set_scene(a, "lp", 0.25f, 0.2f, 0.5f, 0.6f) == HudSet::ok);
    CHECK(hud.find(a, "lp")->kind == HudKind::scene && hud.find(a, "lp")->w == 0.5f);
    CHECK(hud.set_scene(a, "bad", 0.25f, 0.2f, 0.0f, 0.6f) == HudSet::invalid && hud.set_scene(a, "", 0, 0, 1, 1) == HudSet::invalid);
    CHECK(hud.set_clickable(a, "lp", true));
    std::string hit;
    Owner hit_owner = 0;
    CHECK(hud.hit_test(0.5f, 0.5f, hit, hit_owner) && hit == "lp" && hit_owner == a); // clickable like a box
    CHECK(!hud.set_rotation(a, "lp", 10)); // not turned
    Scene* s = store.add(a, "lp");
    CHECK(s && s->owner == a && s->fov == 40 && !s->camera_set && !s->lights_set && store.add(a, "lp") == s);
    CHECK(!store.add(a, "") && store.find(b, "lp") == nullptr);
    const float at[3] = {1, 2, 3}, turned[3] = {0, 90, 0}, far_away[3] = {2e5f, 0, 0};
    const float not_finite[3] = {std::numeric_limits<float>::quiet_NaN(), 0, 0};
    CHECK(store.set_object(a, "lp", "lock", nullptr, at, turned, 1) == SceneResult::no_object); // a new object needs a model
    CHECK(store.set_object(a, "lp", "lock", "models/x.txt", at, turned, 1) == SceneResult::invalid);
    CHECK(store.set_object(a, "lp", "lock", "models/lock.mdl", far_away, turned, 1) == SceneResult::invalid);
    CHECK(store.set_object(a, "lp", "lock", "models/lock.mdl", not_finite, turned, 1) == SceneResult::invalid);
    CHECK(store.set_object(a, "lp", "lock", "models/lock.mdl", at, turned, 0.001f) == SceneResult::invalid);
    CHECK(store.set_object(a, "nope", "lock", "models/lock.mdl", at, turned, 1) == SceneResult::no_scene);
    CHECK(store.set_object(a, "lp", "lock", "models/lock.mdl", at, turned, 2) == SceneResult::ok);
    SceneObject* o = store.object(a, "lp", "lock");
    CHECK(o && o->model == "models/lock.mdl" && o->origin[2] == 3 && o->angles[1] == 90 && o->scale == 2 && o->sequence == 0 && o->rate == 1);
    CHECK(store.animate(a, "lp", "lock", "turn", 0.5f, -1, SceneLoop::hold) == SceneResult::ok);
    CHECK(o->sequence == -1 && o->sequence_name == "turn" && o->rate == 0.5f && o->loop == SceneLoop::hold && o->cycle == 0);
    CHECK(store.animate(a, "lp", "lock", "3", -1.0f, -1, SceneLoop::model) == SceneResult::ok);
    CHECK(o->sequence == 3 && o->sequence_name.empty() && o->cycle == 1.0f); // backwards starts at the end
    CHECK(store.animate(a, "lp", "lock", nullptr, 0, 0.4f, SceneLoop::model) == SceneResult::ok && o->sequence == 3 && o->cycle == 0.4f && o->rate == 0);
    CHECK(store.animate(a, "lp", "lock", "1", 17.0f, -1, SceneLoop::model) == SceneResult::invalid);
    CHECK(store.animate(a, "lp", "lock", "1", 1.0f, 1.5f, SceneLoop::model) == SceneResult::invalid);
    CHECK(store.animate(a, "lp", "lock", "99999", 1.0f, -1, SceneLoop::model) == SceneResult::invalid);
    CHECK(store.animate(a, "lp", "lock", "", 1.0f, -1, SceneLoop::model) == SceneResult::invalid);
    CHECK(store.animate(a, "lp", "nobody", "1", 1.0f, -1, SceneLoop::model) == SceneResult::no_object);
    CHECK(store.set_cycle(a, "lp", "lock", 0.75f) == SceneResult::ok && o->cycle == 0.75f);
    CHECK(store.set_cycle(a, "lp", "lock", 1.5f) == SceneResult::invalid && store.set_cycle(a, "lp", "lock", -0.1f) == SceneResult::invalid);
    CHECK(store.set_skin(a, "lp", "lock", 2, -1) == SceneResult::ok && o->skin == 2 && o->body == 0);
    CHECK(store.set_skin(a, "lp", "lock", -1, 5) == SceneResult::ok && o->skin == 2 && o->body == 5);
    CHECK(store.set_skin(a, "lp", "lock", 300, -1) == SceneResult::invalid);
    // Moving keeps the model; another model starts over.
    CHECK(store.set_object(a, "lp", "lock", nullptr, turned, nullptr, 1) == SceneResult::ok && o->origin[1] == 90 && o->angles[1] == 90 && o->skin == 2);
    CHECK(store.set_object(a, "lp", "lock", "models/lock.mdl", nullptr, nullptr, 1) == SceneResult::ok && o->skin == 2 && o->cycle == 0.75f);
    CHECK(store.set_object(a, "lp", "lock", "models/other.mdl", nullptr, nullptr, 1) == SceneResult::ok && o->skin == 0 && o->cycle == 0 &&
          o->sequence == 0 && o->model == "models/other.mdl");
    // Camera, projection, lights, colours.
    CHECK(store.set_camera(a, "lp", at, nullptr) == SceneResult::ok && s->camera_set && s->camera[1] == 2 && s->camera_angles[1] == 0);
    CHECK(store.set_camera(a, "lp", far_away, nullptr) == SceneResult::invalid && s->camera[0] == 1);
    CHECK(store.set_camera(a, "lp", nullptr, nullptr) == SceneResult::ok && !s->camera_set);
    CHECK(store.set_projection(a, "lp", 30, 0, 0.5f, 500) == SceneResult::ok && s->fov == 30 && s->znear == 0.5f);
    CHECK(store.set_projection(a, "lp", 0.5f, 0, 1, 10) == SceneResult::invalid && store.set_projection(a, "lp", 40, -1, 1, 10) == SceneResult::invalid &&
          store.set_projection(a, "lp", 40, 0, 10, 10) == SceneResult::invalid && store.set_projection(a, "lp", 200, 0, 1, 10) == SceneResult::invalid);
    CHECK(store.set_projection(a, "lp", 40, 32, 1, 100) == SceneResult::ok && s->ortho == 32);
    // audit5: the checks the Python side runs before scene_set / scene_camera change anything.
    CHECK(valid_scene_projection(40, 0, 1, 4096) && valid_scene_projection(1, 0, 0.01f, 0.02f) && valid_scene_projection(170, 1e5f, 1, 2e5f));
    CHECK(!valid_scene_projection(0.5f, 0, 1, 10) && !valid_scene_projection(171, 0, 1, 10) && !valid_scene_projection(40, -1, 1, 10) &&
          !valid_scene_projection(40, 0, 0.001f, 10) && !valid_scene_projection(40, 0, 10, 10) && !valid_scene_projection(40, 0, 1, 3e5f) &&
          !valid_scene_projection(std::numeric_limits<float>::quiet_NaN(), 0, 1, 10));
    CHECK(valid_scene_vector(at) && !valid_scene_vector(far_away) && !valid_scene_vector(not_finite) && !valid_scene_vector(nullptr));
    CHECK(store.set_light(a, "lp", 4, at, 0xFFFFFFFFu, 0, 1) == SceneResult::invalid && !s->lights_set);
    // audit5: a refused light (bad range, intensity or position) keeps the automatic light.
    CHECK(store.set_light(a, "lp", 0, at, 0xFFFFFFFFu, 0, 17) == SceneResult::invalid && !s->lights_set);
    CHECK(store.set_light(a, "lp", 0, far_away, 0xFFFFFFFFu, 0, 1) == SceneResult::invalid && !s->lights_set);
    CHECK(store.set_light(a, "lp", 0, at, 0xFFFFFFFFu, -5, 1) == SceneResult::invalid && !s->lights_set);
    CHECK(store.set_light(a, "lp", 1, at, 0xFF8000FFu, 300, 2) == SceneResult::ok && s->lights_set && s->lights[1].on && !s->lights[0].on &&
          s->lights[1].color == 0xFF8000FFu && s->lights[1].intensity == 2);
    CHECK(store.set_light(a, "lp", 0, at, 0xFFFFFFFFu, -1, 1) == SceneResult::invalid && store.set_light(a, "lp", 0, at, 0xFFFFFFFFu, 0, 17) == SceneResult::invalid);
    CHECK(store.set_light(a, "lp", 1, nullptr, 0, 0, 0) == SceneResult::ok && !s->lights[1].on && s->lights_set);
    CHECK(store.set_ambient(a, "lp", 0x102030FFu) == SceneResult::ok && s->ambient == 0x102030FFu);
    CHECK(store.set_clear(a, "lp", true, 0x000000C0u) == SceneResult::ok && s->clear && s->clear_color == 0x000000C0u);
    CHECK(store.set_tint(a, "lp", 0xFFFFFF80u) == SceneResult::ok && s->tint == 0xFFFFFF80u);
    CHECK(store.set_visible(a, "lp", nullptr, false) == SceneResult::ok && !s->visible);
    CHECK(store.set_visible(a, "lp", "lock", false) == SceneResult::ok && !o->visible);
    CHECK(store.set_visible(a, "lp", "nobody", false) == SceneResult::no_object && store.set_ambient(b, "lp", 0) == SceneResult::no_scene);
    // Limits: 16 objects a scene, 16 scenes.
    for (int i = 0; i < max_scene_objects - 1; ++i)
        CHECK(store.set_object(a, "lp", ("o" + std::to_string(i)).c_str(), "models/lock.mdl", nullptr, nullptr, 1) == SceneResult::ok);
    CHECK(store.set_object(a, "lp", "one_too_many", "models/lock.mdl", nullptr, nullptr, 1) == SceneResult::full);
    CHECK(store.remove_object(a, "lp", "o3") == SceneResult::ok && store.remove_object(a, "lp", "o3") == SceneResult::no_object);
    CHECK(store.set_object(a, "lp", "one_too_many", "models/lock.mdl", nullptr, nullptr, 1) == SceneResult::ok);
    for (int i = 1; i < max_scenes; ++i) CHECK(store.add(b, ("s" + std::to_string(i)).c_str()) != nullptr);
    CHECK(store.add(b, "s99") == nullptr && store.scenes().size() == static_cast<std::size_t>(max_scenes));
    // A scene ends with its HUD element (removed, made another kind, its owner gone).
    s = nullptr; o = nullptr; // the vector may move
    store.sync(hud);
    CHECK(store.scenes().size() == 1 && store.find(a, "lp") != nullptr);
    CHECK(hud.set_box(a, "lp", 0.1f, 0.1f, 0.1f, 0.1f, 0xFFFFFFFFu, 0) == HudSet::ok);
    store.sync(hud);
    CHECK(store.scenes().empty() && store.graveyard().empty()); // no engine objects were made offline
    CHECK(hud.set_scene(a, "lp", 0.25f, 0.2f, 0.5f, 0.6f) == HudSet::ok && hud.find(a, "lp")->kind == HudKind::scene); // a box can become a scene
    CHECK(store.add(a, "lp") && store.remove(a, "lp") && !store.remove(a, "lp"));

    SECTION("scenes: the engine's model table (audit5 #11)");
    {
        SceneModelBudget budget;
        // Names the engine has already never take a slot: always allowed, never counted as added.
        CHECK(budget.allow("models/a.mdl", engine_model_slots, true));
        budget.loaded("models/a.mdl", true);
        CHECK(budget.has("MODELS/A.MDL") && budget.names() == 1 && budget.added() == 0);
        // A new name: allowed below the engine limit; counted once, whatever the case.
        CHECK(budget.allow("models/b.mdl", scene_model_table_limit - 1, false));
        budget.loaded("models/b.mdl", false);
        budget.loaded("Models/B.mdl", false);
        CHECK(budget.added() == 1 && budget.names() == 2);
        // At the engine limit a new name is refused, but one BLSE loaded before is not.
        CHECK(!budget.allow("models/c.mdl", scene_model_table_limit, false));
        CHECK(budget.allow("models/b.mdl", engine_model_slots, false) && budget.allow("models/c.mdl", engine_model_slots, true));
        // An unreadable table (-1): only BLSE's own limit counts.
        CHECK(budget.allow("models/c.mdl", -1, false));
        for (int i = 0; budget.added() < static_cast<std::size_t>(max_scene_new_models); ++i)
            budget.loaded("models/n" + std::to_string(i) + ".mdl", false);
        CHECK(!budget.allow("models/c.mdl", -1, false) && !budget.allow("models/c.mdl", 10, false));
        CHECK(budget.allow("models/n7.mdl", -1, false) && budget.allow("models/c.mdl", 10, true)); // no new slot: still fine
        budget.refused();
        CHECK(budget.refused_count() == 1);
        // Removing scenes and objects releases nothing (the engine keeps the slots); an engine restart does.
        SceneStore models;
        CHECK(hud.set_scene(a, "shop", 0.1f, 0.1f, 0.3f, 0.3f) == HudSet::ok && models.add(a, "shop"));
        CHECK(models.set_object(a, "shop", "coat", "models/b.mdl", nullptr, nullptr, 1) == SceneResult::ok);
        CHECK(models.remove_object(a, "shop", "coat") == SceneResult::ok && models.remove(a, "shop"));
        CHECK(budget.has("models/b.mdl") && budget.added() == static_cast<std::size_t>(max_scene_new_models));
        hud.remove(a, "shop");
        budget.reset();
        CHECK(budget.added() == 0 && budget.names() == 0 && budget.refused_count() == 0 && budget.allow("models/c.mdl", -1, false));
        CHECK(std::string(describe(SceneResult::model_limit)).find("768 of 1024") != std::string::npos);
    }
    {
        // Body groups from the file (scene_bodygroups no longer loads the model).
        std::vector<unsigned char> mdl(0x400, 0);
        auto put = [&](std::size_t at, std::int32_t v) { std::memcpy(&mdl[at], &v, 4); };
        std::memcpy(&mdl[0], "IDST", 4);
        put(4, 2531);
        put(0x8C, 0x400);       // length
        put(0x138, 3);          // skin families
        put(0x140, 2);          // body parts
        put(0x144, 0x200);      // their table, 16 bytes each: name offset (from the entry), count, base
        put(0x200, 0x100); put(0x204, 2); put(0x208, 1);
        put(0x210, 0x0F8); put(0x214, 4); put(0x218, 2);
        std::memcpy(&mdl[0x300], "body", 5);
        std::memcpy(&mdl[0x308], "head", 5);
        std::vector<SceneBodyGroup> groups;
        int skins = 0;
        CHECK(studio_body_groups(mdl.data(), mdl.size(), groups, skins) && skins == 3 && groups.size() == 2 && groups[0].name == "body" &&
              groups[0].count == 2 && groups[1].name == "head" && groups[1].count == 4);
        // A name at the very end of the data is read without running past it.
        put(0x210, 0x400 - 0x210 - 2); mdl[0x3FE] = 'x'; mdl[0x3FF] = 'y';
        CHECK(studio_body_groups(mdl.data(), mdl.size(), groups, skins) && groups.size() == 2 && groups[1].name == "xy");
        put(0x8C, 0x401); // the length past the file
        CHECK(!studio_body_groups(mdl.data(), mdl.size(), groups, skins) && groups.empty() && skins == 0);
        put(0x8C, 0x400);
        put(0x140, 40); // the table runs past the length
        CHECK(!studio_body_groups(mdl.data(), mdl.size(), groups, skins));
        put(0x140, 2);
        mdl[0] = 'X';
        CHECK(!studio_body_groups(mdl.data(), mdl.size(), groups, skins) && !studio_body_groups(mdl.data(), 0x100, groups, skins) &&
              !studio_body_groups(nullptr, 0, groups, skins));
    }

    SECTION("scenes: the API without the game");
    const char* reason = nullptr;
    CHECK(!scenes_available(&reason) && reason && *reason);
    CHECK(scene_set(a, "probe", 0.1f, 0.1f, 0.3f, 0.3f) == SceneResult::ok);
    CHECK(hud_overlay().find(a, "probe") && hud_overlay().find(a, "probe")->kind == HudKind::scene && scene_store().find(a, "probe"));
    CHECK(scene_set(a, "probe", 0.1f, 0.1f, 2.0f, 0.3f) == SceneResult::invalid);
    const GameFileFunctions fns = {scenefs::open, scenefs::close, scenefs::read, scenefs::size, scenefs::find_first, scenefs::find_next, scenefs::find_close};
    set_game_file_functions(&fns, GetCurrentThreadId());
    CHECK(scene_model(a, "probe", "pick", "models/weapons/lockpicks/world/missing.mdl", nullptr, nullptr, 1) == SceneResult::missing_model);
    CHECK(scene_model(a, "probe", "pick", "models/props/not_a_model.mdl", nullptr, nullptr, 1) == SceneResult::not_studio);
    CHECK(scene_store().object(a, "probe", "pick") == nullptr); // nothing changed
    CHECK(scene_model(a, "probe", "pick", "models/weapons/lockpicks/world/w_lockpicks.mdl", at, nullptr, 1) == SceneResult::ok);
    CHECK(scene_store().object(a, "probe", "pick") && !scene_store().object(a, "probe", "pick")->native); // stored; the engine side waits
    CHECK(scene_model(a, "nope", "pick", "models/weapons/lockpicks/world/w_lockpicks.mdl", at, nullptr, 1) == SceneResult::no_scene);
    set_game_file_functions(nullptr, 0);
    CHECK(scene_animate(a, "probe", "pick", "idle", 1, -1, SceneLoop::loop) == SceneResult::ok); // resolved when drawn
    float cycle = -1;
    int sequence = 0;
    std::string seq_name;
    CHECK(scene_object_state(a, "probe", "pick", cycle, sequence, seq_name, finished) == SceneResult::ok && cycle == 0 && sequence == -1 && seq_name == "idle");
    CHECK(scene_body_group(a, "probe", "pick", "body", 0) == SceneResult::unavailable);
    std::vector<SceneSequence> sequences;
    CHECK(scene_sequences("models/weapons/lockpicks/world/w_lockpicks.mdl", sequences) == SceneResult::unavailable && sequences.empty());
    CHECK(scene_sequences("nope.txt", sequences) == SceneResult::invalid);
    CHECK(scene_remove(a, "probe", "pick") == SceneResult::ok && scene_remove(a, "probe", "pick") == SceneResult::no_object);
    CHECK(scene_remove(a, "probe", nullptr) == SceneResult::ok && !hud_overlay().find(a, "probe") && !scene_store().find(a, "probe"));
    CHECK(scene_remove(a, "probe", nullptr) == SceneResult::no_scene);
    CHECK(scene_set(a, "probe2", 0.1f, 0.1f, 0.3f, 0.3f) == SceneResult::ok);
    hud_overlay().remove_owner(a); // a plugin unloads, Python restarts
    scenes_tick();
    CHECK(!scene_store().find(a, "probe2"));
    std::size_t scene_n = 9, objects_n = 9, natives_n = 9;
    scene_counts(scene_n, objects_n, natives_n);
    CHECK(scene_n == 0 && objects_n == 0 && natives_n == 0);
    scenes_engine_restart(); // nothing to drop: no crash
    scenes_client_shutdown();

    SECTION("scenes: light from the world");
    {
        auto close_to = [](float x, float y) { return std::fabs(x - y) < 1e-3f; };
        SceneWorldTurn turn = SceneWorldTurn::world;
        CHECK(parse_scene_turn(nullptr, turn) && turn == SceneWorldTurn::view && parse_scene_turn("World", turn) && turn == SceneWorldTurn::world);
        CHECK(parse_scene_turn("", turn) && turn == SceneWorldTurn::view && !parse_scene_turn("camera", turn));
        CHECK(std::string(scene_turn_name(SceneWorldTurn::world)) == "world" && std::string(scene_turn_name(SceneWorldTurn::view)) == "view");
        CHECK(valid_world_light(1, 1, 10) && valid_world_light(0, 0, 1) && valid_world_light(1, 16, 60));
        CHECK(!valid_world_light(1.1f, 1, 10) && !valid_world_light(-0.1f, 1, 10) && !valid_world_light(1, 17, 10) && !valid_world_light(1, 1, 0.5f) &&
              !valid_world_light(1, 1, 61) && !valid_world_light(std::numeric_limits<float>::quiet_NaN(), 1, 10));
        const float x_axis[3] = {1, 0, 0};
        float v[3];
        turn_about_z(x_axis, 90, v);
        CHECK(close_to(v[0], 0) && close_to(v[1], 1) && close_to(v[2], 0)); // yaw 90: +X turns to +Y, as Source's yaw
        // A cube lit only from +X (red): turned 90 degrees the light comes from +Y, 180 from -X, 45
        // half from +X and half from +Y; up and down stay.
        float cube[6][3] = {}, out[6][3];
        cube[0][0] = 1; cube[4][2] = 0.5f;
        turn_cube(cube, 90, out);
        CHECK(close_to(out[2][0], 1) && close_to(out[0][0], 0) && close_to(out[1][0], 0) && close_to(out[3][0], 0) && close_to(out[4][2], 0.5f) && close_to(out[5][2], 0));
        turn_cube(cube, 180, out);
        CHECK(close_to(out[1][0], 1) && close_to(out[0][0], 0));
        turn_cube(cube, 45, out);
        CHECK(close_to(out[0][0], 0.5f) && close_to(out[2][0], 0.5f) && close_to(out[1][0], 0) && close_to(out[3][0], 0));
        turn_cube(cube, 0, out);
        CHECK(std::memcmp(out, cube, sizeof(cube)) == 0 || (close_to(out[0][0], 1) && close_to(out[4][2], 0.5f)));
        std::memcpy(out, cube, sizeof(cube));
        turn_cube(out, 90, out); // in place
        CHECK(close_to(out[2][0], 1) && close_to(out[0][0], 0));
        // A world cube (or total) added to the scene's: turned and scaled, the rest kept.
        float sum[6][3] = {};
        sum[2][1] = 0.25f;
        add_turned_cube(sum, cube, 90, 2.0f);
        CHECK(close_to(sum[2][0], 2) && close_to(sum[2][1], 0.25f) && close_to(sum[0][0], 0) && close_to(sum[4][2], 1));
        add_turned_cube(sum, cube, 0, 0.0f); // strength 0: unchanged
        CHECK(close_to(sum[2][0], 2) && close_to(sum[0][0], 0));
        // The cube drawn follows the samples smoothly.
        float follow[6][3] = {}, target[6][3];
        for (auto& side : target) for (float& c : side) c = 1;
        follow_cube(follow, target, 0.0, 0.15f);
        CHECK(follow[0][0] == 0);
        follow_cube(follow, target, 0.15, 0.15f);
        CHECK(close_to(follow[0][0], 1.0f - std::exp(-1.0f)) && close_to(follow[5][2], follow[0][0]));
        follow_cube(follow, target, 0.01, 0.0f);
        CHECK(follow[3][1] == 1);
        // Brightness: the cube's average and each light at its distance; a sky light in full.
        float lights[3][22] = {};
        const int point_type = 1, sky_type = 3, other_type = 5;
        lights[0][0] = 100; lights[0][3] = lights[0][4] = lights[0][5] = 1; lights[0][18] = 0.0004f; // 1 / (0.0004 * 100^2) = 1/4
        std::memcpy(&lights[0][10], &point_type, 4);
        lights[1][3] = lights[1][4] = lights[1][5] = 0.5f;
        std::memcpy(&lights[1][10], &sky_type, 4);
        std::memcpy(&lights[2][10], &other_type, 4);
        lights[2][3] = 9;
        CHECK(close_to(world_brightness(target, nullptr, 0), 1.0f));
        CHECK(close_to(world_brightness(target, lights, 1), 1.25f) && close_to(world_brightness(target, lights, 3), 1.75f));
        float dark[6][3] = {};
        CHECK(world_brightness(dark, nullptr, 0) == 0);
        // A world light moved into the scene: turned, at the anchor, scaled; radius 0 reaches.
        float scene_light[22];
        lights[0][6] = 1; lights[0][3] = lights[0][4] = lights[0][5] = 2;
        const float anchor[3] = {1, 2, 3};
        CHECK(world_light_in_scene(lights[0], anchor, 90, 0.5f, scene_light));
        int type = -1;
        std::memcpy(&type, &scene_light[10], 4);
        CHECK(type == 1 && close_to(scene_light[0], 1) && close_to(scene_light[1], 102) && close_to(scene_light[2], 3) && close_to(scene_light[3], 1) &&
              close_to(scene_light[7], 1) && close_to(scene_light[15], 612) && close_to(scene_light[18], 0.0004f));
        lights[0][15] = 300; // a radius of its own stays
        CHECK(world_light_in_scene(lights[0], anchor, 0, 1, scene_light) && scene_light[15] == 300 && close_to(scene_light[0], 101));
        // The sky shining down becomes a far point light above the anchor without falloff.
        lights[1][8] = -1;
        CHECK(world_light_in_scene(lights[1], anchor, 30, 2, scene_light));
        std::memcpy(&type, &scene_light[10], 4);
        CHECK(type == 1 && close_to(scene_light[0], 1) && close_to(scene_light[1], 2) && close_to(scene_light[2], 3 + 4096) && close_to(scene_light[3], 1) &&
              scene_light[16] == 1 && scene_light[17] == 0 && scene_light[18] == 0 && scene_light[15] > 4096);
        CHECK(!world_light_in_scene(lights[2], anchor, 0, 1, scene_light)); // another kind: not used
        lights[0][1] = std::numeric_limits<float>::quiet_NaN();
        CHECK(!world_light_in_scene(lights[0], anchor, 0, 1, scene_light));

        // The store: unset is off; a new spot drops the sample, other values keep it.
        SceneStore ws;
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::player, 0, nullptr, 1, 1, 10, SceneWorldTurn::view) == SceneResult::no_scene);
        Scene* sc = ws.add(5, "w");
        CHECK(sc && sc->world.source == SceneWorldSource::off && !sc->world.active && sc->world.mix == 1 && sc->world.rate == 10);
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::player, 0, nullptr, 1.5f, 1, 10, SceneWorldTurn::view) == SceneResult::invalid);
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::player, 0, nullptr, 1, 1, 100, SceneWorldTurn::view) == SceneResult::invalid);
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::entity, 0, nullptr, 1, 1, 10, SceneWorldTurn::view) == SceneResult::invalid);
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::point, 0, nullptr, 1, 1, 10, SceneWorldTurn::view) == SceneResult::invalid);
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::point, 0, far_away, 1, 1, 10, SceneWorldTurn::view) == SceneResult::invalid);
        CHECK(ws.set_world_light(5, "w", static_cast<SceneWorldSource>(7), 0, nullptr, 1, 1, 10, SceneWorldTurn::view) == SceneResult::invalid);
        CHECK(sc->world.source == SceneWorldSource::off); // nothing changed by a refusal
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::player, 0, nullptr, 0.7f, 2, 5, SceneWorldTurn::world) == SceneResult::ok);
        CHECK(sc->world.source == SceneWorldSource::player && sc->world.mix == 0.7f && sc->world.scale == 2 && sc->world.rate == 5 &&
              sc->world.turn == SceneWorldTurn::world);
        sc->world.active = true; sc->world.sampled = 99; sc->world.light_count = 2; // as after a sample
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::player, 0, nullptr, 0.3f, 1, 10, SceneWorldTurn::view) == SceneResult::ok);
        CHECK(sc->world.active && sc->world.sampled == 99 && sc->world.mix == 0.3f && sc->world.turn == SceneWorldTurn::view);
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::entity, 1234, nullptr, 1, 1, 10, SceneWorldTurn::view) == SceneResult::ok);
        CHECK(!sc->world.active && sc->world.sampled == 0 && sc->world.light_count == 0 && sc->world.entity == 1234);
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::point, 0, at, 1, 1, 10, SceneWorldTurn::view) == SceneResult::ok);
        CHECK(sc->world.source == SceneWorldSource::point && sc->world.entity == 0 && sc->world.point[2] == 3);
        sc->world.active = true;
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::point, 0, sc->world.point, 0.5f, 1, 10, SceneWorldTurn::view) == SceneResult::ok &&
              sc->world.active && sc->world.point[1] == 2); // the same point (even its own array): kept
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::point, 0, turned, 0.5f, 1, 10, SceneWorldTurn::view) == SceneResult::ok && !sc->world.active);
        CHECK(ws.set_world_light(5, "w", SceneWorldSource::off, 0, nullptr, 0, 0, 0, SceneWorldTurn::view) == SceneResult::ok);
        CHECK(sc->world.source == SceneWorldSource::off && sc->world.mix == 1 && sc->world.rate == 10);
        // Offline the engine side is not there: the feature says so, scenes are not affected.
        const char* why = nullptr;
        CHECK(!scene_world_light_available(&why) && why && *why);
    }

    SECTION("scenes: plugin API layout");
    CHECK(offsetof(BLSE_HostAPI, scene_set) == offsetof(BLSE_HostAPI, add_anim_event_filter) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_camera) == offsetof(BLSE_HostAPI, scene_set) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_projection) == offsetof(BLSE_HostAPI, scene_camera) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_light) == offsetof(BLSE_HostAPI, scene_projection) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_color) == offsetof(BLSE_HostAPI, scene_light) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_model) == offsetof(BLSE_HostAPI, scene_color) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_animate) == offsetof(BLSE_HostAPI, scene_model) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_cycle) == offsetof(BLSE_HostAPI, scene_animate) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_state) == offsetof(BLSE_HostAPI, scene_cycle) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_skin) == offsetof(BLSE_HostAPI, scene_state) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_body_group) == offsetof(BLSE_HostAPI, scene_skin) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_visible) == offsetof(BLSE_HostAPI, scene_body_group) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_remove) == offsetof(BLSE_HostAPI, scene_visible) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_sequences) == offsetof(BLSE_HostAPI, scene_remove) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_available) == offsetof(BLSE_HostAPI, scene_sequences) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_world_light) == offsetof(BLSE_HostAPI, scene_available) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, scene_world_light_state) == offsetof(BLSE_HostAPI, scene_world_light) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, fx_start) == offsetof(BLSE_HostAPI, scene_world_light_state) + sizeof(void*));
    CHECK(sizeof(BLSE_SceneWorldLightState) == 252 && offsetof(BLSE_SceneWorldLightState, cube) == 32 &&
          offsetof(BLSE_SceneWorldLightState, lights) == 104 && offsetof(BLSE_SceneWorldLightState, point) == 112 &&
          offsetof(BLSE_SceneWorldLightState, status) == 124);
    CHECK(BLSE_SCENE_WORLD_OFF == static_cast<int>(SceneWorldSource::off) && BLSE_SCENE_WORLD_PLAYER == static_cast<int>(SceneWorldSource::player) &&
          BLSE_SCENE_WORLD_ENTITY == static_cast<int>(SceneWorldSource::entity) && BLSE_SCENE_WORLD_POINT == static_cast<int>(SceneWorldSource::point) &&
          BLSE_SCENE_TURN_VIEW == static_cast<int>(SceneWorldTurn::view) && BLSE_SCENE_TURN_WORLD == static_cast<int>(SceneWorldTurn::world));
    CHECK(sizeof(BLSE_SceneState) == 236 && offsetof(BLSE_SceneState, name) == 44 && offsetof(BLSE_SceneState, model) == 108);
    CHECK(BLSE_SCENE_MODEL == static_cast<int>(SceneLoop::model) && BLSE_SCENE_LOOP == static_cast<int>(SceneLoop::loop) &&
          BLSE_SCENE_HOLD == static_cast<int>(SceneLoop::hold));

    SECTION("effects: plugin API layout and the API without the game");
    CHECK(offsetof(BLSE_HostAPI, fx_move) == offsetof(BLSE_HostAPI, fx_start) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, fx_options) == offsetof(BLSE_HostAPI, fx_move) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, fx_stop) == offsetof(BLSE_HostAPI, fx_options) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, fx_list) == offsetof(BLSE_HostAPI, fx_stop) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, precache_particle) == offsetof(BLSE_HostAPI, fx_list) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, view_model) == offsetof(BLSE_HostAPI, precache_particle) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, screen_effect) == offsetof(BLSE_HostAPI, view_model) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, screen_effect_alpha) == offsetof(BLSE_HostAPI, screen_effect) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, fx_available) == offsetof(BLSE_HostAPI, screen_effect_alpha) + sizeof(void*));
    // 0.7: skill attempts and the cursor pointer come after the effects.
    CHECK(offsetof(BLSE_HostAPI, take_skill_attempts) == offsetof(BLSE_HostAPI, fx_available) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, skill_info) == offsetof(BLSE_HostAPI, take_skill_attempts) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, skill_result) == offsetof(BLSE_HostAPI, skill_info) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_cursor_pointer) == offsetof(BLSE_HostAPI, skill_result) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, time_scale) == offsetof(BLSE_HostAPI, hud_cursor_pointer) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, time_scale_current) == offsetof(BLSE_HostAPI, time_scale) + sizeof(void*));
    // 0.7: the camera hold in first person and hiding the game's HUD come after the game speed.
    CHECK(offsetof(BLSE_HostAPI, camera_override_ex) == offsetof(BLSE_HostAPI, time_scale_current) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hide_game_hud) == offsetof(BLSE_HostAPI, camera_override_ex) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, game_hud_hidden) == offsetof(BLSE_HostAPI, hide_game_hud) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, split_role) == offsetof(BLSE_HostAPI, game_hud_hidden) + sizeof(void*));
    // 0.7.1: Memory Expansion's process split, client-side bone callbacks, then AA HUD circles/rings (last).
    CHECK(offsetof(BLSE_HostAPI, split_linked) == offsetof(BLSE_HostAPI, split_role) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, split_send) == offsetof(BLSE_HostAPI, split_linked) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, add_client_bone_callback) == offsetof(BLSE_HostAPI, split_send) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, remove_client_bone_callback) == offsetof(BLSE_HostAPI, add_client_bone_callback) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_circle) == offsetof(BLSE_HostAPI, remove_client_bone_callback) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_ring) == offsetof(BLSE_HostAPI, hud_circle) + sizeof(void*) &&
          offsetof(BLSE_HostAPI, hud_z) == offsetof(BLSE_HostAPI, hud_ring) + sizeof(void*)); // 0.8: the UI framework functions follow
    CHECK(sizeof(BLSE_ClientBones) == 32 && offsetof(BLSE_ClientBones, bones) == 20 &&
          offsetof(BLSE_ClientBones, computed_bits) == 28);
    {
        // 0.7.1: client bone callback registry (order, in-place write, self-removal, owner removal).
        CHECK(client_bone_callback_count() == 0);
        CHECK(!add_client_bone_callback(91, nullptr, nullptr));
        struct BoneState { int calls = 0; float written = 0.0f; bool self_remove = false; } s1, s2;
        auto cb1 = [](void* u, const ClientBones& b) {
            auto* s = static_cast<BoneState*>(u);
            ++s->calls;
            if (b.bones && b.bone_count > 0) b.bones[3] = 42.0f;
            if (s->self_remove) remove_client_bone_callback(91, nullptr, nullptr); // no-op
        };
        auto cb2 = [](void* u, const ClientBones& b) {
            auto* s = static_cast<BoneState*>(u);
            ++s->calls;
            if (b.bones && b.bone_count > 0) s->written = b.bones[3];
        };
        CHECK(add_client_bone_callback(91, cb1, &s1) && add_client_bone_callback(92, cb2, &s2));
        CHECK(client_bone_callback_count() == 2);
        float mat[12] = {};
        ClientBones frame;
        frame.entity_index = 7;
        frame.entity_handle = 7u | (3u << 13);
        frame.bones = mat;
        frame.bone_count = 1;
        run_client_bone_callbacks(frame);
        CHECK(s1.calls == 1 && s2.calls == 1 && mat[3] == 42.0f && s2.written == 42.0f);
        CHECK(remove_client_bone_callback(91, cb1, &s1) && !remove_client_bone_callback(91, cb1, &s1));
        CHECK(client_bone_callback_count() == 1);
        client_bone_remove_owner(92);
        CHECK(client_bone_callback_count() == 0);
    }
    CHECK(BLSE_SPLIT_NONE == 0 && BLSE_SPLIT_WORLD == 1 && BLSE_SPLIT_SCREEN == 2);
    CHECK(BLSE_CAMERA_KEEP_MODE == 1);
    CHECK(sizeof(BLSE_SkillInfo) == 40 + 64 + 128 + 128 + 128 + 64 && offsetof(BLSE_SkillInfo, classname) == 40 &&
          offsetof(BLSE_SkillInfo, taken_by) == 40 + 64 + 128 + 128 + 128);
    CHECK(sizeof(BLSE_FxPlace) == 48 && offsetof(BLSE_FxPlace, entity) == 32 && offsetof(BLSE_FxPlace, screen) == 44);
    CHECK(sizeof(BLSE_FxOptions) == 36 && offsetof(BLSE_FxOptions, rgb) == 20 && offsetof(BLSE_FxOptions, life) == 28 &&
          offsetof(BLSE_FxOptions, until_death) == 32);
    CHECK(BLSE_FX_WORLD == static_cast<int>(FxPlaceKind::world) && BLSE_FX_SCREEN == static_cast<int>(FxPlaceKind::screen) &&
          BLSE_FX_TREE_COLORS == static_cast<int>(FxAttach::tree_colors) && BLSE_FX_RANDOM == static_cast<int>(FxScreen::random));
    {
        // No game: nothing is made, nothing crashes, and the reasons say why.
        const char* why = nullptr;
        CHECK(!fx_available(FxPlaceKind::world, &why) && why && *why);
        CHECK(!fx_available(FxPlaceKind::screen, &why) && why && *why);
        CHECK(fx_precache("fire") != FxResult::ok);
        CHECK(fx_precache(" bad") == FxResult::invalid);
        CHECK(fx_view_model(0) == 0 && fx_view_model(5) == 0);
        FxPlace p;
        CHECK(fx_manager().start(1, "w", "fire", p, FxOptions()) == FxResult::unavailable);
        CHECK(screen_overlay_set(1, "o", "effects/redvision", 1, 0, 0, 0xFFFFFF, frame_full, 0) == OverlayResult::unavailable);
        CHECK(screen_overlay_set(1, "o", "../x", 1, 0, 0, 0xFFFFFF, frame_full, 0) == OverlayResult::invalid);
        CHECK(screen_overlay_set(1, "o", "effects/redvision", 1, 0.5f, 0, 0xFFFFFF, frame_full, 0) == OverlayResult::invalid); // blur is a radius
        CHECK(screen_overlay_set(1, "o", "effects/redvision", 1, 0, 0, 0xFFFFFF, 3, 0) == OverlayResult::invalid);
        CHECK(BLSE_FX_FRAME_NONE == frame_none && BLSE_FX_FRAME_FULL == frame_full && BLSE_FX_FRAME_DELAY == frame_delay);
        CHECK(!screen_overlay_remove(1, "o") && screen_overlay_ids(1).empty());
        fx_remove_owner(1);
        fx_engine_restart(); // audit6 #2: forgets the material system and every overlay's material (no game: nothing to touch)
        CHECK(!screen_overlays_available() && screen_overlay_ids(1).empty());
    }
    {
        // Engine Fixes hooks client.dll's particle simulate (0x100af150) through hook_function at the first
        // level load: BLSE's byte checks accept a function whose start another plugin hooked through BLSE
        // (the recorded original bytes stand in for the jump), and nothing else.
        static unsigned char hooked[16] = {0x83, 0xEC, 0x44, 0x53, 0x56, 0x8B, 0xF1, 0x57, 0xC6, 0x44, 0x24, 0x0F, 0x00, 0x8B, 0x46, 0x0C};
        unsigned char expected[16];
        std::memcpy(expected, hooked, sizeof(hooked));
        CHECK(code_or_recorded_hook(hooked, expected, nullptr, sizeof(hooked)));
        hooked[0] = 0xE9; hooked[1] = 0x11; hooked[2] = 0x22; hooked[3] = 0x33; hooked[4] = 0x44; // a plugin's jump
        CHECK(!code_or_recorded_hook(hooked, expected, nullptr, sizeof(hooked)));        // not recorded: refused
        Patch hook;
        hook.address = reinterpret_cast<std::uintptr_t>(hooked);
        hook.size = 5;
        hook.owner = 4242;
        hook.kind = PatchKind::inline_hook;
        hook.label = "engine_fixes";
        hook.original.assign(expected, expected + 5);
        CHECK(patch_registry().claim(hook));
        CHECK(code_or_recorded_hook(hooked, expected, nullptr, sizeof(hooked)));         // recorded: accepted
        CHECK(code_or_recorded_hook(hooked + 5, expected + 5, nullptr, 11));           // a range after the hook
        const unsigned char masked[16] = {0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
        CHECK(code_or_recorded_hook(hooked, expected, masked, sizeof(hooked)));
        hooked[9] = 0x00;                                                             // a changed byte after the prefix
        CHECK(!code_or_recorded_hook(hooked, expected, nullptr, sizeof(hooked)));
        hooked[9] = 0x44;
        Patch other = hook;                                                          // no original bytes: not trusted
        CHECK(patch_registry().release(hook.address, hook.owner));
        other.original.clear();
        CHECK(patch_registry().claim(other));
        CHECK(!code_or_recorded_hook(hooked, expected, nullptr, sizeof(hooked)));
        CHECK(patch_registry().release(other.address, other.owner));
        CHECK(!code_or_recorded_hook(nullptr, expected, nullptr, 4) && !code_or_recorded_hook(hooked, expected, nullptr, 300));
        // audit6 #3: a record whose address is in no loaded module (its DLL was unloaded; another one may
        // be loaded there) is not trusted.
        std::vector<unsigned char> heap(hooked, hooked + sizeof(hooked));
        Patch stale = hook;
        stale.address = reinterpret_cast<std::uintptr_t>(heap.data());
        CHECK(patch_registry().claim(stale));
        CHECK(!code_or_recorded_hook(heap.data(), expected, nullptr, sizeof(hooked)));
        unsigned char copy[16];
        std::memcpy(copy, heap.data(), sizeof(copy));
        CHECK(patch_registry().restore_original(stale.address, copy, sizeof(copy)) == 0);
        CHECK(patch_registry().release(stale.address, stale.owner));
    }
}

static void test_split_gates() {
    SECTION("split gates: world_level_running, entity fence and wrong-process refusals (0.7.2 P1)");
    // Role 0 (single player): world_level_running() matches level_running() in every state.
    split_set_role_for_tests(split_none, false);
    set_client_level_running(false);
    for (bool active : {false, true}) {
        for (bool inside : {false, true}) {
            set_level_state_for_tests(active, inside);
            CHECK(world_level_running() == level_running());
            CHECK(world_level_running() == (active && !inside));
        }
    }
    // Role 2 (window process) showing the world's level with no local server level:
    // level_running() is true (client-side features), world_level_running() is false (server-side).
    split_set_role_for_tests(split_screen, true);
    set_level_state_for_tests(false, false);
    set_client_level_running(true);
    CHECK(level_running() && !world_level_running());
    {
        std::string err;
        const float origin[3] = {0, 0, 0};
        const std::uint32_t h = spawn_entity("prop_physics", origin, 0.0f, {}, err);
        CHECK(h == no_entity && err.find("not now") != std::string::npos);
    }
    // Entity lookups return null in linked role 2 even with a populated entity list.
    {
        static FakeEntity player;
        std::memset(fake_list, 0, sizeof(fake_list));
        put_entity(1, 3, &player, "player", "hero");
        set_entity_list(&fake_list_global);
        CHECK(entity_by_index(1) == nullptr);
        CHECK(entity_from_handle(handle_of(1, 3)) == nullptr);
        CHECK(find_entity_by_name("hero") == nullptr);
        // Unlinked role 2 (fallback) and role 0 see entities as usual.
        split_set_role_for_tests(split_screen, false);
        CHECK(entity_by_index(1) == &player);
        CHECK(entity_from_handle(handle_of(1, 3)) == &player);
        CHECK(find_entity_by_name("hero") == &player);
        split_set_role_for_tests(split_none, false);
        CHECK(entity_by_index(1) == &player);
        set_entity_list(nullptr);
    }
    // Saved data & outfits refused in linked role 2; accepted in role 0 and unlinked role 2.
    {
        struct MemStore : SaveStore {
            std::map<std::string, std::string> values;
            bool set(const char* k, const void* d, std::size_t n) override { if (!d) values.erase(k); else values[k].assign(static_cast<const char*>(d), n); return true; }
            bool get(const char* k, std::string& o) override { auto i = values.find(k); if (i == values.end()) return false; o = i->second; return true; }
            bool set_reserved(const char* k, const void* d, std::size_t n) override { return set(k, d, n); }
            bool get_reserved(const char* k, std::string& o) override { return get(k, o); }
        } store;
        set_shared_db_store(&store, GetCurrentThreadId());
        Json v = Json::make(Json::integer); v.i = 42;
        split_set_role_for_tests(split_none, false);
        CHECK(db_set("p1.val", &v));
        Json got;
        CHECK(db_get("p1.val", got) && got.i == 42);
        split_set_role_for_tests(split_screen, true);
        CHECK(!db_set("p1.val", &v));
        CHECK(!db_get("p1.val", got));
        std::vector<std::string> keys;
        CHECK(!db_keys("p1", keys));
        std::string why;
        CHECK(wear_outfit("any", &why) == 0 && why.find("world process") != std::string::npos);
        CHECK(!take_off_outfit());
        CHECK(set_player_model("models/test.mdl", 0, &why) == 0 && why.find("world process") != std::string::npos);
        split_set_role_for_tests(split_screen, false);
        CHECK(db_get("p1.val", got) && got.i == 42);
        set_shared_db_store(nullptr, 0);
    }
    // Role 1 (world): native plugins' window-only calls remain refused; Python's are bridged (0.8).
    {
        fake::reset();
        py::Api api = fake::api();
        MessageBus bus;
        PythonModule mod(api, bus, {"0.8", nullptr}, capture);
        CHECK(mod.install());
        HudOverlay ph;
        mod.set_hud(&ph);
        split_set_role_for_tests(split_world, true);
        set_level_state_for_tests(true, false);
        Object* r = fake::call("hud_set", {fake::str("a"), fake::str("hi"), fake::integer(0), fake::integer(0)});
        CHECK(as_int(r) == 1 && ph.elements().size() == 1 && !fake::error); py::decref(r);
        r = fake::call("hud_box", {fake::str("b"), fake::integer(0), fake::integer(0), fake::real(0.1), fake::real(0.1)});
        CHECK(as_int(r) == 1 && ph.elements().size() == 2 && !fake::error); py::decref(r);
        r = fake::call("hud_cursor", {fake::integer(1)});
        CHECK(as_int(r) == 1 && cursor_mode() && !fake::error); py::decref(r);
        r = fake::call("hud_cursor", {fake::integer(0)});
        CHECK(as_int(r) == 1 && !cursor_mode() && !fake::error); py::decref(r);
        // Native plugin owner (1) and non-Python menu calls: still refused in world process.
        CHECK(scene_set(1, "s", 0, 0, 0.2f, 0.2f) == SceneResult::unavailable);
        CHECK(!menu_block(1, "inventory", true));
        CHECK(!set_menu_backdrop(1, "game_menu", "materials/test.jpg"));
        CHECK(menu_set_text("inventory", "Title", "nope") != MenuResult::ok);
        CHECK(menu_press("inventory", "Close") != MenuResult::ok);
        // Role 0: accepted as today.
        split_set_role_for_tests(split_none, false);
        ph.remove_owner(python_owner);
        r = fake::call("hud_set", {fake::str("a"), fake::str("hi"), fake::integer(0), fake::integer(0)});
        CHECK(as_int(r) == 1 && ph.elements().size() == 1); py::decref(r);
        CHECK(menu_block(1, "inventory", true));
        menu_unblock_owner(1);
        mod.set_hud(nullptr);
        fake::reset();
    }
    // Clean up global test state.
    set_level_state_for_tests(false, false);
    set_client_level_running(false);
    split_set_role_for_tests(split_none, false);
}

static void test_split_bridge() {
    SECTION("split bridge core: codec, dedupe, owners, mirrored scope and bus (0.7.2 P2)");
    // Binary codec round trip of every type.
    {
        LinkWriter w;
        const float vin[3] = {1.5f, -2.25f, 300.0f};
        w.u8(0xABu);
        w.u16(0x1234u);
        w.i16(-12345);
        w.u32(0xDEADBEEFu);
        w.i32(-987654321);
        w.f32(3.25f);
        w.str("hello world");
        w.str(static_cast<const char*>(nullptr));
        w.vec3(vin);
        CHECK(w.ok());
        LinkReader r(w.data().data(), w.data().size());
        CHECK(r.ok());
        CHECK(r.u8() == 0xABu);
        CHECK(r.u16() == 0x1234u);
        CHECK(r.i16() == -12345);
        CHECK(r.u32() == 0xDEADBEEFu);
        CHECK(r.i32() == -987654321);
        CHECK(r.f32() == 3.25f);
        CHECK(r.str() == "hello world");
        CHECK(r.str().empty());
        float vout[3] = {};
        r.vec3(vout);
        CHECK(r.ok() && r.at_end());
        CHECK(vout[0] == 1.5f && vout[1] == -2.25f && vout[2] == 300.0f);
        // Overrun marks reader !ok().
        CHECK(r.u8() == 0 && !r.ok());
        // Truncated string length marks !ok().
        std::string bad = w.data();
        bad.resize(3); // version + 2 bytes, short for full payload
        LinkReader rt(bad.data(), bad.size());
        CHECK(rt.ok());
        (void)rt.u32();
        CHECK(!rt.ok());
        // Wrong version byte or empty payload -> !ok().
        const char bad_ver[2] = {2, 0};
        CHECK(!LinkReader(bad_ver, 2).ok());
        CHECK(!LinkReader("", 0).ok());
        // Overlong string -> !writer.ok().
        LinkWriter wlong;
        wlong.str(std::string(70000, 'a'));
        CHECK(!wlong.ok());
    }
    // OneShotDedupe: same side never drops; other side within 1 s drops once; after 1 s keeps; ring wrap.
    {
        OneShotDedupe d;
        const std::uint64_t k1 = fnv1a_f32_100(fnv1a_str(fnv1a_begin(), "sound.wav"), 0.751f);
        const std::uint64_t k1_near = fnv1a_f32_100(fnv1a_str(fnv1a_begin(), "sound.wav"), 0.754f);
        CHECK(k1 == k1_near); // rounded to 1/100
        CHECK(!d.drop(k1, 10.0, false));
        CHECK(!d.drop(k1, 10.2, false)); // same side never drops
        CHECK(d.drop(k1, 10.5, true));   // other side within 1 s drops once (consumes 10.0)
        CHECK(d.drop(k1, 10.6, true));   // consumes 10.2
        CHECK(!d.drop(k1, 10.7, true));  // nothing left to consume
        CHECK(!d.drop(k1, 12.0, false)); // > 1 s later: kept
        // Ring wrap (> 64 entries) evicts old entry.
        d.clear();
        CHECK(!d.drop(999, 100.0, false));
        for (std::uint64_t i = 1; i <= OneShotDedupe::capacity; ++i) CHECK(!d.drop(1000 + i, 100.1, false));
        CHECK(!d.drop(999, 100.2, true)); // 999 was evicted
    }
    // RemoteOwners: python, known local plugin, unknown synthetic distinct and reserved.
    {
        RemoteOwners ro;
        auto lookup = [](const char* n) -> Owner { return n && !_stricmp(n, "known_mod") ? static_cast<Owner>(42) : static_cast<Owner>(0); };
        CHECK(ro.owner_for("python", lookup) == python_owner);
        CHECK(ro.owner_for("known_mod", lookup) == 42);
        const Owner syn_a = ro.owner_for("alpha", lookup);
        const Owner syn_b = ro.owner_for("beta", lookup);
        CHECK(syn_a != 0 && syn_a != internal_owner && syn_a != python_owner);
        CHECK(syn_b != 0 && syn_b != internal_owner && syn_b != python_owner);
        CHECK(syn_a != syn_b);
        CHECK(ro.owner_for("alpha", lookup) == syn_a); // stable
        auto name_lookup = [](Owner o) -> const char* { return o == 42 ? "known_mod" : nullptr; };
        CHECK(RemoteOwners::name_of(python_owner, name_lookup) == "python");
        CHECK(RemoteOwners::name_of(42, name_lookup) == "known_mod");
        CHECK(RemoteOwners::name_of(99, name_lookup).empty());
    }
    // split_mirrored_topic and MirroredScope nesting.
    {
        CHECK(split_mirrored_topic(BLSE_MSG_POST_LOAD));
        CHECK(split_mirrored_topic(BLSE_MSG_ENGINE_RESTART));
        CHECK(split_mirrored_topic(BLSE_MSG_LEVEL_INIT));
        CHECK(split_mirrored_topic(BLSE_MSG_LEVEL_SHUTDOWN));
        CHECK(!split_mirrored_topic(BLSE_MSG_GAME_FRAME));
        CHECK(!split_mirrored_topic(BLSE_MSG_DAMAGE));
        CHECK(!split_mirrored_topic("custom.topic"));
        CHECK(!split_mirrored());
        {
            MirroredScope outer;
            CHECK(split_mirrored());
            {
                MirroredScope inner;
                CHECK(split_mirrored());
            }
            CHECK(split_mirrored());
        }
        CHECK(!split_mirrored());
    }
    // MessageBus::revision, external_subscriber_count, and mirrored publish scope.
    {
        MessageBus bus;
        CHECK(bus.revision() == 0);
        bool seen_mirrored = false, seen_local = true;
        auto cb_m = [](const char*, const void*, std::size_t, void* u) { *static_cast<bool*>(u) = split_mirrored(); };
        const Subscription s_int = bus.subscribe(internal_owner, BLSE_MSG_KEY_DOWN, cb_m, &seen_local);
        CHECK(bus.revision() == 1);
        CHECK(bus.subscriber_count(BLSE_MSG_KEY_DOWN) == 1 && bus.external_subscriber_count(BLSE_MSG_KEY_DOWN) == 0);
        const Subscription s_ext = bus.subscribe(5, BLSE_MSG_KEY_DOWN, cb_m, &seen_local);
        CHECK(bus.revision() == 2);
        CHECK(bus.subscriber_count(BLSE_MSG_KEY_DOWN) == 2 && bus.external_subscriber_count(BLSE_MSG_KEY_DOWN) == 1);
        bus.publish(BLSE_MSG_KEY_DOWN, "F5", 2);
        CHECK(!seen_local);
        const Subscription s_li = bus.subscribe(5, BLSE_MSG_LEVEL_INIT, cb_m, &seen_mirrored);
        bus.publish(BLSE_MSG_LEVEL_INIT, "sm_hub_1", 8);
        CHECK(seen_mirrored && !split_mirrored());
        CHECK(bus.unsubscribe(5, s_ext) && bus.revision() == 4);
        CHECK(bus.external_subscriber_count(BLSE_MSG_KEY_DOWN) == 0);
        bus.remove_owner(5);
        CHECK(bus.revision() == 5);
        bus.remove_owner(5); // nothing removed -> revision unchanged
        CHECK(bus.revision() == 5);
        (void)s_int;
        (void)s_li;
    }
    // Deferred Python delivery preserves split_mirrored() from when it was queued.
    {
        fake::reset();
        py::Api api = fake::api();
        MessageBus bus;
        PythonModule mod(api, bus, {"0.7.2", nullptr}, capture);
        CHECK(mod.install());
        std::vector<bool> observed;
        Object* cb = fake::func([&](Object*) -> Object* {
            observed.push_back(split_mirrored());
            py::incref(&fake::none_obj);
            return &fake::none_obj;
        });
        Object* tok = fake::call("subscribe", {fake::str("custom.def"), cb});
        CHECK(as_int(tok) > 0); py::decref(tok);
        {
            InternalsScope in;
            {
                MirroredScope ms;
                bus.publish("custom.def", "a", 1);
            }
            bus.publish("custom.def", "b", 1);
        }
        CHECK(observed.empty() && mod.deferred_count() == 2);
        mod.flush_deferred();
        CHECK(observed.size() == 2 && observed[0] == true && observed[1] == false);
        CHECK(!split_mirrored());
        fake::reset();
    }
    CHECK(std::strcmp(BLSE_MSG_SPLIT_LINK, "blse.split_link") == 0);
    // R2: link poll transitions handle drop without draining stale incoming, and fast 1->0->1 reconnects.
    {
        bool last_linked = false;
        std::uint64_t last_gen = 0;
        // Idle disconnected: nothing happens.
        auto a = split_link_poll_step(last_linked, last_gen, false, 0);
        CHECK(!a.fire_down && !a.fire_up && !a.take_incoming && !last_linked);
        // First connect (gen 1): fire_up + take_incoming.
        a = split_link_poll_step(last_linked, last_gen, true, 1);
        CHECK(!a.fire_down && a.fire_up && a.take_incoming && last_linked && last_gen == 1);
        // Steady connected (same gen): take_incoming only.
        a = split_link_poll_step(last_linked, last_gen, true, 1);
        CHECK(!a.fire_down && !a.fire_up && a.take_incoming && last_linked && last_gen == 1);
        // Fast 1->0->1 reconnect between polls (gen 2): fire_down, then fire_up, then take new incoming.
        a = split_link_poll_step(last_linked, last_gen, true, 2);
        CHECK(a.fire_down && a.fire_up && a.take_incoming && last_linked && last_gen == 2);
        // Drop (1->0): fire_down only, never take stale incoming.
        a = split_link_poll_step(last_linked, last_gen, false, 2);
        CHECK(a.fire_down && !a.fire_up && !a.take_incoming && !last_linked);
        // Reconnect after drop (gen 3): fire_up + take_incoming.
        a = split_link_poll_step(last_linked, last_gen, true, 3);
        CHECK(!a.fire_down && a.fire_up && a.take_incoming && last_linked && last_gen == 3);
    }
}

static void test_split_appearance() {
    SECTION("split appearance and player scale bridge (0.7.2 P3)");
    // encode_look / decode_look round trip.
    {
        LinkLook in;
        in.index = 7;
        BoneMod bm;
        bm.scale[0] = 2.0f; bm.scale[1] = 1.5f; bm.scale[2] = 0.5f;
        bm.offset[0] = 1.0f; bm.offset[1] = -2.0f; bm.offset[2] = 3.5f;
        bm.angles[0] = 10.0f; bm.angles[1] = -20.0f; bm.angles[2] = 30.0f;
        bm.options = bone_alone;
        in.bones.push_back({"Bip01 Head", bm});
        in.materials.emplace_back("models/character/body", "");
        in.materials.emplace_back("models/character/coat", "models/character/coat_alt");
        in.alpha = 120;
        LinkWriter w;
        encode_look(w, in);
        CHECK(w.ok());
        LinkReader r(w.data().data(), w.data().size());
        LinkLook out;
        CHECK(decode_look(r, out) && r.at_end());
        CHECK(out.index == 7 && out.bones.size() == 1 && out.materials.size() == 2 && out.alpha == 120);
        CHECK(out.bones[0].name == "Bip01 Head" && out.bones[0].mod.scale[0] == 2.0f && (out.bones[0].mod.options & bone_alone));
        CHECK(out.materials[0].first == "models/character/body" && out.materials[0].second.empty());
        CHECK(out.materials[1].second == "models/character/coat_alt");
        // Empty look = removal.
        LinkLook empty;
        empty.index = 7;
        LinkWriter we;
        encode_look(we, empty);
        LinkReader re(we.data().data(), we.data().size());
        LinkLook empty_out;
        CHECK(decode_look(re, empty_out) && empty_out.index == 7 && empty_out.empty());
        // More than max_studio_bones refused.
        LinkWriter wbad;
        wbad.u16(7);
        wbad.u16(static_cast<std::uint16_t>(max_studio_bones + 1));
        LinkReader rbad(wbad.data().data(), wbad.data().size());
        LinkLook bad_out;
        CHECK(!decode_look(rbad, bad_out));
        // Invalid alpha refused.
        LinkWriter walpha;
        walpha.u16(7); walpha.u16(0); walpha.u16(0); walpha.i16(255);
        LinkReader ralpha(walpha.data().data(), walpha.data().size());
        CHECK(!decode_look(ralpha, bad_out));
    }
    // Remote look resolved by bone names on a fake studiohdr_t matches local apply_bone_mods.
    {
        // Build a minimal 2-bone studiohdr_t: bone 0 "Root" (parent -1), bone 1 "Head" (parent 0).
        std::vector<unsigned char> hdr(0x400, 0);
        const int n = 2, table = 0x100;
        std::memcpy(hdr.data() + 0xf0, &n, 4);
        std::memcpy(hdr.data() + 0xf4, &table, 4);
        const char* names[2] = {"Root", "Head"};
        const int parents[2] = {-1, 0};
        for (int b = 0; b < 2; ++b) {
            const int bone_at = table + b * 0xa0;
            const int name_at = 0x300 + b * 32;
            const int rel = name_at - bone_at;
            std::memcpy(hdr.data() + bone_at, &rel, 4);
            std::memcpy(hdr.data() + bone_at + 4, &parents[b], 4);
            std::memcpy(hdr.data() + name_at, names[b], std::strlen(names[b]) + 1);
        }
        BoneMod bm;
        bm.scale[0] = bm.scale[1] = bm.scale[2] = 2.0f;
        bm.offset[2] = 5.0f;
        LinkLook ll;
        ll.index = 9;
        ll.bones.push_back({"head", bm}); // case-insensitive bone match
        appearance_test_apply_remote_look(ll);
        CHECK(appearance_test_remote_look_count() == 1);
        float remote_bones[24] = {
            1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 10,
            1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 20,
        };
        float local_bones[24];
        std::memcpy(local_bones, remote_bones, sizeof(remote_bones));
        const bool rebuilt[2] = {true, true};
        const BoneMod* mods[2] = {nullptr, &bm};
        apply_bone_mods(2, parents, rebuilt, mods, local_bones);
        CHECK(appearance_test_resolve_and_apply_remote(9, hdr.data(), rebuilt, remote_bones));
        for (int i = 0; i < 24; ++i) CHECK(std::fabs(remote_bones[i] - local_bones[i]) < 1e-5f);
        appearance_test_drop_remote();
        CHECK(appearance_test_remote_look_count() == 0);
    }
    // Dirty set & move bridge with fake sender; role 0 sends nothing.
    {
        static std::vector<std::pair<std::string, std::string>> sent;
        sent.clear();
        split_bridge_set_test_sender([](const char* name, const std::string& payload) { sent.emplace_back(name, payload); });
        // Role 0: no messages.
        split_set_role_for_tests(split_none, false);
        models_test_reset_move_state();
        models_test_send_move(0.5f, 0.5f);
        LinkLook ll;
        ll.index = 5;
        ll.alpha = 100;
        appearance_test_set_dirty_and_flush(5, ll);
        CHECK(sent.empty());
        // Role 1 linked: sends look and move when changed, nothing when unchanged.
        split_set_role_for_tests(split_world, true);
        models_test_reset_move_state();
        models_test_send_move(0.5f, 0.5f);
        CHECK(sent.size() == 1 && sent[0].first == "move");
        models_test_send_move(0.5f, 0.5f); // unchanged -> no message
        CHECK(sent.size() == 1);
        appearance_test_set_dirty_and_flush(5, ll);
        CHECK(sent.size() == 2 && sent[1].first == "look");
        LinkReader rl(sent[1].second.data(), sent[1].second.size());
        LinkLook decoded;
        CHECK(decode_look(rl, decoded) && decoded.index == 5 && decoded.alpha == 100);
        // Clearing sends an empty removal message.
        LinkLook clear_ll;
        clear_ll.index = 5;
        appearance_test_set_dirty_and_flush(5, clear_ll);
        CHECK(sent.size() == 3 && sent[2].first == "look");
        LinkReader rc(sent[2].second.data(), sent[2].second.size());
        LinkLook decoded_clear;
        CHECK(decode_look(rc, decoded_clear) && decoded_clear.index == 5 && decoded_clear.empty());
        // Clean up.
        models_test_send_move(1.0f, 1.0f);
        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
    }
}

static void test_split_fx() {
    SECTION("split particle effects and screen overlays bridge (0.7.2 P4)");
    // FxLinkMessage codec for all 5 ops.
    {
        FxLinkMessage in;
        in.op = fx_op_start;
        in.owner = "mod.alpha";
        in.id = "aura";
        in.definition = "fire_aura";
        in.place.kind = FxPlaceKind::entity;
        in.place.position[0] = 1.5f; in.place.position[1] = -2.0f; in.place.position[2] = 3.25f;
        in.place.angles[0] = 10.0f; in.place.angles[1] = 20.0f; in.place.angles[2] = 30.0f;
        in.entity_index = 42;
        in.place.entity = 42;
        in.place.attach = FxAttach::bone;
        in.point = 9;
        in.place.name = "Bip01 Head";
        in.place.screen = FxScreen::border;
        in.options.rate = 2.5f; in.options.rate_set = true;
        in.options.size = 1.5f; in.options.size_set = true;
        in.options.alpha = 0.75f; in.options.alpha_set = true;
        in.options.rgb = 0x112233; in.options.color_set = true;
        in.options.third_person = true;
        in.options.until_death = true;
        in.options.life = 12.5f;
        const std::string bytes = encode_fx_link(in);
        FxLinkMessage out;
        CHECK(decode_fx_link(bytes.data(), bytes.size(), out));
        CHECK(out.op == fx_op_start && out.owner == "mod.alpha" && out.id == "aura" && out.definition == "fire_aura");
        CHECK(out.place.kind == FxPlaceKind::entity && out.entity_index == 42 && out.point == 9);
        CHECK(out.place.attach == FxAttach::bone && out.place.name == "Bip01 Head" && out.place.screen == FxScreen::border);
        CHECK(out.options.rate_set && out.options.rate == 2.5f && out.options.size_set && out.options.size == 1.5f);
        CHECK(out.options.alpha_set && out.options.alpha == 0.75f && out.options.color_set && out.options.rgb == 0x112233);
        CHECK(out.options.third_person && out.options.until_death && out.options.life == 12.5f);

        // move op
        FxLinkMessage mv;
        mv.op = fx_op_move;
        mv.owner = "python";
        mv.id = "w1";
        mv.place.kind = FxPlaceKind::world;
        mv.place.position[0] = 100.0f; mv.place.position[1] = 200.0f; mv.place.position[2] = 300.0f;
        const std::string mv_bytes = encode_fx_link(mv);
        FxLinkMessage mv_out;
        CHECK(decode_fx_link(mv_bytes.data(), mv_bytes.size(), mv_out));
        CHECK(mv_out.op == fx_op_move && mv_out.place.kind == FxPlaceKind::world && mv_out.place.position[0] == 100.0f);

        // options op
        FxLinkMessage op;
        op.op = fx_op_options;
        op.owner = "python";
        op.id = "w1";
        op.options.alpha = 0.25f; op.options.alpha_set = true;
        const std::string op_bytes = encode_fx_link(op);
        FxLinkMessage op_out;
        CHECK(decode_fx_link(op_bytes.data(), op_bytes.size(), op_out));
        CHECK(op_out.op == fx_op_options && op_out.options.alpha_set && op_out.options.alpha == 0.25f);

        // stop op
        FxLinkMessage st;
        st.op = fx_op_stop;
        st.owner = "python";
        st.id = "w1";
        st.now = true;
        const std::string st_bytes = encode_fx_link(st);
        FxLinkMessage st_out;
        CHECK(decode_fx_link(st_bytes.data(), st_bytes.size(), st_out));
        CHECK(st_out.op == fx_op_stop && st_out.now);

        // owner_gone op
        FxLinkMessage og;
        og.op = fx_op_owner_gone;
        og.owner = "mod.alpha";
        const std::string og_bytes = encode_fx_link(og);
        FxLinkMessage og_out;
        CHECK(decode_fx_link(og_bytes.data(), og_bytes.size(), og_out));
        CHECK(og_out.op == fx_op_owner_gone && og_out.owner == "mod.alpha");
        CHECK(!decode_fx_link(og_bytes.data(), 1, og_out));
    }

    // OverlayLinkMessage codec for all 4 ops.
    {
        OverlayLinkMessage in;
        in.op = overlay_op_set;
        in.owner = "python";
        in.id = "tint";
        in.material = "effects/redvision";
        in.alpha = 0.6f;
        in.blur = 0.004f;
        in.expand = 0.1f;
        in.rgb = 0xAA2211;
        in.frame = frame_delay;
        in.order = -5;
        in.visible = true;
        const std::string bytes = encode_overlay_link(in);
        OverlayLinkMessage out;
        CHECK(decode_overlay_link(bytes.data(), bytes.size(), out));
        CHECK(out.op == overlay_op_set && out.owner == "python" && out.id == "tint" && out.material == "effects/redvision");
        CHECK(out.alpha == 0.6f && out.blur == 0.004f && out.expand == 0.1f && out.rgb == 0xAA2211);
        CHECK(out.frame == frame_delay && out.order == -5 && out.visible);

        OverlayLinkMessage al;
        al.op = overlay_op_alpha; al.owner = "python"; al.id = "tint"; al.alpha = 0.25f;
        const std::string al_b = encode_overlay_link(al);
        CHECK(decode_overlay_link(al_b.data(), al_b.size(), out) && out.op == overlay_op_alpha && out.alpha == 0.25f);

        OverlayLinkMessage rm;
        rm.op = overlay_op_remove; rm.owner = "python"; rm.id = "tint";
        const std::string rm_b = encode_overlay_link(rm);
        CHECK(decode_overlay_link(rm_b.data(), rm_b.size(), out) && out.op == overlay_op_remove && out.id == "tint");

        OverlayLinkMessage og;
        og.op = overlay_op_owner_gone; og.owner = "mod.beta";
        const std::string og_b = encode_overlay_link(og);
        CHECK(decode_overlay_link(og_b.data(), og_b.size(), out) && out.op == overlay_op_owner_gone && out.owner == "mod.beta");
    }

    // RemoteFxTable operations: start, move, options, stop, owner_gone, list, state.
    {
        RemoteFxTable table;
        FxPlace p;
        p.kind = FxPlaceKind::entity;
        p.entity = 7;
        p.attach = FxAttach::bone;
        p.name = "Bip01 Head";
        FxOptions o;
        o.alpha = 0.8f; o.alpha_set = true; o.until_death = true;
        CHECK(table.start(11, "mod.a", "e1", "fire", p, 7, 12, 0x1007, o, true) == FxResult::ok);
        CHECK(table.list(11).size() == 1 && table.list(11)[0] == "e1");
        FxStateInfo info;
        CHECK(table.state(11, "e1", info) && info.made && !info.pending && info.definition == "fire" && info.options.until_death);
        FxPlace p2;
        p2.kind = FxPlaceKind::world;
        p2.position[0] = 10.0f; p2.position[1] = 20.0f; p2.position[2] = 30.0f;
        CHECK(table.move(11, "e1", p2, 0, -1, 0) == FxResult::ok);
        CHECK(table.state(11, "e1", info) && info.place.kind == FxPlaceKind::world && info.place.position[0] == 10.0f);
        o.rate = 2.0f; o.rate_set = true;
        CHECK(table.set_options(11, "e1", o) == FxResult::ok);
        CHECK(table.state(11, "e1", info) && info.options.rate_set && info.options.rate == 2.0f);
        CHECK(table.start(22, "mod.b", "e2", "smoke", p2, 0, -1, 0, o, false) == FxResult::ok);
        CHECK(table.state(22, "e2", info) && !info.made && info.pending);
        RemoteFxEntry removed;
        CHECK(table.stop(11, "e1", &removed) && removed.owner_name == "mod.a");
        CHECK(!table.stop(11, "e1"));
        auto gone = table.remove_owner(22);
        CHECK(gone.size() == 1 && gone[0].id == "e2" && table.size() == 0);
        // Split-mode >128 client effects: RemoteFxTable accepts up to max_fx_client (512) and refuses 513th.
        for (int i = 0; i < max_fx_client; ++i) {
            char eid[24];
            std::snprintf(eid, sizeof(eid), "fx_%d", i);
            CHECK(table.start(33, "mod.bulk", eid, "fire", p2, 0, -1, 0, o, true) == FxResult::ok);
        }
        CHECK(table.size() == static_cast<std::size_t>(max_fx_client));
        CHECK(table.start(34, "mod.over", "fx_over", "fire", p2, 0, -1, 0, o, true) == FxResult::full);
        CHECK(table.start(33, "mod.bulk", "fx_0", "smoke", p2, 0, -1, 0, o, true) == FxResult::ok); // replace at cap succeeds
        CHECK(table.clear().size() == static_cast<std::size_t>(max_fx_client) && table.size() == 0);
    }

    // Window role 2 screen-place forwarding vs mirrored no-op vs role 0 unchanged.
    {
        static std::vector<std::pair<std::string, std::string>> sent;
        sent.clear();
        split_bridge_set_test_sender([](const char* name, const std::string& payload) {
            sent.push_back({name, payload});
        });
        FxPlace sc;
        sc.kind = FxPlaceKind::screen;
        sc.screen = FxScreen::border;
        FxOptions o;
        // Role 0: no bridge message sent.
        split_set_role_for_tests(split_none, false);
        (void)fx_start(python_owner, "sp", "fire", sc, o);
        CHECK(sent.empty());
        // Role 2 linked, local context: sends fx_screen start, supports fx_list/fx_state/fx_set_options/fx_move, and stops cleanly.
        MessageBus fx_bus;
        init_fx(fx_bus, GetCurrentThreadId(), nullptr);
        split_set_role_for_tests(split_screen, true);
        CHECK(fx_start(python_owner, "s_loc", "fire", sc, o) == FxResult::ok);
        CHECK(sent.size() == 1 && sent[0].first == "fx_screen");
        FxLinkMessage decoded;
        CHECK(decode_fx_link(sent[0].second.data(), sent[0].second.size(), decoded) && decoded.op == fx_op_start && decoded.place.screen == FxScreen::border);
        // R6: fx_list and fx_state include window-started screen effects, and fx_set_options updates state.
        const auto listed = fx_list(python_owner);
        CHECK(listed.size() == 1 && listed[0] == "s_loc");
        FxStateInfo sinfo;
        CHECK(fx_state(python_owner, "s_loc", sinfo) && sinfo.definition == "fire" && sinfo.place.kind == FxPlaceKind::screen && sinfo.place.screen == FxScreen::border);
        FxOptions o2 = o; o2.alpha = 0.4f; o2.alpha_set = true;
        CHECK(fx_set_options(python_owner, "s_loc", o2) == FxResult::ok);
        CHECK(sent.size() == 2 && sent[1].first == "fx_screen");
        CHECK(fx_state(python_owner, "s_loc", sinfo) && sinfo.options.alpha_set && sinfo.options.alpha == 0.4f);
        FxPlace sc2 = sc; sc2.screen = FxScreen::center;
        CHECK(fx_move(python_owner, "s_loc", sc2) == FxResult::ok);
        CHECK(sent.size() == 3 && sent[2].first == "fx_screen");
        CHECK(fx_state(python_owner, "s_loc", sinfo) && sinfo.place.screen == FxScreen::center);
        CHECK(fx_stop(python_owner, "s_loc", true));
        CHECK(sent.size() == 4 && sent[3].first == "fx_screen");
        CHECK(decode_fx_link(sent[3].second.data(), sent[3].second.size(), decoded) && decoded.op == fx_op_stop && decoded.now);
        CHECK(!fx_state(python_owner, "s_loc", sinfo));
        // R6: snapshot drop keeps window_screen_fx (screen effects survive level changes), while link_down clears it.
        CHECK(fx_start(python_owner, "s_keep", "fire", sc, o) == FxResult::ok);
        split_bridge_run_drop_for_tests();
        CHECK(fx_state(python_owner, "s_keep", sinfo));
        split_bridge_clear_bus_for_tests();
        split_bridge_link_changed(false);
        CHECK(!fx_state(python_owner, "s_keep", sinfo));
        // Role 2 linked, mirrored context: no-op returning ok, no message sent.
        const std::size_t before_mir = sent.size();
        {
            MirroredScope mirrored;
            CHECK(fx_start(python_owner, "s_mir", "fire", sc, o) == FxResult::ok);
            CHECK(sent.size() == before_mir);
        }
        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
    }
}

static void test_split_camera_sound_speed_hud() {
    SECTION("split camera, sound, game speed and HUD hide bridge (0.7.2 P5)");
    // CameraLinkMessage codec for all 4 ops.
    {
        CameraLinkMessage in;
        in.op = camera_op_view;
        in.owner = "mod.cam";
        in.has_origin = true; in.origin[0] = 10.0f; in.origin[1] = -20.5f; in.origin[2] = 64.0f;
        in.has_angles = true; in.angles[0] = 5.0f; in.angles[1] = 180.0f; in.angles[2] = 0.0f;
        in.keep_mode = true;
        const std::string bytes = encode_camera_link(in);
        CameraLinkMessage out;
        CHECK(decode_camera_link(bytes.data(), bytes.size(), out));
        CHECK(out.op == camera_op_view && out.owner == "mod.cam" && out.has_origin && out.has_angles && out.keep_mode);
        CHECK(out.origin[0] == 10.0f && out.origin[1] == -20.5f && out.angles[1] == 180.0f);

        CHECK(!out.mirrored);
        CameraLinkMessage cl; cl.op = camera_op_clear; cl.mirrored = true;
        const std::string cl_b = encode_camera_link(cl);
        CHECK(decode_camera_link(cl_b.data(), cl_b.size(), out) && out.op == camera_op_clear && out.mirrored);

        CameraLinkMessage og; og.op = camera_op_owner_gone; og.owner = "python";
        const std::string og_b = encode_camera_link(og);
        CHECK(decode_camera_link(og_b.data(), og_b.size(), out) && out.op == camera_op_owner_gone && out.owner == "python");

        CameraLinkMessage md; md.op = camera_op_mode; md.third = true;
        const std::string md_b = encode_camera_link(md);
        CHECK(decode_camera_link(md_b.data(), md_b.size(), out) && out.op == camera_op_mode && out.third);
    }

    { // Sounds that wait for the loading screen.
        const auto sound = [](std::uint8_t op, const char* file, int entity, const char* owner) {
            SoundLinkMessage m;
            m.op = op;
            m.file = file;
            m.entity_index = static_cast<std::uint16_t>(entity);
            m.owner = owner;
            return m;
        };
        WaitingSounds w;
        CHECK(w.empty());
        // A plugin in both processes asks twice: heard once. The same side asking twice means twice.
        w.add(sound(sound_op_play, "a.wav", 0, "mymod"), true);
        w.add(sound(sound_op_play, "a.wav", 0, "mymod"), false);
        CHECK(w.take().size() == 1 && w.empty());
        w.add(sound(sound_op_play, "a.wav", 0, "mymod"), true); // other mods' and other entities' sounds are their own
        w.add(sound(sound_op_play, "a.wav", 0, "other"), false);
        w.add(sound(sound_op_on, "a.wav", 5, "mymod"), true);
        w.add(sound(sound_op_on, "a.wav", 6, "mymod"), false);
        CHECK(w.take().size() == 4);
        w.add(sound(sound_op_play, "a.wav", 0, "mymod"), true);
        w.add(sound(sound_op_play, "a.wav", 0, "mymod"), false);
        w.end_level(true); // the link breaks: the window's own request stays
        CHECK(w.take().size() == 1);
        w.add(sound(sound_op_play, "a.wav", 0, ""), false);
        w.add(sound(sound_op_play, "a.wav", 0, ""), false);
        w.add(sound(sound_op_play, "a.wav", 0, ""), true);
        w.add(sound(sound_op_play, "a.wav", 0, ""), true);
        CHECK(w.take().size() == 2);
        // The window's level ends: what the world asked for its next level stays, and the other way round.
        w.add(sound(sound_op_play, "old.wav", 0, ""), false);
        w.add(sound(sound_op_on, "new.wav", 7, ""), true);
        w.end_level(false);
        auto left = w.take();
        CHECK(left.size() == 1 && left[0].file == "new.wav" && left[0].entity_index == 7);
        w.add(sound(sound_op_on, "new.wav", 7, ""), true);
        w.end_level(true);
        CHECK(w.empty());
        // stop_sound: on that entity, or without one the sounds that have none.
        w.add(sound(sound_op_on, "x.wav", 7, ""), true);
        w.add(sound(sound_op_play, "x.wav", 0, ""), true);
        w.stop("X.WAV", 0);
        left = w.take();
        CHECK(left.size() == 1 && left[0].op == sound_op_on);
        for (int i = 0; i < 40; ++i) w.add(sound(sound_op_on, "y.wav", i + 1, ""), true);
        CHECK(w.take().size() == WaitingSounds::capacity);
        SoundLinkMessage end, back;
        end.op = sound_op_level_end;
        const std::string bytes = encode_sound_link(end);
        CHECK(decode_sound_link(bytes.data(), bytes.size(), back) && back.op == sound_op_level_end);
        end.op = 6;
        const std::string unknown = encode_sound_link(end);
        CHECK(!decode_sound_link(unknown.data(), unknown.size(), back));
    }
    // SoundLinkMessage codec and dedupe (window own call + world copy within 1 s -> once; 2 s apart -> twice).
    {
        SoundLinkMessage in;
        in.op = sound_op_at;
        in.owner = "python";
        in.file = "player/pl_wade2.wav";
        in.volume = 0.8f;
        in.pitch = 105;
        in.attenuation = 0.75f;
        in.origin[0] = 1.0f; in.origin[1] = 2.0f; in.origin[2] = 3.0f;
        in.entity_index = 0;
        in.mirrored = true;
        const std::string bytes = encode_sound_link(in);
        {
            SoundLinkMessage twin = in; // the other copy: another pitch, a step further
            twin.pitch = in.pitch + 3;
            twin.origin[0] += 5.0f;
            SoundLinkMessage other = in;
            other.file = "player/other.wav";
            CHECK(sound_twin_key(twin) == sound_twin_key(in) && sound_dedupe_key(twin) != sound_dedupe_key(in) &&
                  sound_twin_key(other) != sound_twin_key(in));
            // One call by both copies, in either order: heard once. The next call is heard, whatever its event.
            SoundLinkMessage plain = in;
            plain.mirrored = false;
            SharedSoundCalls calls;
            CHECK(!calls.window_call(in, 10.0) && calls.world_call(twin, 10.01));
            CHECK(!calls.world_call(plain, 10.2));                                      // the matched entry is used up
            CHECK(calls.window_call(plain, 10.3) && !calls.window_call(plain, 10.4));
            calls.clear();
            CHECK(!calls.world_call(in, 20.0) && calls.window_call(twin, 20.1));       // the world first
            CHECK(!calls.world_call(plain, 20.2));
            calls.clear();
            CHECK(!calls.window_call(twin, 30.0) && !calls.world_call(plain, 30.1));   // not mirrored: all values count
            calls.clear();
            CHECK(!calls.window_call(in, 40.0) && !calls.world_call(in, 41.5));        // too late: another call
            calls.clear();
            CHECK(!calls.world_call(other, 50.0) && !calls.world_call(in, 60.0));      // a level that takes long to load
            calls.renew_world_calls(55.0, 75.0);
            CHECK(calls.window_call(in, 75.1) && !calls.window_call(other, 75.2));
        }
        {
            WindowCameraCalls calls;
            calls.note(1, 10.0);
            CHECK(!calls.take(2, 10.1) && calls.take(1, 10.1) && !calls.take(1, 10.2)); // another mod's is not touched
            for (int i = 0; i < 200; ++i) calls.note(3, 20.0 + i * 0.01);               // every frame
            calls.note(1, 21.9);
            CHECK(calls.take(1, 22.0) && calls.take(3, 22.0) && !calls.take(3, 22.0));
            calls.note(1, 30.0);
            CHECK(!calls.take(1, 31.5));
        }
        SoundLinkMessage out;
        CHECK(decode_sound_link(bytes.data(), bytes.size(), out));
        CHECK(out.op == sound_op_at && out.owner == "python" && out.file == "player/pl_wade2.wav" && out.mirrored);
        CHECK(out.volume == 0.8f && out.pitch == 105 && out.attenuation == 0.75f && out.origin[2] == 3.0f);
        in.op = sound_op_ui;
        const std::string ui = encode_sound_link(in);
        SoundLinkMessage u;
        CHECK(decode_sound_link(ui.data(), ui.size(), u) && u.op == sound_op_ui);

        OneShotDedupe dedupe;
        const std::uint64_t k = sound_dedupe_key(out);
        CHECK(!dedupe.drop(k, 10.0, false)); // window own call plays
        CHECK(dedupe.drop(k, 10.2, true));   // world copy 0.2 s later dropped
        CHECK(!dedupe.drop(k, 12.2, false)); // 2.0 s later: plays again
        CHECK(!dedupe.drop(k, 14.5, true));  // 2.3 s later: plays again
    }

    // combined_time_scale and time_scale_is_active (including R4 speedups > 1.0).
    {
        CHECK(combined_time_scale(1.0f, 1.0f) == 1.0f);
        CHECK(combined_time_scale(0.5f, 1.0f) == 0.5f);
        CHECK(combined_time_scale(1.0f, 0.3f) == 0.3f);
        CHECK(combined_time_scale(0.5f, 0.2f) == 0.2f);
        CHECK(combined_time_scale(2.0f, 1.0f) == 2.0f);
        CHECK(combined_time_scale(1.0f, 2.0f) == 2.0f);
        CHECK(combined_time_scale(2.0f, 0.5f) == 0.5f);
        CHECK(combined_time_scale(2.0f, 3.0f) == 2.0f);
        CHECK(!time_scale_is_active(false, 1.0f));
        CHECK(time_scale_is_active(true, 1.0f));
        CHECK(time_scale_is_active(false, 0.3f));
        CHECK(time_scale_is_active(false, 2.0f));
    }

    // R3: world process allows set_player_fov via sound_thread when init_camera never ran.
    {
        CHECK(!camera_thread_allows_fov(split_none, 0, 100, 100));
        CHECK(camera_thread_allows_fov(split_none, 100, 100, 100));
        CHECK(!camera_thread_allows_fov(split_none, 100, 100, 200));
        CHECK(camera_thread_allows_fov(split_world, 0, 100, 100));
        CHECK(!camera_thread_allows_fov(split_world, 0, 100, 200));
        CHECK(!camera_thread_allows_fov(split_world, 0, 0, 100));
        CHECK(!camera_thread_allows_fov(split_screen, 0, 100, 100));
    }

    // The window, before it has the world's new level: the world's sounds wait, also while the window starts to
    // show the level (the world's snapshot), and go with the world's level or the link.
    {
        init_sound(nullptr);
        set_level_state_for_tests(false, false);
        split_set_role_for_tests(split_screen, true);
        const auto from_world = [](std::uint8_t op) {
            SoundLinkMessage m;
            m.op = op;
            m.owner = "python";
            m.file = op == sound_op_level_end ? "" : "a.wav";
            m.mirrored = true;
            split_bridge_dispatch("blse.link.sound", encode_sound_link(m));
        };
        from_world(sound_op_play);
        from_world(sound_op_play);
        CHECK(waiting_sounds_for_tests() == 2);
        split_bridge_run_drop_for_tests();
        waiting_sounds_tick();
        sound_level_shutdown(); // the window's old level
        CHECK(waiting_sounds_for_tests() == 2);
        from_world(sound_op_stop);
        CHECK(waiting_sounds_for_tests() == 0);
        from_world(sound_op_play);
        from_world(sound_op_level_end);
        CHECK(waiting_sounds_for_tests() == 0);
        // The window still shows the level the world has left: its next level's sounds wait, until the window's starts.
        set_level_state_for_tests(true, false);
        from_world(sound_op_play);
        waiting_sounds_tick();
        CHECK(waiting_sounds_for_tests() == 1);
        sound_level_started();
        waiting_sounds_tick();
        CHECK(waiting_sounds_for_tests() == 0);
        from_world(sound_op_play); // in the level: not kept
        CHECK(waiting_sounds_for_tests() == 0);
        set_level_state_for_tests(false, false);
        from_world(sound_op_play);
        CHECK(waiting_sounds_for_tests() == 1);
        split_bridge_link_changed(false);
        CHECK(waiting_sounds_for_tests() == 0);
        split_set_role_for_tests(split_none, false);
    }

    // HudHides effective state with remote flag, and R10 window level-end clears remote_hidden.
    {
        HudHides h;
        CHECK(!game_hud_effective_hidden(h, false));
        CHECK(game_hud_effective_hidden(h, true));
        h.set(1, true);
        CHECK(game_hud_effective_hidden(h, false));
        CHECK(game_hud_effective_hidden(h, true));
        h.set(1, false);
        CHECK(!game_hud_effective_hidden(h, false));

        MessageBus hud_bus;
        init_game_hud(hud_bus, GetCurrentThreadId(), nullptr);
        split_set_role_for_tests(split_screen, true);
        {
            LinkWriter w;
            w.u8(1u);
            split_bridge_dispatch("blse.link.hudhide", w.data());
        }
        CHECK(game_hud_hidden());
        hud_bus.publish(BLSE_MSG_LEVEL_SHUTDOWN, "", 0);
        CHECK(!game_hud_hidden());
        split_set_role_for_tests(split_none, false);
    }

    // Role 0 sends nothing; role 1 sends camera, sound and hudhide.
    {
        static std::vector<std::pair<std::string, std::string>> sent;
        sent.clear();
        split_bridge_set_test_sender([](const char* name, const std::string& payload) {
            sent.push_back({name, payload});
        });
        MessageBus bus;
        init_game_hud(bus, GetCurrentThreadId(), nullptr);
        init_camera(nullptr);
        init_sound(nullptr);
        set_level_state_for_tests(true, false);

        // Role 0: no messages sent.
        split_set_role_for_tests(split_none, false);
        const float pos[3] = {1.0f, 2.0f, 3.0f};
        (void)set_camera_view(python_owner, pos, nullptr, false);
        (void)play_sound("player/pl_wade2.wav", 1.0f, 100, python_owner);
        CHECK(set_game_hud_hidden(python_owner, true));
        CHECK(set_game_hud_hidden(python_owner, false));
        CHECK(sent.empty());

        // Role 1 linked: camera view/clear, sound, hudhide.
        split_set_role_for_tests(split_world, true);
        CHECK(set_camera_view(python_owner, pos, nullptr, true));
        CHECK(sent.size() == 1 && sent[0].first == "camera");
        CHECK(camera_view_overridden());
        clear_camera_view_of(python_owner);
        CHECK(sent.size() == 2 && sent[1].first == "camera");
        CHECK(!camera_view_overridden());
        CHECK(play_sound("player/pl_wade2.wav", 1.0f, 100, python_owner));
        CHECK(sent.size() == 3 && sent[2].first == "sound");
        {
            // From an event both processes have (a level start, a key): sent and marked, as a script that runs
            // only in the world has no copy in the window that makes the call.
            MirroredScope mirrored;
            const auto marked_sound = [&] {
                SoundLinkMessage m;
                const std::string& b = sent.back().second;
                return sent.back().first == "sound" && decode_sound_link(b.data(), b.size(), m) && m.mirrored;
            };
            const auto marked_camera = [&] {
                CameraLinkMessage m;
                const std::string& b = sent.back().second;
                return sent.back().first == "camera" && decode_camera_link(b.data(), b.size(), m) && m.mirrored;
            };
            CHECK(play_sound("player/pl_wade2.wav", 1.0f, 100, python_owner) && sent.size() == 4 && marked_sound());
            CHECK(play_ui_sound("player/pl_wade2.wav", 1.0f, 100, python_owner) && sent.size() == 5 && marked_sound());
            CHECK(set_camera_view(python_owner, pos, nullptr, true) && sent.size() == 6 && marked_camera());
            clear_camera_view();
            CHECK(sent.size() == 7 && marked_camera());
            sent.resize(3);
        }
        set_level_state_for_tests(false, false);
        CHECK(!play_sound("player/pl_wade2.wav", 1.0f, 100, python_owner) && sent.size() == 3); // no level: not heard, 0
        set_level_state_for_tests(true, false);
        CHECK(set_game_hud_hidden(python_owner, true));
        CHECK(sent.size() == 4 && sent[3].first == "hudhide");
        CHECK(set_game_hud_hidden(python_owner, false));
        CHECK(sent.size() == 5 && sent[4].first == "hudhide");

        set_level_state_for_tests(false, false);
        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
    }
}

static void test_split_events_and_commands() {
    SECTION("split window events, key mirror and console command bridge (0.7.2 P6)");
    // Interest computation: external subscribers only, internal ignored, mouse_move excluded.
    {
        MessageBus bus;
        const std::uint64_t r0 = bus.revision();
        auto noop = [](const char*, const void*, std::size_t, void*) {};
        bus.subscribe(internal_owner, BLSE_MSG_KEY_DOWN, noop, nullptr);
        bus.subscribe(10, BLSE_MSG_MOUSE_MOVE, noop, nullptr);
        CHECK(bus.revision() > r0);
        CHECK(split_compute_interest(bus).empty());
        const Subscription s1 = bus.subscribe(10, BLSE_MSG_KEY_DOWN, noop, nullptr);
        const Subscription s2 = bus.subscribe(10, BLSE_MSG_MENU_OPENED, noop, nullptr);
        const auto list = split_compute_interest(bus);
        CHECK(list.size() == 2 && list[0] == BLSE_MSG_KEY_DOWN && list[1] == BLSE_MSG_MENU_OPENED);
        bus.unsubscribe(10, s1);
        bus.unsubscribe(10, s2);
        CHECK(split_compute_interest(bus).empty());
    }

    // Publish tap: called after local subscribers, only for wanted topics (plus key_down/up with publish=0), never in role 0.
    {
        static std::vector<std::string> order;
        static std::vector<std::pair<std::string, std::string>> sent;
        order.clear();
        sent.clear();
        split_bridge_set_test_sender([](const char* name, const std::string& payload) {
            order.push_back(std::string("tap:") + name);
            sent.push_back({name, payload});
        });

        MessageBus bus;
        bus.subscribe(10, BLSE_MSG_MENU_OPENED, [](const char*, const void*, std::size_t, void*) {
            order.push_back("local");
        }, nullptr);
        bus.set_publish_tap([](const char* topic, const void* payload, std::size_t size) {
            split_bridge_tap_for_tests(topic, payload, size);
        });

        // Role 0: tap does nothing.
        split_set_role_for_tests(split_none, false);
        split_bridge_set_wanted_for_tests({BLSE_MSG_MENU_OPENED});
        bus.publish(BLSE_MSG_MENU_OPENED, "inv", 3);
        CHECK(sent.empty() && order.size() == 1 && order[0] == "local");

        // Role 2 linked: local runs first, then tap forwards menu_opened with publish=1.
        order.clear();
        split_set_role_for_tests(split_screen, true);
        bus.publish(BLSE_MSG_MENU_OPENED, "inv", 3);
        CHECK(order.size() == 2 && order[0] == "local" && order[1] == "tap:event");
        CHECK(sent.size() == 1);
        {
            LinkReader r(sent[0].second.data(), sent[0].second.size());
            CHECK(r.str() == BLSE_MSG_MENU_OPENED && r.str() == "inv" && r.u8() == 1 && r.at_end());
        }
        // key_down while interest is non-empty (menu_opened only): forwarded with publish=0 for key mirror.
        const std::string kp = key_payload(key_from_name("F6"), "game");
        bus.publish(BLSE_MSG_KEY_DOWN, kp.data(), kp.size());
        CHECK(sent.size() == 2);
        {
            LinkReader r(sent[1].second.data(), sent[1].second.size());
            CHECK(r.str() == BLSE_MSG_KEY_DOWN && r.str() == kp && r.u8() == 0 && r.at_end());
        }
        // Unwanted non-key topic (mouse_move): not forwarded.
        bus.publish(BLSE_MSG_MOUSE_MOVE, "0,0", 3);
        CHECK(sent.size() == 2);

        // World event handler: updates mirrored key state and publishes inside MirroredScope when publish=1.
        MessageBus world_bus;
        static int world_got = 0;
        static bool world_mirrored = false;
        world_got = 0;
        world_mirrored = false;
        world_bus.subscribe(10, BLSE_MSG_KEY_DOWN, [](const char*, const void*, std::size_t, void*) {
            ++world_got;
            world_mirrored = split_mirrored();
        }, nullptr);
        split_set_role_for_tests(split_world, true);
        split_bridge_init(world_bus, nullptr);
        const int f6 = key_from_name("F6");
        CHECK(key_state(f6) == 0);
        // publish=0 updates key_state without publishing on world_bus.
        {
            LinkWriter w;
            w.str(BLSE_MSG_KEY_DOWN); w.str(kp); w.u8(0);
            split_bridge_dispatch("blse.link.event", w.data());
        }
        CHECK(key_state(f6) == 1 && world_got == 0);
        // publish=1 publishes on world_bus inside MirroredScope.
        {
            LinkWriter w;
            w.str(BLSE_MSG_KEY_DOWN); w.str(kp); w.u8(1);
            split_bridge_dispatch("blse.link.event", w.data());
        }
        CHECK(key_state(f6) == 1 && world_got == 1 && world_mirrored);
        // key_up clears key_state.
        {
            LinkWriter w;
            w.str(BLSE_MSG_KEY_UP); w.str(kp); w.u8(0);
            split_bridge_dispatch("blse.link.event", w.data());
        }
        CHECK(key_state(f6) == 0);

        split_bridge_clear_bus_for_tests();
        split_bridge_set_wanted_for_tests({});
        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
    }

    // ConsoleRegistry::run: argument tokenization, print capture, MirroredScope active, line prefixing.
    {
        struct FakeConsole : ConsoleEngine {
            std::string printed;
            bool contains(const EngineCommand*) override { return true; }
            bool name_taken(const char*) override { return false; }
            bool add(EngineCommand*) override { return true; }
            void arguments(std::vector<const char*>&, const char*&) override {}
            void print(const char* text) override { if (text) printed += text; }
        } fake;
        ConsoleRegistry reg(GetCurrentThreadId(), [](const char*) {});
        reg.attach(&fake);
        struct Got { int argc = 0; std::string a1, a2, raw; bool mirrored = false; ConsoleRegistry* reg = nullptr; } got;
        got.reg = &reg;
        CHECK(reg.add(10, "sb_test_cmd", "help", [](void* user, const CommandArgs& a) {
            auto* g = static_cast<Got*>(user);
            g->argc = a.argc;
            if (a.argc > 1) g->a1 = a.argv[1];
            if (a.argc > 2) g->a2 = a.argv[2];
            g->raw = a.args ? a.args : "";
            g->mirrored = split_mirrored();
            g->reg->print("line one\nline two\n");
        }, &got) == AddCommand::ok);
        std::string captured;
        CHECK(reg.run("sb_test_cmd", "alpha \"two words\"", &captured));
        CHECK(got.argc == 3 && got.a1 == "alpha" && got.a2 == "two words" && got.raw == "alpha \"two words\"");
        CHECK(got.mirrored);
        CHECK(captured == "line one\nline two\n");
        CHECK(split_prefix_world_lines(captured) == "[world] line one\n[world] line two\n");
        CHECK(!reg.run("no_such_cmd", "", &captured));
    }

    // R7: key_state in world requests on-demand key mirroring even with zero window-event subscriptions.
    {
        static std::vector<std::pair<std::string, std::string>> sent;
        sent.clear();
        split_bridge_reset_key_mirror_for_tests();
        split_bridge_set_wanted_for_tests({});
        split_bridge_set_test_sender([](const char* name, const std::string& payload) {
            sent.push_back({name, payload});
        });

        // Window with empty wanted list and no key_watch: key_down sends nothing (zero traffic).
        split_set_role_for_tests(split_screen, true);
        const std::string kp = key_payload(key_from_name("SHIFT"), "game");
        split_bridge_tap_for_tests(BLSE_MSG_KEY_DOWN, kp.data(), kp.size());
        CHECK(sent.empty());

        // World calls key_state -> sends key_watch once.
        split_set_role_for_tests(split_world, true);
        const int shift = key_from_name("SHIFT");
        CHECK(key_state(shift) == 0);
        CHECK(sent.size() == 1 && sent[0].first == "key_watch");
        CHECK(key_state(shift) == 0);
        CHECK(sent.size() == 1); // sent only once per connection

        // Window receives key_watch -> now forwards key_down/key_up with publish=0 even with empty wanted.
        const std::string watch_msg = sent[0].second;
        sent.clear();
        split_set_role_for_tests(split_screen, true);
        split_bridge_dispatch("blse.link.key_watch", watch_msg);
        split_bridge_tap_for_tests(BLSE_MSG_KEY_DOWN, kp.data(), kp.size());
        CHECK(sent.size() == 1 && sent[0].first == "event");
        {
            LinkReader r(sent[0].second.data(), sent[0].second.size());
            CHECK(r.str() == BLSE_MSG_KEY_DOWN && r.str() == kp && r.u8() == 0 && r.at_end());
        }
        // Link down in window clears key_watch.
        split_bridge_clear_bus_for_tests();
        split_bridge_link_changed(false);
        sent.clear();
        split_bridge_tap_for_tests(BLSE_MSG_KEY_DOWN, kp.data(), kp.size());
        CHECK(sent.empty());

        split_bridge_reset_key_mirror_for_tests();
        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
    }

    // R9: large world console output is chunked on newline boundaries below LinkWriter's 64 KB string limit.
    {
        CHECK(split_chunk_world_output("").empty());
        const auto one = split_chunk_world_output("short\n", 100);
        CHECK(one.size() == 1 && one[0] == "short\n");
        const auto lines = split_chunk_world_output("aaaa\nbbbb\ncccc\n", 10);
        CHECK(lines.size() == 2 && lines[0] == "aaaa\nbbbb\n" && lines[1] == "cccc\n");
        const std::string big(130000, 'x');
        const auto big_chunks = split_chunk_world_output(big);
        CHECK(big_chunks.size() == 3);
        std::size_t total = 0;
        for (const auto& c : big_chunks) {
            LinkWriter w;
            w.str(c);
            CHECK(w.ok() && c.size() <= 60000);
            total += c.size();
        }
        CHECK(total == big.size());
    }
}

static void test_split_chargen() {
    SECTION("split character creation bridge (0.7.2 P7)");
    // Codec for all ops 0..9.
    {
        for (std::uint8_t op = chargen_op_started; op <= chargen_op_finished; ++op) {
            ChargenLinkMessage in{op, "alpha", "beta"};
            const std::string bytes = encode_chargen_link(in);
            ChargenLinkMessage out;
            CHECK(decode_chargen_link(bytes.data(), bytes.size(), out));
            CHECK(out.op == op && out.a == "alpha" && out.b == "beta");
        }
        ChargenLinkMessage bad;
        CHECK(!decode_chargen_link("\x01\x0A\x00\x00", 4, bad)); // op 10 invalid
    }

    // State-machine test: window start -> world active; world finished -> window session ends, no cancelled at shutdown.
    {
        static std::vector<std::pair<std::string, std::string>> sent;
        static std::vector<std::string> events;
        static bool saw_mirrored = false;
        sent.clear();
        events.clear();
        saw_mirrored = false;
        split_bridge_set_test_sender([](const char* name, const std::string& payload) {
            sent.push_back({name, payload});
        });

        MessageBus bus;
        auto record = [](const char* topic, const void* data, std::size_t size, void*) {
            events.push_back(std::string(topic) + ":" + std::string(static_cast<const char*>(data), size));
            if (split_mirrored()) saw_mirrored = true;
        };
        bus.subscribe(10, BLSE_MSG_CHARGEN_STARTED, record, nullptr);
        bus.subscribe(10, BLSE_MSG_CHARGEN_STEP, record, nullptr);
        bus.subscribe(10, BLSE_MSG_CHARGEN_FINISHED, record, nullptr);
        bus.subscribe(10, BLSE_MSG_CHARGEN_CANCELLED, record, nullptr);

        // Role 0 unchanged: start sends nothing.
        split_set_role_for_tests(split_none, false);
        chargen_test_bind(bus, GetCurrentThreadId());
        chargen_test_start(1);
        CHECK(chargen_active() && sent.empty());
        chargen_level_shutdown();
        CHECK(!chargen_active() && sent.empty());

        // Window (role 2 linked): start sends op 0 (started).
        events.clear();
        sent.clear();
        split_set_role_for_tests(split_screen, true);
        chargen_test_bind(bus, GetCurrentThreadId());
        chargen_test_start(1);
        CHECK(chargen_active() && sent.size() == 1 && sent[0].first == "chargen");
        const std::string started_msg = sent[0].second;

        // World (role 1 linked): receives op 0 -> session becomes active and publishes started in MirroredScope.
        events.clear();
        saw_mirrored = false;
        split_set_role_for_tests(split_world, true);
        chargen_test_bind(bus, GetCurrentThreadId());
        CHECK(!chargen_active());
        split_bridge_dispatch("blse.link.chargen", started_msg);
        CHECK(chargen_active() && events.size() == 1 && events[0] == "blse.chargen_started:1" && saw_mirrored);
        // Step updates world session and publishes.
        split_bridge_dispatch("blse.link.chargen", encode_chargen_link({chargen_op_step, "Trait_Male_vs_Female", ""}));
        CHECK(events.size() == 2 && events[1] == "blse.chargen_step:Trait_Male_vs_Female");

        // Window receives world's finished (op 9) -> ends window session so level_shutdown emits NO cancelled.
        events.clear();
        split_set_role_for_tests(split_screen, true);
        chargen_test_bind(bus, GetCurrentThreadId());
        chargen_test_start(1);
        CHECK(chargen_active());
        events.clear();
        split_bridge_dispatch("blse.link.chargen", encode_chargen_link({chargen_op_finished, "done", ""}));
        CHECK(!chargen_active());
        CHECK(events.size() == 1 && events[0] == "blse.chargen_finished:done");
        chargen_level_shutdown();
        CHECK(events.size() == 1); // no chargen_cancelled emitted

        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
    }
}

static void test_split_items() {
    SECTION("split item changes and new item classes bridge (0.7.2 P8)");
    // ItemLinkMessage codec (set and reset).
    {
        ItemLinkMessage in{item_op_set, "python", "item_g_bloodpack", "price", "42"};
        const std::string bytes = encode_item_link(in);
        ItemLinkMessage out;
        CHECK(decode_item_link(bytes.data(), bytes.size(), out));
        CHECK(out.op == item_op_set && out.owner == "python" && out.classname == "item_g_bloodpack");
        CHECK(out.field == "price" && out.value == "42");

        ItemLinkMessage rst{item_op_reset, "mod.shop", "item_g_bloodpack", "", ""};
        const std::string rb = encode_item_link(rst);
        CHECK(decode_item_link(rb.data(), rb.size(), out) && out.op == item_op_reset && out.owner == "mod.shop");
        CHECK(!decode_item_link("\x01\x05", 2, out));
    }

    // RemoteItemClasses index map (set, update, remove via empty name, clear).
    {
        RemoteItemClasses map;
        map.set(17, "item_w_sbtest");
        CHECK(map.size() == 1);
        const char* p = map.get(17);
        CHECK(p != nullptr && std::strcmp(p, "item_w_sbtest") == 0);
        map.set(17, "item_w_other");
        CHECK(map.size() == 1 && std::strcmp(map.get(17), "item_w_other") == 0);
        map.set(17, ""); // empty name removes
        CHECK(map.size() == 0 && map.get(17) == nullptr);
        map.set(19, "item_w_sbtest");
        map.clear();
        CHECK(map.size() == 0 && map.get(19) == nullptr);
        CHECK(std::strcmp(p, "item_w_sbtest") == 0); // interned pointer stays valid after clear
    }

    // Pure classname decision helper: role 0 uses server path only; role 2 linked checks remote map first.
    {
        const char* remote = "item_w_sbtest";
        const char* local = "item_w_baseball_bat";
        CHECK(resolve_client_item_classname(split_none, false, remote, local) == local);
        CHECK(resolve_client_item_classname(split_none, true, remote, local) == local);
        CHECK(resolve_client_item_classname(split_screen, true, remote, local) == remote);
        CHECK(resolve_client_item_classname(split_screen, true, nullptr, local) == local);
        CHECK(resolve_client_item_classname(split_screen, false, remote, local) == local);
    }

    // World sends item set/reset over bridge; role 0 sends nothing.
    {
        static std::vector<std::pair<std::string, std::string>> sent;
        sent.clear();
        split_bridge_set_test_sender([](const char* name, const std::string& payload) {
            sent.push_back({name, payload});
        });
        items_engine_restart(); // binding = unknown so set_item remembers without a real tree
        split_set_role_for_tests(split_none, false);
        CHECK(set_item(77, "item_g_bloodpack", "price", "5") == 0);
        CHECK(reset_item(77, "item_g_bloodpack"));
        CHECK(sent.empty());

        split_set_role_for_tests(split_world, true);
        CHECK(set_item(77, "item_g_bloodpack", "price", "1") == 0);
        CHECK(sent.size() == 1 && sent[0].first == "item");
        ItemLinkMessage decoded;
        CHECK(decode_item_link(sent[0].second.data(), sent[0].second.size(), decoded));
        CHECK(decoded.op == item_op_set && decoded.classname == "item_g_bloodpack" && decoded.field == "price" && decoded.value == "1");
        CHECK(reset_item(77, "item_g_bloodpack"));
        CHECK(sent.size() == 2 && sent[1].first == "item");
        CHECK(decode_item_link(sent[1].second.data(), sent[1].second.size(), decoded) && decoded.op == item_op_reset);

        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
    }

    // R1: snapshot_begin drop hooks on the main thread must not wipe reader-thread iclass entries;
    // index 0 clears in pipe order, and link-down still clears.
    {
        item_classes_ensure_split_for_tests();
        split_set_role_for_tests(split_screen, true);
        auto push_iclass = [](std::uint16_t idx, const char* name) {
            LinkWriter w;
            w.u16(idx);
            w.str(name);
            item_classes_reader_for_tests(w.data().data(), w.data().size());
        };
        // Stale entry from an earlier level, then snapshot reset (index 0) + live item (index 42).
        push_iclass(12, "item_w_stale");
        CHECK(item_classes_remote_get_for_tests(12) && std::strcmp(item_classes_remote_get_for_tests(12), "item_w_stale") == 0);
        push_iclass(0, "");
        CHECK(item_classes_remote_get_for_tests(12) == nullptr);
        push_iclass(42, "item_w_sbtest");
        CHECK(item_classes_remote_get_for_tests(42) && std::strcmp(item_classes_remote_get_for_tests(42), "item_w_sbtest") == 0);
        // Overlong name or out-of-range index ignored.
        push_iclass(43, std::string(130, 'a').c_str());
        CHECK(item_classes_remote_get_for_tests(43) == nullptr);
        push_iclass(static_cast<std::uint16_t>(max_entities), "item_w_oob");
        CHECK(item_classes_remote_get_for_tests(max_entities) == nullptr);
        // Main-thread snapshot_begin runs drop hooks AFTER reader thread already processed iclass: entry must survive.
        split_bridge_run_drop_for_tests();
        CHECK(item_classes_remote_get_for_tests(42) && std::strcmp(item_classes_remote_get_for_tests(42), "item_w_sbtest") == 0);
        // Link loss clears it.
        split_bridge_clear_bus_for_tests();
        split_bridge_link_changed(false);
        CHECK(item_classes_remote_get_for_tests(42) == nullptr);
        split_set_role_for_tests(split_none, false);
    }
}

static void test_terminal() {
    SECTION("in-game computer terminals (0.8)");
    // ABI layout of BLSE_TerminalState (32-bit x86).
    CHECK(offsetof(BLSE_TerminalState, struct_size) == 0 &&
          offsetof(BLSE_TerminalState, open) == 4 &&
          offsetof(BLSE_TerminalState, input) == 48 &&
          offsetof(BLSE_TerminalState, mode) == 112 &&
          offsetof(BLSE_TerminalState, subdir) == 144 &&
          offsetof(BLSE_TerminalState, entity_handle) == 176 &&
          offsetof(BLSE_TerminalState, entity_name) == 180 &&
          sizeof(BLSE_TerminalState) == 308);

    // Cell encoding / decoding matches C_BaseTerminal::PutChar and CTextConsoleRegenerator.
    CHECK(terminal_decode_cell(0x0000) == ' ');
    CHECK(terminal_decode_cell(0x2020) == ' ');
    CHECK(terminal_decode_cell(0xA0A0) == ' ');
    CHECK(terminal_encode_cell('A', 0x80) == 0x00C1);
    CHECK(terminal_decode_cell(0x00C1) == 'A');
    CHECK(terminal_encode_cell('A', 0x00) == 0x0041);
    CHECK(terminal_decode_cell(0x0041) == 'A');
    CHECK(terminal_encode_cell(0xE9, 0x80) == 0xE980); // extended ANSI char
    CHECK(terminal_decode_cell(0xE980) == 0xE9);
    CHECK(terminal_encode_cell(0xE9, 0x00) == 0xE900);
    CHECK(terminal_decode_cell(0xE900) == 0xE9);

    // Input length limits and sanitization.
    CHECK(terminal_max_input_for(36, 0, 12, 0) == 23);
    CHECK(terminal_max_input_for(36, 0, 12, 16) == 16);
    CHECK(terminal_max_input_for(36, 2, 34, 0) == 0);
    {
        std::string ansi;
        int caret = -99;
        CHECK(terminal_sanitize_input("h. poe\t\r\n", 16, false, -1, ansi, caret) && ansi == "h. poe" && caret == 6);
        CHECK(terminal_sanitize_input("toolongstring", 5, false, 99, ansi, caret) && ansi == "toolo" && caret == 5);
        CHECK(terminal_sanitize_input("12ab34!", 8, true, 2, ansi, caret) && ansi == "1234" && caret == 2);
        CHECK(terminal_sanitize_input("", 16, false, 4, ansi, caret) && ansi.empty() && caret == 0);
    }

    // Command wire formatting sanitizes separators.
    {
        std::vector<TerminalCommand> cmds = {
            {"home", "builtin", ""},
            {"h. poe", "function", "desc\x1fwith\x1esep"},
        };
        const std::string wire = terminal_format_commands(cmds);
        CHECK(wire == "home\x1f" "builtin\x1f\x1e" "h. poe\x1f" "function\x1f" "desc with sep");
    }

    // Fake C_BaseTerminal buffer read/write, screen decoding, virtual screen events, and TAB blocking.
    {
        std::vector<unsigned char> term(4096, 0);
        auto set_i32 = [&](std::size_t off, int v) { std::memcpy(term.data() + off, &v, 4); };
        auto get_i32 = [&](std::size_t off) { int v = 0; std::memcpy(&v, term.data() + off, 4); return v; };

        set_i32(1964, 36); // m_nScreenColumns
        set_i32(1968, 24); // m_nScreenRows
        for (int i = 0; i < 24 * 36; ++i) {
            const std::uint16_t sp = 0xA0A0;
            std::memcpy(term.data() + 1972 + i * 2, &sp, 2);
        }
        // Write row 0: "HOME MENU" and row 23 prompt: "> "
        const char* title = "HOME MENU";
        for (int i = 0; title[i]; ++i) {
            const std::uint16_t c = terminal_encode_cell(static_cast<unsigned char>(title[i]), 0x80);
            std::memcpy(term.data() + 1972 + i * 2, &c, 2);
        }
        // Saved prompt row (row 23): "> " followed by spaces
        for (int i = 0; i < 36; ++i) {
            const std::uint16_t sp = 0xA0A0;
            std::memcpy(term.data() + 3728 + i * 2, &sp, 2);
        }
        const std::uint16_t gt = terminal_encode_cell('>', 0x80);
        std::memcpy(term.data() + 3728, &gt, 2);
        std::memcpy(term.data() + 1972 + 23 * 72, term.data() + 3728, 72);

        term[3700] = 0x80; // m_TextAttr
        set_i32(3704, 3);  // m_nCursorCol (prompt 2 + "h" 1)
        set_i32(3708, 23); // m_nCursorRow
        set_i32(3716, 0);  // m_nRightMargin
        term[3720] = 1;    // m_bAwaitingInput
        set_i32(3724, 2);  // m_nPromptStartCol
        term[3800] = 'h';
        term[3801] = '\0';
        const std::uint16_t ch_h = terminal_encode_cell('h', 0x80);
        std::memcpy(term.data() + 1972 + 23 * 72 + 2 * 2, &ch_h, 2);
        term[3844] = 1;    // m_bInUse
        term[3853] = 1;    // m_bAllowDirKeys
        set_i32(3856, 8);  // m_HackFlags (sound only)
        set_i32(3860, 16); // m_nMaxInput

        terminal_test_reset();
        reset_menu_state();
        set_menu_test_panels(nullptr, nullptr, GetCurrentThreadId());
        terminal_test_bind_client(term.data());

        // State read + virtual screen open.
        BLSE_TerminalState st = {};
        st.struct_size = sizeof(st);
        CHECK(read_terminal_state(st) && st.open == 1 && st.awaiting_input == 1);
        CHECK(std::strcmp(st.input, "h") == 0 && st.caret == 1 && st.max_input == 16);
        CHECK(st.columns == 36 && st.rows == 24 && st.cursor_col == 3 && st.cursor_row == 23 && st.prompt_col == 2);
        CHECK(st.allow_dir_keys == 1 && st.hack_flags == 8);
        CHECK(screen_open() && open_screen_panel("terminal") == 0);
        {
            const auto names = open_screen_names();
            bool has_term = false;
            for (const auto& n : names) if (n == "terminal") has_term = true;
            CHECK(has_term);
        }

        // Screen decoding.
        std::vector<std::string> lines;
        CHECK(read_terminal_screen(lines) && lines.size() == 24 && lines[0] == "HOME MENU" && lines[23] == "> h");

        // Replace input: "h" -> "home", then "h. poe" with caret=2, then shorter "hi" (clears trailing chars).
        term[1960] = 0;
        CHECK(set_terminal_input("home"));
        CHECK(term[1960] == 1 && std::strcmp(reinterpret_cast<const char*>(term.data() + 3800), "home") == 0);
        CHECK(get_i32(3704) == 6); // prompt_col(2) + 4
        CHECK(read_terminal_screen(lines) && lines[23] == "> home");

        CHECK(set_terminal_input("h. poe", 2));
        CHECK(std::strcmp(reinterpret_cast<const char*>(term.data() + 3800), "h. poe") == 0 && get_i32(3704) == 4);
        CHECK(read_terminal_screen(lines) && lines[23] == "> h. poe");

        CHECK(set_terminal_input("hi"));
        CHECK(read_terminal_screen(lines) && lines[23] == "> hi");

        // Digits-only mode (keypad, m_HackFlags & 2).
        set_i32(3856, 2);
        CHECK(set_terminal_input("ab42cd"));
        CHECK(std::strcmp(reinterpret_cast<const char*>(term.data() + 3800), "42") == 0);

        // Refuse writes on continue (bit 0), single-key (bit 2), or not awaiting input.
        set_i32(3856, 1);
        CHECK(!set_terminal_input("nope"));
        set_i32(3856, 4);
        CHECK(!set_terminal_input("nope"));
        set_i32(3856, 8);
        term[3720] = 0;
        CHECK(!set_terminal_input("nope"));
        term[3720] = 1;

        // Key blocking in terminal: TAB blocked by terminal_key_blocks, gameplay key_blocks('r') does NOT block in terminal.
        static std::vector<std::pair<int, int>> orig_keys;
        static std::vector<std::string> bus_keys;
        orig_keys.clear();
        bus_keys.clear();
        MessageBus test_bus;
        const Subscription sk = test_bus.subscribe(10, BLSE_MSG_KEY_DOWN, [](const char*, const void* p, std::size_t n, void*) {
            bus_keys.emplace_back(static_cast<const char*>(p), n);
        }, nullptr);
        CHECK(sk != 0);
        volatile int fake_keydown[key_count] = {};
        char* fake_bindings[key_count] = {};
        input_test_bind(fake_keydown, fake_bindings, [](int k, int d) { orig_keys.emplace_back(k, d); }, GetCurrentThreadId(), &test_bus);
        terminal_key_blocks().set(20, 9, true);   // TAB blocked in terminal
        key_blocks().set(21, 'r', true);          // 'r' blocked in gameplay only

        // TAB while terminal open: blocked from original, still published with context "menu".
        input_test_key_event(9, 1);
        input_test_key_event(9, 0);
        CHECK(orig_keys.empty());
        CHECK(bus_keys.size() == 1 && bus_keys[0] == std::string("TAB\0menu", 8));

        // 'r' while terminal open: NOT blocked (gameplay block does not affect terminal typing).
        input_test_key_event('r', 1);
        input_test_key_event('r', 0);
        CHECK(orig_keys.size() == 2 && orig_keys[0].first == 'r' && orig_keys[0].second == 1);

        // Close terminal -> virtual screen closes, TAB is no longer blocked by terminal_key_blocks.
        term[3844] = 0;
        terminal_sync_open();
        CHECK(!screen_open());
        orig_keys.clear();
        input_test_key_event(9, 1);
        input_test_key_event(9, 0);
        CHECK(orig_keys.size() == 2 && orig_keys[0].first == 9);
        remove_input_owner(20);
        remove_input_owner(21);
        CHECK(!terminal_key_blocks().blocked(9) && !key_blocks().blocked('r'));

        // Mouse buttons in cursor mode come from the window messages: every press counts, also when the
        // pointer does not move, and double clicks; the game sees none of them.
        {
            int button = -1;
            bool pressed = false;
            CHECK(mouse_button_message(WM_LBUTTONDBLCLK, 0, button, pressed) && button == 0 && pressed);
            CHECK(mouse_button_message(WM_XBUTTONUP, MAKELONG(0, XBUTTON2), button, pressed) && button == 4 && !pressed);
            CHECK(!mouse_button_message(WM_MOUSEMOVE, MK_LBUTTON, button, pressed));
            const bool level_ran = level_running();
            set_client_level_running(true);
            orig_keys.clear();
            bus_keys.clear();
            for (unsigned m : {WM_LBUTTONDOWN, WM_LBUTTONUP, WM_LBUTTONDOWN, WM_LBUTTONUP, WM_LBUTTONDBLCLK, WM_LBUTTONUP})
                CHECK(input_test_window_button(m, 0, true));
            CHECK(orig_keys.empty() && bus_keys.size() == 3 && bus_keys[2] == std::string("MOUSE1\0cursor", 13));
            // The release comes this way too when the click ended cursor mode; the next press is the game's.
            CHECK(input_test_window_button(WM_LBUTTONDOWN, 0, true) && input_test_window_button(WM_LBUTTONUP, 0, false));
            CHECK(!input_test_window_button(WM_LBUTTONDOWN, 0, false) && !input_test_window_button(WM_LBUTTONUP, 0, false));
            // A press the game got, whose release it has not reported yet: the next click is a new one.
            input_test_key_event(241, 1);
            bus_keys.clear();
            CHECK(input_test_window_button(WM_LBUTTONDOWN, 0, true) && bus_keys.size() == 1 && orig_keys.back().second == 0);
            CHECK(input_test_window_button(WM_LBUTTONUP, 0, true));
            if (!level_ran) set_client_level_running(false);
        }
        // The pointer's place: kept while the game holds the mouse, used once, inside the window.
        {
            PointerPlace place;
            long px = 0, py = 0;
            CHECK(!place.unpark(100, 100, px, py)); // the pointer was never taken
            place.park(false, 0, 0);
            CHECK(!place.unpark(100, 100, px, py)); // no place known yet
            place.park(true, 30, 40);
            place.park(true, 50, 50); // already in the middle: not the player's place
            CHECK(place.unpark(100, 100, px, py) && px == 30 && py == 40 && !place.unpark(100, 100, px, py));
            place.park(false, 0, 0);
            CHECK(place.unpark(20, 25, px, py) && px == 19 && py == 24); // the window is smaller now
        }

        // Split mode: world pushes terminal_meta -> screen receives mode/subdir/entity/commands, drops on link down.
        static std::vector<std::pair<std::string, std::string>> split_msgs;
        split_msgs.clear();
        split_bridge_set_test_sender([](const char* name, const std::string& payload) { split_msgs.emplace_back(name, payload); });
        split_set_role_for_tests(split_world, true);
        terminal_test_send_meta(true, 1234u, "clinic_pc", "subdir", "personnel",
                                {{"home", "builtin", ""}, {"h. poe", "function", "Employment History"}});
        CHECK(split_msgs.size() == 1 && split_msgs[0].first == "terminal_meta");
        // World refuses window-only terminal input/screen calls.
        CHECK(!set_terminal_input("blocked_in_world"));
        CHECK(!read_terminal_screen(lines));

        // Switch to screen role and dispatch the bridged message.
        term[3844] = 1;
        split_set_role_for_tests(split_screen, true);
        split_bridge_dispatch("blse.link.terminal_meta", split_msgs[0].second);
        BLSE_TerminalState split_st = {};
        split_st.struct_size = sizeof(split_st);
        CHECK(read_terminal_state(split_st) && split_st.open == 1);
        CHECK(std::strcmp(split_st.mode, "subdir") == 0 && std::strcmp(split_st.subdir, "personnel") == 0);
        CHECK(split_st.entity_handle == 1234u && std::strcmp(split_st.entity_name, "clinic_pc") == 0);
        std::vector<TerminalCommand> cmds;
        CHECK(read_terminal_commands(cmds) && cmds.size() == 2 && cmds[0].command == "home" &&
              cmds[1].command == "h. poe" && cmds[1].kind == "function" && cmds[1].label == "Employment History");

        // Link drop clears mirrored metadata.
        split_bridge_run_drop_for_tests();
        CHECK(read_terminal_commands(cmds) && cmds.empty());

        // Cleanup.
        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
        terminal_test_reset();
        reset_menu_state();
        set_menu_test_panels(nullptr, nullptr, 0);
        input_engine_restart(true);
    }
}

static void test_custom_cursor() {
    SECTION("custom hardware cursor (.cur parser)");
    // Reject null, empty, truncated, or wrong-type (ICO=1 instead of CUR=2) buffers.
    CHECK(create_cursor_from_cur_bytes(nullptr, 0, 32) == nullptr);
    unsigned char bad_hdr[22] = {};
    bad_hdr[2] = 1; // ICO, not CUR
    bad_hdr[4] = 1;
    CHECK(create_cursor_from_cur_bytes(bad_hdr, sizeof(bad_hdr), 32) == nullptr);

    // Build a valid 32x32 32-bit BGRA .cur file with hotspot (1, 1).
    const int w = 32, h = 32;
    const std::size_t xor_bytes = static_cast<std::size_t>(w * h * 4);
    const std::size_t and_bytes = static_cast<std::size_t>(((w + 31) / 32) * 4 * h);
    const std::uint32_t dib_size = static_cast<std::uint32_t>(40 + xor_bytes + and_bytes);
    const std::uint32_t data_off = 6 + 16;
    std::vector<unsigned char> cur(data_off + dib_size, 0);
    // ICONDIR
    cur[2] = 2; cur[3] = 0; // type = CUR
    cur[4] = 1; cur[5] = 0; // count = 1
    // ICONDIRENTRY
    cur[6] = static_cast<unsigned char>(w);
    cur[7] = static_cast<unsigned char>(h);
    cur[10] = 1; cur[11] = 0; // hotspot x = 1
    cur[12] = 1; cur[13] = 0; // hotspot y = 1
    std::memcpy(&cur[14], &dib_size, 4);
    std::memcpy(&cur[18], &data_off, 4);
    // BITMAPINFOHEADER
    BITMAPINFOHEADER bih = {};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = w;
    bih.biHeight = h * 2; // XOR + AND
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    std::memcpy(&cur[data_off], &bih, sizeof(bih));
    // Opaque gold pixel at (1, 1)
    const std::size_t px_off = data_off + 40 + ((h - 1 - 1) * w + 1) * 4;
    cur[px_off + 0] = 0x5C; cur[px_off + 1] = 0xA3; cur[px_off + 2] = 0xC9; cur[px_off + 3] = 0xFF;

    HCURSOR hc = create_cursor_from_cur_bytes(cur.data(), cur.size(), 32);
    CHECK(hc != nullptr);
    if (hc) {
        ICONINFO ii = {};
        const BOOL got = GetIconInfo(hc, &ii);
        CHECK(got != FALSE && ii.fIcon == FALSE && ii.xHotspot == 1 && ii.yHotspot == 1);
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
        DestroyCursor(hc);
    }
    // Setting a custom cursor before install_input (main_thread == 0) must succeed so plugin init works.
    input_engine_restart(true);
    CHECK(set_cursor_image(1, "materials/mymod/cursor.cur"));
    CHECK(set_cursor_image(1, ""));
}

// ---- main_menu_press.cpp, with client.dll's own bytes of the two functions it reads and calls
namespace menu_press_test {
int pressed = -1, ran = -1, sounds = 0, closed = 0, opened = -1, console_open = 0, stuck = 0;
int question[3] = {};
unsigned char menu_object[0x400] = {};
bool screen_menu = true, screen_options = false, screen_console = false, menu_visible = true;
unsigned screen(const char* name) {
    if (!std::strcmp(name, "game_menu")) return screen_menu ? 1u : 0u;
    if (!std::strcmp(name, "console")) return screen_console ? 3u : 0u;
    return !std::strcmp(name, "options") && screen_options ? 2u : 0u;
}
bool __fastcall yes_no_visible(void*, void*) { return menu_visible; }
bool __fastcall load_open(void*, void*) { return stuck > 0; }
bool __fastcall no(void*, void*) { return false; }
bool __fastcall options_open(void*, void*) { return screen_options; }
bool __fastcall console(void*, void*) { return console_open != 0; }
void __fastcall close_all(void*, void*) { ++closed; if (stuck) --stuck; }
void __fastcall open_options(void*, void*) { opened = 4; }
void __fastcall open_load(void*, void*) { opened = 1; }
void __fastcall act(void* menu, void*, int id) {
    pressed = id;
    if (id == 10 || id == 0) *reinterpret_cast<int*>(static_cast<unsigned char*>(menu) + 0x2E8) = id;
}
void __fastcall run(void* menu, void*, int id) { ran = id; *reinterpret_cast<int*>(static_cast<unsigned char*>(menu) + 0x2E8) = -1; }
void __fastcall sound(void*, void*, const char*, float, int) { ++sounds; }
void reset() {
    pressed = ran = opened = -1; sounds = closed = console_open = stuck = 0;
    question[0] = question[1] = question[2] = 0;
    *reinterpret_cast<int*>(menu_object + 0x2E8) = -1;
    screen_menu = menu_visible = true; screen_options = screen_console = false;
    main_menu_press_engine_restart();
}
}
static void test_main_menu_press() {
    SECTION("main menu presses that the game would drop");
    using namespace menu_press_test;
    const unsigned char press_bytes[] = {0x56,0x8B,0xF1,0xE8,0xA8,0xE6,0xFF,0xFF,0x84,0xC0,0x75,0x1F,0x8B,0x44,0x24,0x08,0x8B,0xCE,0x50,0xE8,0,0,0,0,
        0x6A,0x01,0x68,0x00,0x00,0x80,0x3F,0x68,0,0,0,0,0x8B,0xCE,0xE8,0,0,0,0,0x5E,0xC2,0x04,0x00};
    const unsigned char blocked_bytes[] = {0x56,0x57,0x8B,0xF9,0x8B,0x07,0xFF,0x50,0x58,0x84,0xC0,0x75,0x05,0x5F,0xB0,0x01,0x5E,0xC3,
        0x8B,0x0D,0,0,0,0,0x8B,0x11,0xFF,0x52,0x60,0x84,0xC0,0x74,0x05,0x5F,0xB0,0x01,0x5E,0xC3,
        0x8B,0x0D,0,0,0,0,0x8B,0x01,0xFF,0x50,0x64,0x84,0xC0,0x74,0x05,0x5F,0xB0,0x01,0x5E,0xC3,
        0x8B,0x0D,0,0,0,0,0x8B,0x11,0xFF,0x52,0x68,0x84,0xC0,0x74,0x05,0x5F,0xB0,0x01,0x5E,0xC3,
        0xA1,0,0,0,0,0x83,0xCE,0xFF,0x3B,0xC6,0x75,0x05,0x5F,0xB0,0x01,0x5E,0xC3,
        0x39,0x35,0,0,0,0,0x75,0x05,0x5F,0xB0,0x01,0x5E,0xC3, 0x39,0x35,0,0,0,0,0x75,0x05,0x5F,0xB0,0x01,0x5E,0xC3,
        0x8B,0x0D,0,0,0,0,0x8B,0x01,0xFF,0x50,0x18,0x84,0xC0,0x74,0x05,0x5F,0xB0,0x01,0x5E,0xC3,
        0x8B,0x8F,0xE8,0x02,0x00,0x00,0x33,0xC0,0x3B,0xCE,0x5F,0x0F,0x95,0xC0,0x5E,0xC3};
    auto* code = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x3000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!code) { CHECK(false); return; }
    unsigned char* base = code - 0x65000; // the functions at their distances in client.dll
    unsigned char *press = base + 0x675E0, *blocked = base + 0x65C90, *runner = base + 0x67750;
    std::memcpy(press, press_bytes, sizeof(press_bytes));
    std::memcpy(blocked, blocked_bytes, sizeof(blocked_bytes));
    const auto put = [](unsigned char* at, const void* value) { std::memcpy(at, &value, 4); };
    const auto call_to = [](unsigned char* at, void* fn) { const std::intptr_t rel = static_cast<unsigned char*>(fn) - (at + 4); std::memcpy(at, &rel, 4); };
    static void *ui_vt[27] = {}, *engine_vt[27] = {}, *menu_vt[27] = {};
    for (int i = 0; i < 27; ++i) ui_vt[i] = engine_vt[i] = menu_vt[i] = reinterpret_cast<void*>(&no);
    ui_vt[15] = reinterpret_cast<void*>(&open_options); ui_vt[17] = reinterpret_cast<void*>(&open_load);
    ui_vt[23] = reinterpret_cast<void*>(&close_all); ui_vt[24] = reinterpret_cast<void*>(&load_open);
    ui_vt[26] = reinterpret_cast<void*>(&options_open);
    engine_vt[6] = reinterpret_cast<void*>(&console); menu_vt[22] = reinterpret_cast<void*>(&yes_no_visible);
    static void* ui_object = ui_vt; static void* engine_object = engine_vt;
    static void* ui = &ui_object; static void* engine = &engine_object;
    void* vt = menu_vt; std::memcpy(menu_object, &vt, 4);
    static void* menu = menu_object;
    for (int at : {0x14, 0x28, 0x3C}) put(blocked + at, &ui);
    put(blocked + 0x4F, &question[0]); put(blocked + 0x61, &question[1]); put(blocked + 0x6E, &question[2]); put(blocked + 0x7B, &engine);
    call_to(press + 0x14, reinterpret_cast<void*>(&act));
    call_to(press + 0x27, reinterpret_cast<void*>(&sound));
    const unsigned char run_bytes[] = {0x8B,0x44,0x24,0x04,0x56,0x83,0xF8,0x0B,0x8B,0xF1, 0x50, 0xE8,0,0,0,0, 0x5E,0xC2,0x04,0x00};
    std::memcpy(runner, run_bytes, sizeof(run_bytes));
    call_to(runner + 0x0C, reinterpret_cast<void*>(&run));
    set_menu_test_panels(nullptr, screen, GetCurrentThreadId());

    reset(); // the ordinary press: the game takes it, and its window comes up
    CHECK(main_menu_block(&menu, press) == MenuBlock::none);
    CHECK(main_menu_press(&menu, press, 4) && pressed == 4 && sounds == 1 && closed == 0);
    screen_options = true;
    main_menu_press_tick(GetTickCount());
    screen_options = false; // closed by the player: not opened again
    main_menu_press_tick(GetTickCount() + 9000);
    CHECK(opened == -1);

    reset(); // a window on screen: refused, nothing is closed
    screen_options = true;
    CHECK(!main_menu_press(&menu, press, 1) && pressed == -1 && closed == 0);
    main_menu_press_tick(GetTickCount() + 9000);
    CHECK(pressed == -1 && opened == -1);

    reset(); // a window that counts as open but is not on screen
    stuck = 1;
    CHECK(main_menu_block(&menu, press) == MenuBlock::load_window);
    CHECK(main_menu_press(&menu, press, 4) && closed == 1 && pressed == 4);

    reset(); // ... and goes away only a few frames later
    stuck = 3;
    CHECK(main_menu_press(&menu, press, 4) && pressed == -1);
    for (int i = 0; i < 3 && pressed == -1; ++i) main_menu_press_tick(GetTickCount());
    CHECK(pressed == 4 && opened == -1);

    reset(); // a question never answered, not on screen
    question[1] = -1;
    CHECK(main_menu_block(&menu, press) == MenuBlock::question);
    CHECK(main_menu_press(&menu, press, 10) && question[1] == 0 && pressed == 10);

    reset(); // taken, but its action never runs: run after a while; not once the menu has closed
    CHECK(main_menu_press(&menu, press, 10));
    main_menu_press_tick(GetTickCount() + 3000);
    CHECK(ran == -1);
    main_menu_press_tick(GetTickCount() + 7000);
    CHECK(ran == 10 && *reinterpret_cast<int*>(menu_object + 0x2E8) == -1);
    reset();
    CHECK(main_menu_press(&menu, press, 0));
    screen_menu = false;
    main_menu_press_tick(GetTickCount() + 7000);
    CHECK(ran == -1);

    reset(); // an earlier press that hangs: given time, then the action runs
    *reinterpret_cast<int*>(menu_object + 0x2E8) = 11;
    CHECK(main_menu_press(&menu, press, 1) && pressed == -1);
    float& target = *reinterpret_cast<float*>(menu_object + 0x2DC);
    target = 0.0f;
    main_menu_press_tick(GetTickCount() + 2200); // the game's own fade-out takes 2 s
    CHECK(opened == -1 && target == 0.0f);
    main_menu_press_tick(GetTickCount() + 3500);
    CHECK(opened == 1 && target == 255.0f);

    reset(); // another button while the menu closes for the first: refused; the same one again: fine
    CHECK(main_menu_press(&menu, press, 0) && pressed == 0);
    CHECK(!main_menu_press(&menu, press, 10) && pressed == 0 && main_menu_press(&menu, press, 0));

    reset(); // Continue without a level would leave no menu at all; over a level it runs
    int& state = *reinterpret_cast<int*>(menu_object + 0x190);
    state = 0;
    console_open = 1;
    CHECK(main_menu_press(&menu, press, 11));
    main_menu_press_tick(GetTickCount() + 1000);
    CHECK(ran == -1);
    state = 1;
    CHECK(main_menu_press(&menu, press, 11));
    main_menu_press_tick(GetTickCount() + 1000);
    CHECK(ran == 11);
    state = 0;

    reset(); // the game's console, opened by the player: refused
    console_open = 1;
    screen_console = true;
    CHECK(!main_menu_press(&menu, press, 1) && pressed == -1);

    reset(); // blocked for good (the console cannot be closed here), and a menu that counts as hidden
    console_open = 1;
    CHECK(main_menu_press(&menu, press, 1));
    main_menu_press_tick(GetTickCount() + 1000);
    CHECK(pressed == -1 && opened == 1);
    reset();
    menu_visible = false;
    CHECK(main_menu_block(&menu, press) == MenuBlock::hidden && main_menu_press(&menu, press, 10));
    main_menu_press_tick(GetTickCount() + 1000);
    CHECK(ran == 10);

    reset(); // the game took it, but no window came
    CHECK(main_menu_press(&menu, press, 1) && pressed == 1);
    main_menu_press_tick(GetTickCount() + 1000);
    CHECK(opened == -1);
    main_menu_press_tick(GetTickCount() + 2000);
    CHECK(opened == 1);

    reset(); // Main Menu loses progress: never without the game's question
    console_open = 1;
    CHECK(main_menu_press(&menu, press, 9));
    main_menu_press_tick(GetTickCount() + 1000);
    CHECK(ran == -1 && pressed == -1);

    reset(); // other code: pressed as it is
    blocked[0x81] = 0x90;
    CHECK(main_menu_block(&menu, press) == MenuBlock::unreadable);
    blocked[0x81] = 0xFF;
    reset();
    set_menu_test_panels(nullptr, nullptr, 0);
    VirtualFree(code, 0, MEM_RELEASE);
}

static void test_console_ui() {
    SECTION("console overhaul bridge (0.8)");
    console_ui_reset_for_tests();
    MessageBus bus;
    init_console_ui(bus, GetCurrentThreadId(), nullptr, nullptr);
    CHECK(!console_overhaul_active() && !console_ui_is_open());

    std::vector<std::string> got_lines;
    bus.subscribe(7, "blse.console.line", [](const char*, const void* p, std::size_t n, void* u) {
        static_cast<std::vector<std::string>*>(u)->emplace_back(static_cast<const char*>(p), n);
    }, &got_lines);

    // Buffered before overhaul is enabled (e.g. startup output)
    console_ui_ingest_text('0', "VTMB ");
    console_ui_ingest_text('0', "ready\nWarning: test\n");
    CHECK(got_lines.empty());
    CHECK(console_ui_buffered_lines().size() == 2);

    // Plugin -> BLSE topics must NOT be reserved ("blse.*"), or PluginManager::publish rejects them.
    CHECK(!reserved_topic("console_ui.overhaul") && !reserved_topic("console_ui.state") &&
          !reserved_topic("console_ui.sync") && !reserved_topic("console_ui.exec") &&
          !reserved_topic("console_ui.complete_req"));

    // Enabling overhaul + sync replays prior buffered lines and streams new ones live
    const char one = '1', zero = '0';
    bus.publish("console_ui.overhaul", &one, 1);
    CHECK(console_overhaul_active() && !console_ui_is_open());
    bus.publish("console_ui.state", &one, 1);
    CHECK(console_ui_is_open());
    bus.publish("console_ui.sync", nullptr, 0);
    CHECK(got_lines.size() == 2 && got_lines[0] == "0VTMB ready" && got_lines[1] == "0Warning: test");

    console_ui_ingest_text('2', "caution line\n");
    CHECK(got_lines.size() == 3 && got_lines[2] == "2caution line");

    // Autocomplete ranking: prefix matches first sorted alphabetically, then substring fallback
    std::vector<ConsoleCompletion> pool = {
        {"sv_cheats", true, "0"},
        {"r_fov", true, "90"},
        {"noclip", false, "Toggle noclip"},
        {"mymod_status", false, "Status"},
        {"mymod_demo", false, "Demo"},
        {"my_fov_scale", true, "1.0"},
    };
    const auto r1 = console_ui_rank_completions(pool, "mymod_");
    CHECK(r1.size() == 2 && r1[0].name == "mymod_demo" && r1[1].name == "mymod_status");
    const auto r2 = console_ui_rank_completions(pool, "fov");
    CHECK(r2.size() == 2 && r2[0].name == "my_fov_scale" && r2[1].name == "r_fov");

    // Keys typed into the open console never reach the game
    static int game_keys;
    game_keys = 0;
    volatile int fake_keydown[key_count] = {};
    char* fake_bindings[key_count] = {};
    input_test_bind(fake_keydown, fake_bindings, [](int, int) { ++game_keys; }, GetCurrentThreadId(), &bus);
    input_test_key_event('a', 1);
    CHECK(game_keys == 0 && input_held_keys().size() == 1);

    // Disabling overhaul clears open state immediately
    bus.publish("console_ui.overhaul", &zero, 1);
    CHECK(!console_overhaul_active() && !console_ui_is_open());

    // ... and a key pressed in the console but released after it closed does not stay held
    input_test_key_event('a', 0);
    CHECK(game_keys == 0 && input_held_keys().empty());
    input_test_key_event('a', 1);
    input_test_key_event('a', 0);
    CHECK(game_keys == 2);

    // Owner tracking: plugin crash/unload removes its overhaul request and restores vanilla console
    console_ui_set_overhaul(42, true);
    bus.publish("console_ui.state", &one, 1);
    CHECK(console_overhaul_active() && console_ui_is_open());
    console_ui_set_overhaul(99, true);
    console_ui_remove_owner(42);
    CHECK(console_overhaul_active() && console_ui_is_open()); // owner 99 still active
    console_ui_remove_owner(99);
    CHECK(!console_overhaul_active() && !console_ui_is_open()); // last owner gone -> vanilla restored
    console_ui_reset_for_tests();
    { // a level is loading: the key does not reach the game, and no blse.menu_blocked
        static int reached = 0, announced = 0;
        reached = announced = 0;
        CHECK(menu_block(8, "inventory", true));
        MessageBus keys;
        CHECK(keys.subscribe(10, BLSE_MSG_MENU_BLOCKED, [](const char*, const void*, std::size_t, void*) { ++announced; }, nullptr) != 0);
        volatile int down[key_count] = {};
        char* binds[key_count] = {};
        char open_inventory[] = "slot6", forward[] = "+forward";
        binds['i'] = open_inventory;
        binds['w'] = forward;
        input_test_bind(down, binds, [](int, int) { ++reached; }, GetCurrentThreadId(), &keys);
        CHECK(!level_running());
        input_test_key_event('i', 1);
        CHECK(reached == 0 && announced == 0);
        input_test_key_event('i', 0);
        const int before = reached;
        input_test_key_event('w', 1);
        CHECK(reached == before + 1);
        input_test_key_event('w', 0);
        CHECK(menu_block(8, "inventory", false));
    }
}

static void test_073_ui_and_fx_helpers() {
    SECTION("0.8 prop highlight, pure-blur VMT filter, menu_block_key, transition_defer & struct ABIs");
    // Pure blur VMT classifier: accepts ScreenFeedback + $blur + _rt_FullFrameFB, rejects distortion/tint shaders.
    CHECK(ignores_alpha_vmt_text("\"RedVision\"\n{\n}\n"));
    CHECK(ignores_alpha_vmt_text("// red\n\n RedVision_dx8\n{\n}\n"));
    CHECK(!ignores_alpha_vmt_text("\"ScreenFeedback\"\n{\n\t\"$x\" \"RedVision\"\n}"));
    CHECK(!ignores_alpha_vmt_text(""));
    CHECK(blur_holds_still(true, false, 1.0f) && blur_holds_still(false, true, 1.0f) && blur_holds_still(false, false, 0.001f));
    CHECK(!blur_holds_still(false, false, 1.0f) && !blur_holds_still(false, false, 0.25f));
    CHECK(is_pure_blur_vmt_text("\"ScreenFeedback\"\n{\n\t\"$basetexture\" \"_rt_FullFrameFB\"\n\t\"$blur\" \"1\"\n\t\"$translucent\" \"1\"\n}"));
    CHECK(!is_pure_blur_vmt_text("\"Refract\"\n{\n\t\"$normalmap\" \"effects/bump\"\n\t\"$blur\" \"1\"\n\t\"$basetexture\" \"_rt_FullFrameFB\"\n}"));
    CHECK(!is_pure_blur_vmt_text("\"ScreenFeedback\"\n{\n\t\"$basetexture\" \"_rt_FullFrameFB\"\n\t\"$blur\" \"1\"\n\t\"$normalmap\" \"x\"\n}"));
    CHECK(!is_pure_blur_vmt_text("\"ScreenFeedback\"\n{\n\t\"$basetexture\" \"_rt_FullFrameFB\"\n\t\"$blur\" \"1\"\n\t\"$additive\" \"1\"\n}"));
    CHECK(!is_pure_blur_vmt_text("\"ScreenFeedback\"\n{\n\t\"$basetexture\" \"_rt_FullFrameFB\"\n\t\"$blur\" \"1\"\n\t\"$color\" \"[1 0 0]\"\n}"));

    // PropHighlightStack: owner stack, validation, clamping, and owner removal.
    PropHighlightStack ph;
    CHECK(ph.empty() && ph.active() == nullptr);
    CHECK(!ph.set(1, 0.5f, 0x112233u, 0x445566u, ""));
    CHECK(!ph.set(1, 0.5f, 0x112233u, 0x445566u, "../escape"));
    CHECK(ph.set(1, 1.5f, 0xFF112233u, 0x445566u, "highlights\\mask_a"));
    CHECK(ph.active() && ph.active()->owner == 1 && ph.active()->intensity == 1.0f &&
          ph.active()->loot_rgb == 0x112233u && ph.active()->grab_rgb == 0x445566u &&
          ph.active()->material == "highlights/mask_a");
    CHECK(ph.set(2, 0.45f, 0xF5B356u, 0xEBC688u, "highlights/mask_b"));
    CHECK(ph.active() && ph.active()->owner == 2 && ph.active()->material == "highlights/mask_b");
    ph.clear(2);
    CHECK(ph.active() && ph.active()->owner == 1);
    CHECK(ph.set(1, 0.0f, 0, 0, nullptr) && ph.empty());

    // menu_key_blocks is isolated from gameplay key_blocks and cleaned up by remove_input_owner.
    key_blocks().remove_owner(77);
    menu_key_blocks().remove_owner(77);
    menu_key_blocks().set(77, 27, true);
    CHECK(menu_key_blocks().blocked(27) && !key_blocks().blocked(27));
    remove_input_owner(77);
    CHECK(!menu_key_blocks().blocked(27));

    // transition_defer owner tracking.
    CHECK(!transition_defer_active());
    transition_defer_set(11, true);
    transition_defer_set(12, true);
    CHECK(transition_defer_active());
    transition_defer_remove_owner(11);
    CHECK(transition_defer_active());
    transition_defer_remove_owner(12);
    CHECK(!transition_defer_active());

    // ABI sanity checks for 0.8+ structs.
    CHECK(offsetof(BLSE_PropHighlight, struct_size) == 0 && offsetof(BLSE_PropHighlight, flags) == 20 &&
          offsetof(BLSE_PropHighlight, pickup_intensity) == 24 && offsetof(BLSE_PropHighlight, lock_rgb) == 28 &&
          sizeof(BLSE_PropHighlight) == 32);
    CHECK(offsetof(BLSE_HudLiveState, struct_size) == 0 && offsetof(BLSE_HudLiveState, aiming_sights) == 32 &&
          offsetof(BLSE_HudLiveState, status_effect_count) == 36 &&
          offsetof(BLSE_HudLiveState, active_disc_count) == 40 + BLSE_MAX_STATUS_EFFECTS * sizeof(BLSE_StatusEffect) &&
          offsetof(BLSE_HudLiveState, progress_active) == 40 + BLSE_MAX_STATUS_EFFECTS * sizeof(BLSE_StatusEffect) + 4 + BLSE_MAX_ACTIVE_DISCS * sizeof(BLSE_ActiveDiscipline) &&
          offsetof(BLSE_HudLiveState, use_hl_type) == offsetof(BLSE_HudLiveState, progress_active) + 20 + 64 &&
          offsetof(BLSE_HudLiveState, third_person) == offsetof(BLSE_HudLiveState, use_hl_type) + 20 + 64 + 96 + 16 &&
          offsetof(BLSE_HudLiveState, tp_crosshair) == offsetof(BLSE_HudLiveState, third_person) + 8 &&
          offsetof(BLSE_HudLiveState, player_history) == offsetof(BLSE_HudLiveState, tp_crosshair) + 20 &&
          sizeof(BLSE_HudLiveState) == offsetof(BLSE_HudLiveState, player_history) + 4);
    CHECK(reveal_with_patience(0, 0) == 0 && reveal_with_patience(90, 900) == 90 && reveal_with_patience(20, 1000) == 20 &&
          reveal_with_patience(20, 1150) == 127 && reveal_with_patience(20, 1300) == 255 && reveal_with_patience(255, 0) == 255);
    CHECK(offsetof(BLSE_PlayerTrait, name) == 28 && sizeof(BLSE_PlayerTrait) == 92);
    {   // what a step costs: the game's price, changed like the sheet's next one
        CHECK(step_cost(6, 6, 6) == 6 && step_cost(8, 12, 6) == 16 && step_cost(5, 13, 10) == 7);
        CHECK(step_cost(30000, 6, 6) == -1 && step_cost(10000, 10000, 10000) == -1 && step_cost(-1, 6, 6) == -1);
        CHECK(step_cost(8, 30000, 30000) == 8 && step_cost(8, 0, 6) == 8);
        const unsigned char call[] = {0xE8, 3, 0, 0, 0}, other[] = {0xE9, 3, 0, 0, 0};
        CHECK(call_target(call) == call + 8 && !call_target(other) && !call_target(nullptr));
        BLSE_PlayerTrait t{};
        CHECK(!read_player_trait("Strength", -1, t)); // no struct_size
        t.struct_size = sizeof(t);
        CHECK(!read_player_trait("Strength", -1, t) && !read_player_trait("", -1, t) && !read_player_trait(nullptr, -1, t)); // no client.dll here
    }
    CHECK(offsetof(BLSE_SubtitleState, struct_size) == 0 && offsetof(BLSE_SubtitleState, lines) == 12);
    CHECK(offsetof(BLSE_SignState, struct_size) == 0 && offsetof(BLSE_SignState, text) == 148);
    CHECK(offsetof(BLSE_BarterState, struct_size) == 0 && offsetof(BLSE_BarterState, merchant_items) == 184);
}

static void test_split_python_auto_compat() {
    SECTION("split automatic Python compatibility: loader policy, UI/HUD/scene/menu/input/readback bridges (0.8)");
    // 1. Source-level split-awareness detection (skips comments, enforces identifier boundaries, catches blse.split_link).
    CHECK(!script_is_split_aware("import blse\nblse.hud_set('a', 'hi', 0.1, 0.1)\n"));
    CHECK(!script_is_split_aware("# blse.split_role()\nmy_split_role = 1\nx = 'not blse.split_link'\n"));
    CHECK(script_is_split_aware("import blse\nif blse.split_role() == 2:\n    pass\n"));
    CHECK(script_is_split_aware("from blse import split_linked\n"));
    CHECK(script_is_split_aware("blse.split_send('mymod.x', '1')\n"));
    CHECK(script_is_split_aware("blse.subscribe('blse.split_link', cb)\n"));
    CHECK(script_is_split_aware("blse.subscribe(\"blse.split_link\", cb)\n"));
    CHECK(script_is_split_aware("\xEF\xBB\xBFif blse.split_role() == 1:\n    pass\n"));

    // 2. Directory scan & ScriptSplitPolicy in run_scripts.
    {
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        const std::wstring dir = std::wstring(tmp) + L"blse_split_script_test";
        CreateDirectoryW(dir.c_str(), nullptr);
        auto write_py = [&](const wchar_t* name, const char* content) {
            HANDLE f = CreateFileW((dir + L"\\" + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f != INVALID_HANDLE_VALUE) {
                DWORD w = 0;
                WriteFile(f, content, static_cast<DWORD>(std::strlen(content)), &w, nullptr);
                CloseHandle(f);
            }
        };
        write_py(L"plain.py", "x = 1\n");
        CHECK(!directory_has_split_aware_script(dir));
        write_py(L"aware.py", "if split_role() == 2:\n    pass\n");
        CHECK(directory_has_split_aware_script(dir));

        fake::reset();
        py::Api api = fake::api();
        logged.clear();
        ScriptRun r_all = run_scripts(api, dir, capture, ScriptSplitPolicy::run_all);
        CHECK(r_all.run == 2 && r_all.failed == 0 && r_all.skipped == 0);
        ScriptRun r_aware = run_scripts(api, dir, capture, ScriptSplitPolicy::split_aware_only);
        CHECK(r_aware.run == 1 && r_aware.failed == 0 && r_aware.skipped == 1);
        ScriptRun r_skip = run_scripts(api, dir, capture, ScriptSplitPolicy::skip_all);
        CHECK(r_skip.run == 0 && r_skip.failed == 0 && r_skip.skipped == 2);

        DeleteFileW((dir + L"\\plain.py").c_str());
        DeleteFileW((dir + L"\\aware.py").c_str());
        RemoveDirectoryW(dir.c_str());
        fake::reset();
    }

    // 3. UI frame event is forwardable when subscribed (mouse_move stays excluded).
    {
        CHECK(split_forwardable_topic(BLSE_MSG_UI_FRAME));
        CHECK(!split_forwardable_topic(BLSE_MSG_MOUSE_MOVE));
        MessageBus bus;
        auto noop = [](const char*, const void*, std::size_t, void*) {};
        bus.subscribe(10, BLSE_MSG_UI_FRAME, noop, nullptr);
        const auto interest = split_compute_interest(bus);
        CHECK(interest.size() == 1 && interest[0] == BLSE_MSG_UI_FRAME);
    }

    // 4. HUD overlay bridge: WORLD -> SCREEN upsert/focus/remove/snapshot/drop + SCREEN -> WORLD screen_size/text_size/input_text.
    {
        init_hud_overlay_split();
        hud_overlay().remove_owner(python_owner);
        hud_overlay().remove_owner(remote_python_owner);
        static std::vector<std::pair<std::string, std::string>> sent;
        sent.clear();
        split_bridge_set_test_sender([](const char* name, const std::string& payload) { sent.emplace_back(name, payload); });

        // Screen has a local split-aware Python element that must never be clobbered by world drop.
        hud_overlay().set(python_owner, "local_screen_el", "Local", 0.1f, 0.1f, 0xFFFFFFFFu, 20);

        // World creates HUD elements via PythonModule bound to hud_overlay().
        fake::reset();
        py::Api api = fake::api();
        MessageBus bus;
        PythonModule mod(api, bus, {"0.8", nullptr}, capture);
        CHECK(mod.install());
        mod.set_hud(&hud_overlay());

        split_set_role_for_tests(split_world, true);
        Object* r = fake::call("hud_set", {fake::str("w_txt"), fake::str("Hello"), fake::real(0.2), fake::real(0.3), fake::str("#FF8000"), fake::integer(28)});
        CHECK(as_int(r) == 1 && !fake::error); py::decref(r);
        r = fake::call("hud_z", {fake::str("w_txt"), fake::integer(5)});
        CHECK(as_int(r) == 1); py::decref(r);
        r = fake::call("hud_in_menus", {fake::str("w_txt"), fake::integer(1)});
        CHECK(as_int(r) == 1); py::decref(r);
        r = fake::call("hud_input", {fake::str("w_in"), fake::real(0.1), fake::real(0.5), fake::real(0.3), fake::real(0.05), fake::str("init")});
        CHECK(as_int(r) == 1); py::decref(r);
        r = fake::call("hud_focus", {fake::str("w_in")});
        CHECK(as_int(r) == 1); py::decref(r);
        CHECK(sent.size() >= 5);

        // Dispatch those frames in screen role -> applied under remote_python_owner.
        auto msgs = sent;
        sent.clear();
        split_set_role_for_tests(split_screen, true);
        for (const auto& m : msgs) {
            if (m.first == "hud") split_bridge_dispatch("blse.link.hud", m.second);
        }
        const HudElement* rtxt = hud_overlay().find(remote_python_owner, "w_txt");
        const HudElement* rin = hud_overlay().find(remote_python_owner, "w_in");
        CHECK(rtxt != nullptr && rtxt->z == 5 && rtxt->in_menus && rtxt->size == 28 && rtxt->color == 0xFF8000FFu);
        CHECK(rin != nullptr && rin->kind == HudKind::input && narrow(rin->text) == "init");
        CHECK(hud_overlay().focused() && hud_overlay().focused()->owner == remote_python_owner && hud_overlay().focused()->id == "w_in");

        // Screen syncs screen_size, text_size, and typed input text back to world.
        hud_bridge_sync_screen_size(1920, 1080);
        hud_bridge_sync_text_size(remote_python_owner, "w_txt", 192, 27);
        hud_bridge_sync_input_text(remote_python_owner, "w_in", L"typed_by_user");
        msgs = sent;
        sent.clear();
        split_set_role_for_tests(split_world, true);
        for (const auto& m : msgs) {
            if (m.first == "hud") split_bridge_dispatch("blse.link.hud", m.second);
        }
        int sw = 0, sh = 0;
        CHECK(hud_overlay().screen_size(sw, sh) && sw == 1920 && sh == 1080);
        float tw = 0, th = 0;
        CHECK(hud_overlay().size_of(python_owner, "w_txt", tw, th) && tw > 0.09f && tw < 0.11f);
        r = fake::call("hud_input_text", {fake::str("w_in")});
        CHECK(r && r->type == api.StringType && fake::as(r)->s == "typed_by_user"); py::decref(r);
        r = fake::call("hud_measure_text", {fake::str("Hello"), fake::integer(24)});
        CHECK(r && r->type == api.TupleType); py::decref(r);

        // Drop on screen removes remote_python_owner only, preserving local_screen_el.
        split_set_role_for_tests(split_screen, true);
        split_bridge_run_drop_for_tests();
        CHECK(hud_overlay().find(remote_python_owner, "w_txt") == nullptr);
        CHECK(hud_overlay().find(python_owner, "local_screen_el") != nullptr);

        // Snapshot from world replays w_txt & w_in cleanly.
        sent.clear();
        split_set_role_for_tests(split_world, true);
        split_bridge_run_snapshot_for_tests();
        msgs = sent;
        split_set_role_for_tests(split_screen, true);
        for (const auto& m : msgs) {
            if (m.first == "hud") split_bridge_dispatch("blse.link.hud", m.second);
        }
        CHECK(hud_overlay().find(remote_python_owner, "w_txt") != nullptr);
        CHECK(hud_overlay().find(remote_python_owner, "w_in") != nullptr);

        hud_overlay().remove_owner(python_owner);
        hud_overlay().remove_owner(remote_python_owner);
        mod.set_hud(nullptr);
        fake::reset();
        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
    }

    // 5. 3D scenes bridge: WORLD -> SCREEN upsert/drop/snapshot + availability.
    {
        init_hud_overlay_split();
        init_scenes_split();
        scene_store().remove_owner(python_owner);
        scene_store().remove_owner(remote_python_owner);
        hud_overlay().remove_owner(python_owner);
        hud_overlay().remove_owner(remote_python_owner);
        static std::vector<std::pair<std::string, std::string>> scene_sent;
        scene_sent.clear();
        split_bridge_set_test_sender([](const char* name, const std::string& payload) { scene_sent.emplace_back(name, payload); });

        split_set_role_for_tests(split_world, true);
        CHECK(scenes_available());
        CHECK(scene_set(python_owner, "portrait", 0.05f, 0.05f, 0.25f, 0.4f) == SceneResult::ok);
        const float pos[3] = {10, 20, 30}, ang[3] = {0, 180, 0};
        CHECK(scene_store().set_camera(python_owner, "portrait", pos, ang) == SceneResult::ok);
        scene_bridge_sync(python_owner, "portrait");

        auto scene_msgs = scene_sent;
        scene_sent.clear();
        split_set_role_for_tests(split_screen, true);
        for (const auto& m : scene_msgs) {
            if (m.first == "hud") split_bridge_dispatch("blse.link.hud", m.second);
            else if (m.first == "scene") split_bridge_dispatch("blse.link.scene", m.second);
        }
        const Scene* rs = scene_store().find(remote_python_owner, "portrait");
        CHECK(rs != nullptr && rs->camera_set && rs->camera[0] == 10.0f && rs->camera_angles[1] == 180.0f);

        // World-light entity/player position mirror (scene_op_world_pos = 5).
        {
            LinkWriter wp;
            wp.u8(5u); // scene_op_world_pos
            wp.str("portrait");
            wp.u8(1u); // valid
            const float wpos[3] = {12.5f, -34.0f, 56.25f};
            wp.vec3(wpos);
            split_bridge_dispatch("blse.link.scene", wp.data());
        }
        rs = scene_store().find(remote_python_owner, "portrait");
        CHECK(rs != nullptr && rs->world.remote_pos_valid && rs->world.remote_pos[0] == 12.5f &&
              rs->world.remote_pos[1] == -34.0f && rs->world.remote_pos[2] == 56.25f);

        split_bridge_run_drop_for_tests();
        CHECK(scene_store().find(remote_python_owner, "portrait") == nullptr);

        // hud_remove / hud_clear via Python also removes scenes and bridges scene removal/clear.
        {
            fake::reset();
            py::Api api = fake::api();
            MessageBus pbus;
            PythonModule mod(api, pbus, {"0.8", nullptr}, capture);
            CHECK(mod.install());
            mod.set_hud(&hud_overlay());
            split_set_role_for_tests(split_world, true);
            CHECK(scene_set(python_owner, "p_hud_rem", 0.0f, 0.0f, 0.2f, 0.2f) == SceneResult::ok);
            scene_sent.clear();
            Object* r = fake::call("hud_remove", {fake::str("p_hud_rem")});
            CHECK(as_int(r) == 1 && scene_store().find(python_owner, "p_hud_rem") == nullptr);
            py::decref(r);
            bool saw_scene_rem = false;
            for (const auto& m : scene_sent) if (m.first == "scene") saw_scene_rem = true;
            CHECK(saw_scene_rem);

            CHECK(scene_set(python_owner, "p_hud_clr", 0.0f, 0.0f, 0.2f, 0.2f) == SceneResult::ok);
            scene_sent.clear();
            r = fake::call("hud_clear", {});
            py::decref(r);
            CHECK(scene_store().find(python_owner, "p_hud_clr") == nullptr);
            bool saw_scene_clr = false;
            for (const auto& m : scene_sent) if (m.first == "scene") saw_scene_clr = true;
            CHECK(saw_scene_clr);
        }

        scene_store().remove_owner(python_owner);
        scene_store().remove_owner(remote_python_owner);
        hud_overlay().remove_owner(python_owner);
        hud_overlay().remove_owner(remote_python_owner);
        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
    }

    // 6. Input bridge: key blocks, bindings mirror, control_active, cursor pos, drop cleanup.
    {
        init_input_split();
        static std::vector<std::pair<std::string, std::string>> in_sent;
        in_sent.clear();
        split_bridge_set_test_sender([](const char* name, const std::string& payload) { in_sent.emplace_back(name, payload); });

        split_set_role_for_tests(split_world, true);
        const int k_e = key_from_name("e");
        const int k_tab = key_from_name("TAB");
        key_blocks().set(python_owner, k_e, true);
        input_bridge_block_key(0, k_e, true);
        terminal_key_blocks().set(python_owner, k_tab, true);
        input_bridge_block_key(1, k_tab, true);

        auto in_msgs = in_sent;
        in_sent.clear();
        // Simulate separate screen process state before dispatching world->screen messages.
        key_blocks().remove_owner(python_owner);
        terminal_key_blocks().remove_owner(python_owner);
        split_set_role_for_tests(split_screen, true);
        for (const auto& m : in_msgs) {
            if (m.first == "input") split_bridge_dispatch("blse.link.input", m.second);
        }
        CHECK(key_blocks().blocked(k_e) && terminal_key_blocks().blocked(k_tab));

        // Drop clears remote_python_owner key blocks.
        split_bridge_run_drop_for_tests();
        CHECK(!key_blocks().blocked(k_e) && !terminal_key_blocks().blocked(k_tab));

        // Bindings & cursor pos mirrored SCREEN -> WORLD.
        split_set_role_for_tests(split_world, true);
        {
            LinkWriter wb;
            wb.u8(7u); // input_op_bindings
            wb.u16(1u);
            wb.u8(static_cast<std::uint8_t>(k_e));
            wb.str("+use");
            split_bridge_dispatch("blse.link.input", wb.data());
        }
        std::string b;
        CHECK(key_binding(k_e, b) && b == "+use");
        const auto bound = keys_bound_to("+use");
        CHECK(bound.size() == 1 && bound[0] == k_e);
        // Plain key mirror (e.g. menu/console/blocked press) must NOT activate control_active.
        input_set_mirrored_key(k_e, true);
        CHECK(!control_active("+use"));
        // Game-context BLSE_MSG_CONTROL_DOWN / _UP activates and clears control_active.
        {
            std::string p = "+use";
            p.push_back('\0');
            p.append("e");
            LinkWriter we;
            we.str(BLSE_MSG_CONTROL_DOWN);
            we.str(p);
            we.u8(0u);
            split_bridge_dispatch("blse.link.event", we.data());
        }
        CHECK(control_active("+use"));
        {
            std::string p = "+use";
            p.push_back('\0');
            p.append("e");
            LinkWriter we;
            we.str(BLSE_MSG_CONTROL_UP);
            we.str(p);
            we.u8(0u);
            split_bridge_dispatch("blse.link.event", we.data());
        }
        CHECK(!control_active("+use"));
        input_set_mirrored_key(k_e, false);

        {
            LinkWriter wc;
            wc.u8(9u); // input_op_cursor_pos
            wc.f32(0.42f);
            wc.f32(0.73f);
            split_bridge_dispatch("blse.link.input", wc.data());
        }
        float cx = 0, cy = 0;
        CHECK(cursor_position(cx, cy) && cx > 0.41f && cx < 0.43f && cy > 0.72f && cy < 0.74f);

        remove_input_owner(python_owner);
        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
    }

    // 7. Menus, menu_contents, backdrops, and button sounds bridges.
    {
        init_menus_split();
        init_menu_contents_split();
        init_menu_sounds_split();
        init_screen_backdrop_split();
        static std::vector<std::pair<std::string, std::string>> menu_sent;
        menu_sent.clear();
        split_bridge_set_test_sender([](const char* name, const std::string& payload) { menu_sent.emplace_back(name, payload); });

        // World blocks inventory, sets backdrop and button sound, creates custom window & checkbox.
        split_set_role_for_tests(split_world, true);
        CHECK(menu_block(python_owner, "inventory", true));
        CHECK(set_menu_backdrop(python_owner, "game_menu", "materials/mymod/bg.jpg"));
        CHECK(set_button_sound(python_owner, "game_menu", "*", "click", "ui/click.wav", 0.8f, 100));
        CHECK(window_create(python_owner, "my_win", "My Window", 10, 20, 300, 200) == MenuResult::ok);
        CHECK(menu_add_checkbox(python_owner, "my_win", "", "chk1", "Enable", true, 10, 40, 120, 24) == MenuResult::ok);
        const auto wins = window_names();
        CHECK(wins.size() == 1 && wins[0] == "my_win");
        std::string val;
        CHECK(menu_value("my_win", "chk1", val) == MenuResult::ok && val == "1");

        auto menu_msgs = menu_sent;
        menu_sent.clear();
        // Simulate separate screen process state before dispatching world->screen messages.
        split_set_role_for_tests(split_screen, true);
        menu_unblock_owner(python_owner);
        menu_backdrop_remove_owner(python_owner);
        clear_button_sounds(python_owner);
        for (const auto& m : menu_msgs) {
            if (m.first == "menus") split_bridge_dispatch("blse.link.menus", m.second);
            else if (m.first == "backdrop") split_bridge_dispatch("blse.link.backdrop", m.second);
            else if (m.first == "btnsnd") split_bridge_dispatch("blse.link.btnsnd", m.second);
        }
        const auto blocked = blocked_screens();
        CHECK(blocked.size() == 1 && blocked[0] == "inventory");
        CHECK(button_sounds("game_menu").size() == 1);

        // Screen syncs open_menus, menu_panels, and value_update back to world.
        split_set_role_for_tests(split_world, true);
        {
            LinkWriter wo;
            wo.u8(3u); // menus_op_open_screens
            wo.u16(1u);
            wo.str("inventory");
            split_bridge_dispatch("blse.link.menus", wo.data());
        }
        const auto open = open_screen_names();
        CHECK(open.size() == 1 && open[0] == "inventory" && screen_open());
        {
            LinkWriter wp;
            wp.u8(33u); // mop_panels_sync
            wp.str("inventory");
            wp.u16(1u);
            wp.str("Title"); wp.str("Label"); wp.str("label"); wp.str("Inventory"); wp.str(""); wp.str("");
            wp.u8(3u); wp.i32(10); wp.i32(20); wp.i32(100); wp.i32(24);
            wp.u8(0u);
            split_bridge_dispatch("blse.link.menu", wp.data());
        }
        std::vector<MenuPanel> panels;
        CHECK(menu_panels("inventory", panels) && panels.size() == 1 && panels[0].path == "Title" && panels[0].text == "Inventory");
        {
            LinkWriter wv;
            wv.u8(35u); // mop_value_update
            wv.str("my_win"); wv.str("chk1"); wv.str("0");
            split_bridge_dispatch("blse.link.menu", wv.data());
        }
        CHECK(menu_value("my_win", "chk1", val) == MenuResult::ok && val == "0");

        // Cleanup on drop on screen and owner removal on world.
        split_set_role_for_tests(split_screen, true);
        split_bridge_run_drop_for_tests();
        CHECK(blocked_screens().empty());
        CHECK(button_sounds("game_menu").empty());

        // Replay log compaction: 5,000 repeated text/value updates stay compact and never hit the 4096 cap.
        split_set_role_for_tests(split_world, true);
        {
            PythonMenuBridgeScope scope;
            for (int i = 0; i < 5000; ++i) {
                char txt[32];
                std::snprintf(txt, sizeof(txt), "tick %d", i);
                CHECK(menu_set_text("my_win", "chk1", txt) == MenuResult::ok);
                CHECK(menu_set_value("my_win", "chk1", (i & 1) ? "1" : "0") == MenuResult::ok);
            }
            CHECK(menu_contents_test_replay_size() < 16);
            CHECK(window_create(python_owner, "my_win_2", "Second", 20, 30, 200, 120) == MenuResult::ok);
            CHECK(menu_contents_test_replay_size() < 16);
        }
        remove_menu_labels(python_owner);
        CHECK(menu_contents_test_replay_size() == 0);
        // Stale custom-window panels/values were cleared on owner removal.
        std::vector<MenuPanel> gone_panels;
        CHECK(!menu_panels("my_win", gone_panels));
        CHECK(menu_value("my_win", "chk1", val) != MenuResult::ok);
        menu_backdrop_remove_owner(python_owner);
        clear_button_sounds(python_owner);
        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
    }

    // 8. Dialog, weapon selection, loading progress, and terminal readback bridges (SCREEN <-> WORLD).
    {
        init_dialog_hud_split();
        init_weapon_select_split();
        init_screen_backdrop_split();
        init_terminal(nullptr);
        static std::vector<std::pair<std::string, std::string>> rb_sent;
        rb_sent.clear();
        split_bridge_set_test_sender([](const char* name, const std::string& payload) { rb_sent.emplace_back(name, payload); });

        split_set_role_for_tests(split_world, true);
        set_level_state_for_tests(true, false);
        // Loading progress starts at -1 (unavailable) until screen syncs it.
        screen_backdrop_engine_restart();
        CHECK(loading_progress() == -1);
        {
            LinkWriter wlp;
            wlp.u8(3u); // backdrop_op_progress
            wlp.i32(45);
            split_bridge_dispatch("blse.link.backdrop", wlp.data());
        }
        CHECK(loading_progress() == 45);

        // Dialog state mirror + pick forward.
        {
            LinkWriter wd;
            wd.u8(2u); // dlg_op_state
            wd.u8(1u); // active
            wd.u32(99u); // serial
            wd.str("Welcome, fledgling.");
            wd.u8(1u);
            wd.str("Who are you?"); wd.i32(BLSE_DIALOG_REPLY_PERSUASION); wd.i32(3);
            wd.u8(1u); // replies_shown
            wd.i32(-1); wd.str(""); wd.i32(0); wd.i32(0);
            split_bridge_dispatch("blse.link.dialog", wd.data());
        }
        BLSE_DialogState ds = {};
        ds.struct_size = sizeof(ds);
        CHECK(read_dialog_state(ds) && ds.active == 1 && ds.serial == 99u && std::strcmp(ds.npc_text, "Welcome, fledgling.") == 0 &&
              ds.reply_count == 1 && ds.reply_kind[0] == BLSE_DIALOG_REPLY_PERSUASION && ds.reply_level[0] == 3);
        rb_sent.clear();
        CHECK(pick_dialog_reply(0) && rb_sent.size() == 1 && rb_sent[0].first == "dialog");

        // Inactive dialog refuses pick_dialog_reply even while linked.
        {
            LinkWriter wd;
            wd.u8(2u); // dlg_op_state
            wd.u8(0u); // active = 0
            wd.u32(100u);
            wd.str("");
            wd.u8(0u);
            wd.u8(0u);
            wd.i32(-1); wd.str(""); wd.i32(0); wd.i32(0);
            split_bridge_dispatch("blse.link.dialog", wd.data());
        }
        rb_sent.clear();
        CHECK(!pick_dialog_reply(0) && rb_sent.empty());

        // Weapon selection & discipline mirror.
        {
            LinkWriter ww;
            ww.u8(2u); // wep_op_state
            ww.u8(1u); // have_ws
            ww.u8(1u); ww.i32(2); ww.i32(0); ww.i32(1);
            ww.u8(2u); ww.str("item_w_thirtyeight"); ww.str("item_w_glock_17c");
            ww.str("item_w_glock_17c"); ww.i32(17); ww.i32(17); ww.i32(51);
            ww.u8(1u); // have_disc
            ww.str("celerity"); ww.i32(3);
            split_bridge_dispatch("blse.link.weapon", ww.data());
        }
        BLSE_WeaponSelection ws = {};
        ws.struct_size = sizeof(ws);
        CHECK(read_weapon_selection(ws) && ws.open == 1 && ws.category == 2 && ws.highlighted == 1 && ws.item_count == 2 &&
              std::strcmp(ws.active, "item_w_glock_17c") == 0 && ws.clip == 17 && ws.reserve == 51);
        char dname[64] = {};
        int dlevel = 0;
        CHECK(read_selected_discipline(dname, sizeof(dname), dlevel) && std::strcmp(dname, "celerity") == 0 && dlevel == 3);

        // No level running (main menu) & level_shutdown: must NOT return stale dialog or weapon state.
        set_level_state_for_tests(false, false);
        CHECK(!read_dialog_state(ds));
        CHECK(!read_weapon_selection(ws));
        CHECK(!read_selected_discipline(dname, sizeof(dname), dlevel));
        set_level_state_for_tests(true, false);
        dialog_hud_level_shutdown();
        weapon_select_level_shutdown();
        CHECK(!read_dialog_state(ds));
        CHECK(!read_weapon_selection(ws));
        CHECK(!read_selected_discipline(dname, sizeof(dname), dlevel));

        // Terminal client state & input mirror.
        {
            LinkWriter wt;
            wt.u8(1u); // term_ui_op_state
            wt.u8(1u); // open
            wt.u8(1u); // awaiting_input
            wt.str("help");
            wt.i32(4); wt.i32(24); wt.i32(36); wt.i32(24); wt.i32(6); wt.i32(23); wt.i32(2);
            wt.u32(8u); wt.u8(1u);
            wt.u16(2u); wt.str("HOME MENU"); wt.str("> help");
            split_bridge_dispatch("blse.link.terminal_ui", wt.data());
        }
        BLSE_TerminalState ts = {};
        ts.struct_size = sizeof(ts);
        CHECK(read_terminal_state(ts) && ts.open == 1 && ts.awaiting_input == 1 && std::strcmp(ts.input, "help") == 0 && ts.caret == 4);
        std::vector<std::string> tlines;
        CHECK(read_terminal_screen(tlines) && tlines.size() == 2 && tlines[0] == "HOME MENU" && tlines[1] == "> help");
        rb_sent.clear();
        CHECK(set_terminal_input("quit", 4) && rb_sent.size() == 1 && rb_sent[0].first == "terminal_ui");

        set_level_state_for_tests(false, false);
        split_bridge_link_changed(false);
        split_bridge_set_test_sender(nullptr);
        split_set_role_for_tests(split_none, false);
    }
}

static void test_perf_hotpaths() {
    SECTION("per-frame hot path optimizations");
    // Bulk entity scan reads all non-null slots in [start, end) in one guarded pass.
    {
        struct FakeEntInfo { const void* entity; std::uint32_t serial; std::uint32_t pad; };
        struct FakeList { std::uint32_t header; FakeEntInfo entries[16]; } list = {};
        int dummy1 = 1, dummy2 = 2, dummy3 = 3, dummy4 = 4;
        list.entries[0].entity = &dummy1;
        list.entries[2].entity = &dummy2;
        list.entries[7].entity = &dummy3;
        list.entries[12].entity = &dummy4;
        const std::uintptr_t ptr = reinterpret_cast<std::uintptr_t>(&list);
        set_entity_list(&ptr);
        const void* out[8] = {};
        CHECK(list_non_null_entities(2, 16, out, 8) == 3);
        CHECK(out[0] == &dummy2 && out[1] == &dummy3 && out[2] == &dummy4);
        CHECK(list_non_null_entities(2, 16, out, 2) == 2);
        CHECK(out[0] == &dummy2 && out[1] == &dummy3);
        CHECK(list_non_null_entities(8, 12, out, 8) == 0);
        set_entity_list(nullptr);
        CHECK(list_non_null_entities(0, 16, out, 8) == 0);
    }
    // A mod that polls combat_state() keeps the watch (and its calm-down times) going for 5 seconds.
    CHECK(combat_query_recent(1000, 1000) && combat_query_recent(5999, 1000) && !combat_query_recent(6000, 1000) &&
          combat_query_recent(10, 0xFFFFFF00u)); // the tick counter wraps
    // MessageBus::publish fast-path: returns true with no subscribers, still invokes tap when set.
    {
        MessageBus bus;
        CHECK(bus.publish("blse.ui_frame", "1", 1));
        CHECK(!bus.publish("", "1", 1));
        CHECK(!bus.publish("blse.ui_frame", nullptr, 1));
        static int tap_hits = 0;
        tap_hits = 0;
        bus.set_publish_tap([](const char* topic, const void* payload, std::size_t size) {
            if (topic && std::strcmp(topic, "blse.ui_frame") == 0 && payload && size == 1) ++tap_hits;
        });
        CHECK(bus.publish("blse.ui_frame", "1", 1));
        CHECK(tap_hits == 1);
        bus.set_publish_tap(nullptr);
    }
    // MessageBus hash-indexed subscriber_count / external_subscriber_count across resize, unsubscribe, remove_owner.
    {
        MessageBus bus;
        auto noop = [](const char*, const void*, std::size_t, void*) {};
        std::vector<Subscription> subs;
        for (int i = 0; i < 60; ++i) {
            const std::string t = "perf.topic." + std::to_string(i);
            subs.push_back(bus.subscribe(10, t.c_str(), noop, nullptr));
        }
        const Subscription internal_sub = bus.subscribe(internal_owner, "perf.topic.7", noop, nullptr);
        const Subscription extra_sub = bus.subscribe(20, "perf.topic.7", noop, nullptr);
        CHECK(bus.subscriber_count("perf.topic.0") == 1 && bus.external_subscriber_count("perf.topic.0") == 1);
        CHECK(bus.subscriber_count("perf.topic.7") == 3 && bus.external_subscriber_count("perf.topic.7") == 2);
        CHECK(bus.subscriber_count("perf.topic.59") == 1 && bus.subscriber_count("perf.missing") == 0);
        CHECK(bus.unsubscribe(internal_owner, internal_sub));
        CHECK(bus.subscriber_count("perf.topic.7") == 2 && bus.external_subscriber_count("perf.topic.7") == 2);
        bus.remove_owner(10);
        CHECK(bus.subscriber_count("perf.topic.0") == 0 && bus.subscriber_count("perf.topic.59") == 0);
        CHECK(bus.subscriber_count("perf.topic.7") == 1 && bus.external_subscriber_count("perf.topic.7") == 1);
        CHECK(bus.unsubscribe(20, extra_sub));
        CHECK(bus.subscriber_count("perf.topic.7") == 0 && bus.size() == 0);
    }
    // process_damage with build_report = false still applies damage rules without formatting report text.
    {
        const EntityLayout* layout = entity_layout_for("vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd");
        CHECK(layout != nullptr);
        alignas(8) unsigned char victim[0x300] = {};
        const char* cls = "npc_thug";
        std::memcpy(victim + layout->classname_offset, &cls, sizeof(cls));
        alignas(4) unsigned char info[damage_info_size] = {};
        const float dmg = 20.0f;
        std::memcpy(info + damage_amount, &dmg, sizeof(dmg));
        DamageRules rules;
        DamageFilters filters;
        CHECK(rules.set(42, "npc_thug", "*", 0.5f));
        std::string report = "stale";
        CHECK(process_damage(victim, info, *layout, rules, filters, report, false));
        float after = 0.0f;
        std::memcpy(&after, info + damage_amount, sizeof(after));
        CHECK(after == 10.0f && report.empty());
    }
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0); // a crash must not swallow the output
    test_message_bus();
    test_build_profile();
    test_python_module();
    test_save_store();
    test_console();
    test_script_loader();
    test_entity_outputs();
    test_python_deferred();
    test_script_host();
    test_native_functions();
    test_damage();
    test_stats();
    test_python_commands();
    test_cleanup_plan();
    test_plugin_manager();
    test_function_recognition();
    test_dialog();
    test_inventory();
    test_entity_clear_failures();
    test_hud_text();
    test_menus();
    test_hud_overlay();
    test_hud_shapes();
    test_hud_d3d9_and_circles();
    test_hud_ui_framework();
    test_hud_text_entry();
    test_plugin_info();
    test_tasks_and_targets();
    test_draw_callbacks();
    test_d3d9_state_blocks();
    test_hooks_and_gameplay();
    test_cvars_items_inputs();
    test_changes_b0533();
    test_files_b0535();
    test_b0537();
    test_b0538();
    test_b0540();
    test_b0541();
    test_b0542();
    test_b0543();
    test_b0544();
    test_b0545();
    test_b0546();
    test_b0547();
    test_companions();
    test_animation();
    test_menu_sounds();
    test_model_anims();
    test_item_classes();
    test_outfits();
    test_scenes();
    test_json_limits();
    test_menus_camera_sound();
    test_input();
    test_disciplines();
    test_dialog_control();
    test_dialog_content();
    test_audit_modfiles_dialog_content();
    test_thread_crash_log();
    test_crash_report();
    test_log();
    test_split_gates();
    test_split_bridge();
    test_split_appearance();
    test_split_fx();
    test_split_camera_sound_speed_hud();
    test_split_events_and_commands();
    test_split_chargen();
    test_split_items();
    test_split_python_auto_compat();
    test_terminal();
    test_custom_cursor();
    test_console_ui();
    test_main_menu_press();
    test_073_ui_and_fx_helpers();
    test_perf_hotpaths();
    // Last: the shared input-string pool deliberately lives for the process lifetime.
    SECTION("input replacement string lifetime limit");
    GameVariant pooled = {};
    const int string_type = 2;
    std::memcpy(pooled.bytes + 16, &string_type, 4);
    CHECK(replace_variant(pooled, "audit.retained"));
    int inserted = 0;
    for (; inserted < 20001; ++inserted) {
        const std::string text = "audit.unique." + std::to_string(inserted);
        if (!replace_variant(pooled, text.c_str())) break;
    }
    CHECK(inserted > 0 && inserted < 20000);
    const std::string before_refusal = variant_text(pooled);
    CHECK(!replace_variant(pooled, "audit.over-limit") && variant_text(pooled) == before_refusal);
    CHECK(replace_variant(pooled, "audit.retained") && variant_text(pooled) == "audit.retained");
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
