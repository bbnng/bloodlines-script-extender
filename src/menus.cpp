#include "patch_registry.h"
#include "menus.h"
#include "barter_hud.h"
#include "menu_contents.h"
#include "python_module.h"
#include "split_bridge.h"
#include "split_link.h"
#include "blse_api.h"
#include "module_check.h"
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>
namespace blse {
namespace {
typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);
typedef void (__fastcall* SetVisibleFn)(void*, void*, unsigned, bool);
typedef bool (__fastcall* IsVisibleFn)(void*, void*, unsigned);
typedef void* (__fastcall* ClientFn)(void*, void*, unsigned);
typedef unsigned (__fastcall* ParentFn)(void*, void*, unsigned);

constexpr int slot_client = 1, slot_set_visible = 13, slot_is_visible = 14, slot_parent = 18;
// vgui2.dll VPanelWrapper methods forward to the VPanel: Client -> +0x74, SetVisible -> +0x50,
// IsVisible -> +0x54 (checked in vgui2.dll; VPanel +0x50 tests and stores the flag at +0x42).
const unsigned char code_client[12] = {0x8B, 0x4C, 0x24, 0x04, 0x8B, 0x01, 0xFF, 0x50, 0x74, 0xC2, 0x04, 0x00};
const unsigned char code_set_visible[17] = {0x8B, 0x4C, 0x24, 0x04, 0x8B, 0x54, 0x24, 0x08, 0x52, 0x8B, 0x01, 0xFF, 0x50, 0x50, 0xC2, 0x08, 0x00};
const unsigned char code_is_visible[12] = {0x8B, 0x4C, 0x24, 0x04, 0x8B, 0x01, 0xFF, 0x50, 0x54, 0xC2, 0x04, 0x00};
// GetParent -> VPanel +0x64 (returns the parent at +0x10, which SetParent maintains).
const unsigned char code_parent[12] = {0x8B, 0x4C, 0x24, 0x04, 0x8B, 0x01, 0xFF, 0x50, 0x64, 0xC2, 0x04, 0x00};

// client.dll and GameUI.dll screens (RTTI class names) and the names BLSE reports with them
// (Esc -> CVMainMenu, I -> VBarterUI, C -> CharEditPanel with a QuestLogPanel tab).
// CBasePanel (the menu backdrop) and VItemInfoUI (part of the inventory) always come with another
// screen and are not reported.
struct Screen { const char* cls; const char* name; };
const Screen screens[] = {
    {"CVMainMenu", "game_menu"}, {"VBarterUI", "inventory"}, {"CharEditPanel", "character"}, {"QuestLogPanel", "journal"},
    {"VMapScreenUI", "map"}, {"VHotkeysUI", "hotkeys"}, {"VCharWizardUI", "character_creation"}, {"CHudDialog", "dialog"},
    {"CLoadGameDialog", "load_game"}, {"CSaveGameDialog", "save_game"}, {"COptionsDialog", "options"},
    {"CNewGameDialog", "new_game"}, {"CGameConsoleDialog", "console"}, {"CLoadingDialog", "loading"}, {"CLoadingDiscPanel", "loading"}, {"CHelpDialog", "help"},
    {"CConfirmDialog", "confirm"}, {"CNotifyDialog", "notice"}, // 0.8: "Are you sure?" and message boxes
};

MessageBus* bus = nullptr;
DWORD main_thread = 0;
SetVisibleFn original_set_visible = nullptr;
IsVisibleFn is_visible = nullptr;
ClientFn client_of = nullptr;
ParentFn parent_of = nullptr;
void* panel_iface = nullptr;
unsigned (*test_screen)(const char*) = nullptr;
bool reported_failure = false;
void (*log_fn)(const char*) = nullptr;

// Classes are looked up once per vtable.
struct Known { const void* vtable; signed char tracked; };
Known known[128];
int known_count = 0;

const void* vtable_of(const void* object) {
    __try { return *static_cast<const void* const*>(object); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool visible(void* self, unsigned vpanel) {
    __try { return is_visible(self, nullptr, vpanel); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void* panel_object(void* self, unsigned vpanel) {
    __try { return client_of(self, nullptr, vpanel); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// Screens reported open: a close is reported only for these (VGUI creates panels visible and the
// game hides them at startup, which is not a screen being closed).
struct Open { unsigned vpanel; char cls[48]; const char* name; };
Open open_panels[64];
int open_count = 0;
int find_open(unsigned vpanel) {
    for (int i = 0; i < open_count; ++i) if (open_panels[i].vpanel == vpanel) return i;
    return -1;
}

unsigned parent(void* self, unsigned vpanel) {
    __try { return parent_of(self, nullptr, vpanel); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

bool inside(void* self, unsigned vpanel, unsigned ancestor) {
    for (int depth = 0; vpanel && depth < 32; ++depth) {
        vpanel = parent(self, vpanel);
        if (vpanel == ancestor) return true;
    }
    return false;
}

// Payload: the screen's class name, then BLSE's name for it.
void publish(const char* topic, const char* cls, const char* name) {
    std::string p = cls;
    p.push_back('\0');
    p.append(name);
    bus->publish(topic, p.data(), p.size());
}

// b0.5.46: screens mods keep from opening (so their own shows instead). Hiding the screen's panel
// is not enough (the inventory is shown while the player is in an inventory state, which the game
// keeps re-showing every frame, with its item panel and no pointer): the key press that opens it
// is swallowed instead, before the game sees it. The screens the player opens with a
// key, by the commands bound to it (the game's config: i/F4 slot6, c +chareditor, l +questlog, k
// showhotkeys; client.dll's own commands for them), and the game menu by Escape.
struct BlockableScreen { const char* name; const char* cls; const char* commands[3]; };
const BlockableScreen blockable[] = {
    {"inventory", "VBarterUI", {"slot6", "showinventory", nullptr}},
    {"character", "CharEditPanel", {"+chareditor", "togglechareditor", "chareditor"}},
    {"journal", "QuestLogPanel", {"+questlog", "questlog", nullptr}},
    {"map", "VMapScreenUI", {"showmapscreen", "showsewermapscreen", nullptr}},
    {"hotkeys", "VHotkeysUI", {"showhotkeys", nullptr, nullptr}},
    {"game_menu", "CVMainMenu", {nullptr, nullptr, nullptr}}, // the Escape key
};
std::vector<std::pair<Owner, std::string>>& blocks() { static std::vector<std::pair<Owner, std::string>> v; return v; }
bool blocked(const char* name) {
    for (const auto& b : blocks()) if (b.second == name) return true;
    return false;
}

bool menus_split_wired = false;
std::vector<std::string>& mirrored_open_screens() { static std::vector<std::string> v; return v; }

enum : std::uint8_t {
    menus_op_block = 1,
    menus_op_unblock_owner = 2,
    menus_op_open_screens = 3,
};

void sync_open_screens_to_world() {
    if (split_role() != split_screen || !split_linked()) return;
    LinkWriter w;
    w.u8(menus_op_open_screens);
    w.u16(static_cast<std::uint16_t>(open_count));
    for (int i = 0; i < open_count; ++i) w.str(open_panels[i].name);
    split_bridge_send("menus", w);
}

// Tracked always (the HUD overlay asks which screens are open); published only when subscribed.
bool subscribed() {
    return bus->subscriber_count(BLSE_MSG_MENU_OPENED) || bus->subscriber_count(BLSE_MSG_MENU_CLOSED) ||
           split_wanted(BLSE_MSG_MENU_OPENED) || split_wanted(BLSE_MSG_MENU_CLOSED);
}

void note_shown(void* self, unsigned vpanel);
void __fastcall hook_set_visible(void* self, void* edx, unsigned vpanel, bool state) {
    const bool watch = bus && vpanel && GetCurrentThreadId() == main_thread;
    if (!watch) {
        original_set_visible(self, edx, vpanel, state);
        return;
    }
    // Hiding a panel that is not tracked as an open screen is a no-op: skip visible() SEH/vcall.
    if (!state) {
        const int at_before = find_open(vpanel);
        if (at_before < 0) {
            original_set_visible(self, edx, vpanel, false);
            return;
        }
    }
    const bool was = visible(self, vpanel);
    original_set_visible(self, edx, vpanel, state);
    if (was == state) return;
    try {
        if (!state) {
            const int at = find_open(vpanel);
            if (at < 0) return; // never reported open (hidden at startup, or not a screen)
            const Open closed = open_panels[at];
            open_panels[at] = open_panels[--open_count];
            // Screens inside it (tabs) close with it: hiding a parent does not call SetVisible on them.
            // Published after the list is updated: a subscriber may show or hide panels (this hook again).
            Open children[64];
            int child_count = 0;
            for (int i = open_count - 1; i >= 0; --i) {
                if (!inside(self, open_panels[i].vpanel, vpanel)) continue;
                if (child_count < 64) children[child_count++] = open_panels[i];
                open_panels[i] = open_panels[--open_count];
            }
            sync_open_screens_to_world();
            for (int i = 0; i < child_count; ++i) menu_contents_bridge_screen_closed(children[i].name);
            menu_contents_bridge_screen_closed(closed.name);
            if (subscribed()) for (int i = 0; i < child_count; ++i) publish(BLSE_MSG_MENU_CLOSED, children[i].cls, children[i].name);
            if (subscribed()) publish(BLSE_MSG_MENU_CLOSED, closed.cls, closed.name);
            return;
        }
        note_shown(self, vpanel);
    } catch (...) {
        if (!reported_failure && log_fn) log_fn("menus: a subscriber threw a C++ exception (further reports suppressed)");
        reported_failure = true;
    }
}
// A panel was shown: tracked if it is a screen, and published.
void note_shown(void* self, unsigned vpanel) {
    {
        const void* object = panel_object(self, vpanel);
        const void* vtable = object ? vtable_of(object) : nullptr;
        if (!vtable) return;
        int tracked = -1;
        for (int i = 0; i < known_count; ++i) if (known[i].vtable == vtable) tracked = known[i].tracked;
        if (tracked == 0) return;
        const std::string cls = rtti_class_name(object);
        const char* name = screen_name(cls);
        if (tracked < 0 && known_count < 128) known[known_count++] = {vtable, static_cast<signed char>(name ? 1 : 0)};
        if (!name) return;
        // It was hidden until now, so an entry for this panel is stale (the panel was destroyed while
        // open and its memory reused): replace it.
        int at = find_open(vpanel);
        if (at < 0) {
            if (open_count >= 64) return;
            at = open_count++;
        }
        Open o = {vpanel, {}, name};
        strncpy_s(o.cls, cls.c_str(), _TRUNCATE);
        open_panels[at] = o;
        // 0.8: if VBarterUI just opened in Shop/Loot mode, move VBarterUI & VItemInfoUI offscreen
        // synchronously before VGUI paints even a single frame (zero 1-frame vanilla flash).
        if (std::strcmp(name, "inventory") == 0) barter_hud_tick();
        sync_open_screens_to_world();
        menu_contents_bridge_sync_screen(name);
        // Delivered right away (VGUI code, not game logic); inside game internals Python gets it at
        // the next safe point as usual.
        if (subscribed()) publish(BLSE_MSG_MENU_OPENED, o.cls, name);
    }
}
bool code_matches(const void* code, const unsigned char* expected, std::size_t size) {
    __try { return std::memcmp(code, expected, size) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}

std::string class_from_type_name(const char* type_name) {
    if (!type_name || std::strncmp(type_name, ".?AV", 4) != 0) return std::string();
    const char* start = type_name + 4;
    const char* end = std::strchr(start, '@');
    return end && end > start ? std::string(start, end) : std::string();
}

namespace {
bool read_type_name(const void* object, char (&name)[128]) {
    name[0] = 0;
    __try {
        const auto* const* vtable = *static_cast<const unsigned char* const* const*>(object);
        const unsigned char* locator = vtable[-1];                  // RTTICompleteObjectLocator
        const unsigned char* type = *reinterpret_cast<const unsigned char* const*>(locator + 0xc); // TypeDescriptor
        const char* text = reinterpret_cast<const char*>(type + 8);
        std::size_t i = 0;
        for (; i < sizeof(name) - 1 && text[i]; ++i) name[i] = text[i];
        name[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        name[0] = 0;
        return false;
    }
    return true;
}
}

std::string rtti_class_name(const void* object) {
    char name[128];
    return object && read_type_name(object, name) ? class_from_type_name(name) : std::string();
}

const char* screen_name(const std::string& class_name) {
    for (const auto& s : screens) if (class_name == s.cls) return s.name;
    return nullptr;
}

bool screen_open(bool (*filter)(const char* name)) {
    if (split_role() == split_world) {
        for (const auto& name : mirrored_open_screens()) if (!filter || filter(name.c_str())) return true;
        return false;
    }
    for (int i = 0; i < open_count; ++i) if (!filter || filter(open_panels[i].name)) return true;
    return false;
}

void* vgui_panels() { return panel_iface; }
MessageBus* menu_bus() { return bus; }

void* open_screen_object(const char* name) {
    const unsigned vpanel = open_screen_panel(name);
    if (!vpanel || !panel_iface || !client_of || test_screen) return nullptr;
    return panel_object(panel_iface, vpanel);
}

unsigned open_screen_panel(const char* name) {
    if (!name) return 0;
    if (test_screen) return test_screen(name);
    for (int i = 0; i < open_count; ++i) if (!std::strcmp(open_panels[i].name, name)) return open_panels[i].vpanel;
    return 0;
}

std::vector<std::string> open_screen_names() {
    if (split_role() == split_world) return mirrored_open_screens();
    std::vector<std::string> out;
    for (int i = 0; i < open_count; ++i) out.push_back(open_panels[i].name);
    return out;
}

bool on_menu_thread() { return main_thread && GetCurrentThreadId() == main_thread; }

namespace {
// client.dll's CVMainMenu (the main menu = the Esc menu).
constexpr std::uint32_t rva_main_menu = 0x3ef0b4;
constexpr std::size_t panel_vpanel = 4;
void* read_pointer_at(const void* p) {
    __try { return *static_cast<void* const*>(p); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
// Shown on screen: its own flag and every parent's.
bool shown(void* self, unsigned vpanel) {
    for (int depth = 0; vpanel && depth < 32; ++depth) {
        if (!visible(self, vpanel)) return false;
        vpanel = parent(self, vpanel);
    }
    return true;
}
}

void adopt_shown_main_menu() {
    // The main menu is shown at startup (and after an engine restart) before BLSE watches SetVisible,
    // so SetVisible never reports it open: it is found by its global instead, so rules on game_menu
    // apply to the first main menu too. Checked twice a second while it is not listed.
    static DWORD checked_at = 0;
    if (!bus || !panel_iface || !on_menu_thread() || open_screen_panel("game_menu")) return;
    const DWORD now = GetTickCount();
    if (now - checked_at < 500) return;
    checked_at = now;
    const auto* client = reinterpret_cast<const unsigned char*>(GetModuleHandleW(L"client.dll"));
    if (!client || !module_contains(reinterpret_cast<HMODULE>(const_cast<unsigned char*>(client)), client + rva_main_menu)) return;
    void* menu = read_pointer_at(client + rva_main_menu);
    if (!menu || rtti_class_name(menu) != "CVMainMenu") return;
    const unsigned vpanel = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(read_pointer_at(static_cast<unsigned char*>(menu) + panel_vpanel)));
    if (!vpanel || panel_object(panel_iface, vpanel) != menu || !shown(panel_iface, vpanel)) return;
    try { note_shown(panel_iface, vpanel); } catch (...) {}
}

namespace {
// RTTICompleteObjectLocator +0x10 -> RTTIClassHierarchyDescriptor {signature, attributes, number
// of base classes, base class array}; each RTTIBaseClassDescriptor starts with its TypeDescriptor
// (name at +8). The class itself is the first entry.
bool derives_raw(const void* object, const char* type_name) {
    __try {
        const auto* const* vtable = *static_cast<const unsigned char* const* const*>(object);
        const unsigned char* locator = vtable[-1];
        const unsigned char* hierarchy = *reinterpret_cast<const unsigned char* const*>(locator + 0x10);
        const unsigned count = *reinterpret_cast<const unsigned*>(hierarchy + 8);
        const unsigned char* const* bases = *reinterpret_cast<const unsigned char* const* const*>(hierarchy + 0xc);
        for (unsigned i = 0; i < count && i < 64; ++i) {
            const unsigned char* type = *reinterpret_cast<const unsigned char* const*>(bases[i]);
            if (!std::strcmp(reinterpret_cast<const char*>(type + 8), type_name)) return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
}

bool rtti_derives_from(const void* object, const char* type_name) {
    return object && type_name && derives_raw(object, type_name);
}

bool blockable_screen(const char* name) {
    if (!name) return false;
    for (const auto& s : blockable) if (!std::strcmp(s.name, name)) return true;
    return false;
}

bool menu_key_blocked(const char* key_name, const char* binding, bool announce) {
    if (blocks().empty()) return false;
    std::string command = binding ? binding : "";
    const std::size_t space = command.find_first_of(" ;");
    if (space != std::string::npos) command.resize(space);
    for (const auto& s : blockable) {
        if (!blocked(s.name)) continue;
        bool match = !s.commands[0] && key_name && !_stricmp(key_name, "ESCAPE");
        for (const char* c : s.commands) match = match || (c && !command.empty() && !_stricmp(c, command.c_str()));
        if (!match) continue;
        if (announce && bus && (bus->subscriber_count(BLSE_MSG_MENU_BLOCKED) || split_wanted(BLSE_MSG_MENU_BLOCKED))) {
            try { publish(BLSE_MSG_MENU_BLOCKED, s.cls, s.name); } catch (...) {}
        }
        return true;
    }
    return false;
}

bool menu_block(Owner owner, const char* name, bool block) {
    if (owner != python_owner &&
        split_refuse_window_feature("menus", "this is the world process of the split; menus live in the game window's process"))
        return false;
    if (!blockable_screen(name)) return false;
    auto& v = blocks();
    bool changed = false;
    for (auto it = v.begin(); it != v.end(); ++it) {
        if (it->first != owner || it->second != name) continue;
        if (!block) { v.erase(it); changed = true; }
        if (changed && split_role() == split_world && owner == python_owner && split_linked()) {
            LinkWriter w;
            w.u8(menus_op_block);
            w.str(name);
            w.u8(0u);
            split_bridge_send("menus", w);
        }
        return true;
    }
    if (block) {
        try { v.push_back({owner, name}); } catch (...) { return false; }
        if (split_role() == split_world && owner == python_owner && split_linked()) {
            LinkWriter w;
            w.u8(menus_op_block);
            w.str(name);
            w.u8(1u);
            split_bridge_send("menus", w);
        }
    }
    return true;
}

void menu_unblock_owner(Owner owner) {
    auto& v = blocks();
    bool had = false;
    for (std::size_t k = v.size(); k-- > 0;) {
        if (v[k].first == owner) { v.erase(v.begin() + static_cast<std::ptrdiff_t>(k)); had = true; }
    }
    if (had && split_role() == split_world && owner == python_owner && split_linked()) {
        LinkWriter w;
        w.u8(menus_op_unblock_owner);
        split_bridge_send("menus", w);
    }
}

std::vector<std::string> blocked_screens() {
    std::vector<std::string> out;
    for (const auto& b : blocks()) {
        bool seen = false;
        for (const auto& o : out) seen = seen || o == b.second;
        if (!seen) out.push_back(b.second);
    }
    return out;
}

void set_menu_test_panels(void* panels, unsigned (*screen)(const char*), unsigned long thread) {
    panel_iface = panels;
    test_screen = screen;
    main_thread = thread;
}

void set_virtual_screen_open(const char* cls, const char* name, bool open) {
    if (!cls || !*cls || !name || !*name) return;
    if (main_thread && GetCurrentThreadId() != main_thread) return;
    int at = -1;
    for (int i = 0; i < open_count; ++i) {
        if (open_panels[i].vpanel == 0 && !std::strcmp(open_panels[i].name, name)) { at = i; break; }
    }
    if (open) {
        if (at >= 0) return;
        if (open_count >= 64) return;
        Open o = {0, {}, name};
        strncpy_s(o.cls, cls, _TRUNCATE);
        open_panels[open_count++] = o;
        sync_open_screens_to_world();
        try { if (bus && subscribed()) publish(BLSE_MSG_MENU_OPENED, o.cls, o.name); } catch (...) {}
    } else {
        if (at < 0) return;
        const Open closed = open_panels[at];
        open_panels[at] = open_panels[--open_count];
        sync_open_screens_to_world();
        try { if (bus && subscribed()) publish(BLSE_MSG_MENU_CLOSED, closed.cls, closed.name); } catch (...) {}
    }
}

void reset_menu_state() {
    known_count = 0;
    open_count = 0;
    panel_iface = nullptr; // vgui2.dll is loaded again (at another address); install sets it again
    mirrored_open_screens().clear();
    sync_open_screens_to_world();
}

namespace {
void send_menus_blocks_snapshot(bool clear_first) {
    if (split_role() != split_world || !split_linked()) return;
    if (clear_first) {
        LinkWriter wc;
        wc.u8(menus_op_unblock_owner);
        split_bridge_send("menus", wc);
    }
    for (const auto& b : blocks()) {
        if (b.first != python_owner) continue;
        LinkWriter w;
        w.u8(menus_op_block);
        w.str(b.second);
        w.u8(1u);
        split_bridge_send("menus", w);
    }
}

void on_menus_link_msg(LinkReader& r) {
    const std::uint8_t op = r.u8();
    if (!r.ok()) return;
    if (split_role() == split_screen) {
        if (op == menus_op_block) {
            const std::string name = r.str();
            const bool on = r.u8() != 0;
            if (!r.at_end()) return;
            menu_block(remote_python_owner, name.c_str(), on);
        } else if (op == menus_op_unblock_owner) {
            if (!r.at_end()) return;
            menu_unblock_owner(remote_python_owner);
        }
    } else if (split_role() == split_world) {
        if (op == menus_op_open_screens) {
            const std::uint16_t n = r.u16();
            if (n > 64) return;
            std::vector<std::string> next;
            next.reserve(n);
            for (std::uint16_t i = 0; i < n && r.ok(); ++i) next.push_back(r.str());
            if (!r.at_end()) return;
            mirrored_open_screens() = std::move(next);
        }
    }
}

void on_menus_link_up() {
    if (split_role() == split_world) send_menus_blocks_snapshot(true);
    else if (split_role() == split_screen) sync_open_screens_to_world();
}

void on_menus_link_down() {
    if (split_role() == split_world) mirrored_open_screens().clear();
}

void on_menus_snapshot() { send_menus_blocks_snapshot(false); }

void on_menus_drop() {
    if (split_role() == split_screen) menu_unblock_owner(remote_python_owner);
}
}

void init_menus_split() {
    if (menus_split_wired) return;
    menus_split_wired = true;
    split_bridge_on("menus", on_menus_link_msg);
    split_bridge_on_link(on_menus_link_up, on_menus_link_down);
    split_bridge_snapshot(on_menus_snapshot);
    split_bridge_on_drop(on_menus_drop);
}

MenuEventsResult install_menu_events(MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    HMODULE vgui = GetModuleHandleW(L"vgui2.dll");
    if (!vgui) return {false, "vgui2.dll is not loaded"};
    auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(vgui, "CreateInterface"));
    if (!create) return {false, "vgui2.dll has no CreateInterface export"};
    int code = 0;
    void* panel = create("VGUI_Panel003", &code);
    if (!panel || !module_contains(vgui, panel)) return {false, "VGUI_Panel003 interface unavailable"};
    void** vtable = *static_cast<void***>(panel);
    if (!module_contains(vgui, vtable) || !module_contains(vgui, vtable + slot_parent)) return {false, "panel vtable is outside vgui2.dll"};
    if (vtable[slot_set_visible] == reinterpret_cast<void*>(hook_set_visible)) { panel_iface = panel; return {true, "already installed"}; }
    if (!code_matches(vtable[slot_client], code_client, sizeof(code_client)) ||
        !code_matches(vtable[slot_set_visible], code_set_visible, sizeof(code_set_visible)) ||
        !code_matches(vtable[slot_is_visible], code_is_visible, sizeof(code_is_visible)) ||
        !code_matches(vtable[slot_parent], code_parent, sizeof(code_parent)))
        return {false, "vgui2.dll panel methods differ from the analyzed version (or another mod hooked them)"};
    client_of = reinterpret_cast<ClientFn>(vtable[slot_client]);
    is_visible = reinterpret_cast<IsVisibleFn>(vtable[slot_is_visible]);
    parent_of = reinterpret_cast<ParentFn>(vtable[slot_parent]);
    original_set_visible = reinterpret_cast<SetVisibleFn>(vtable[slot_set_visible]);
    panel_iface = panel;
    bus = &message_bus;
    main_thread = thread;
    log_fn = log;
    DWORD old = 0;
    if (!VirtualProtect(&vtable[slot_set_visible], sizeof(void*), PAGE_READWRITE, &old)) return {false, "could not write the panel vtable"};
    InterlockedExchangePointer(&vtable[slot_set_visible], reinterpret_cast<void*>(hook_set_visible));
    DWORD ignored = 0;
    VirtualProtect(&vtable[slot_set_visible], sizeof(void*), old, &ignored);
    claim_internal_patch(&vtable[slot_set_visible], sizeof(void*), PatchKind::pointer, "menu events", &original_set_visible);
    return {true, "installed"};
}
}
