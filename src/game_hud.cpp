// Hiding the game's own HUD, shared by mods: see game_hud.h.
#include "game_hud.h"
#include "blse_api.h"
#include "cvars.h"
#include "game_events.h"
#include "python_module.h"
#include "signature.h"
#include "split_bridge.h"
#include "split_link.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
namespace blse {

bool HudHides::set(Owner owner, bool hide) {
    for (std::size_t i = 0; i < owners_.size(); ++i) {
        if (owners_[i] != owner) continue;
        if (hide) return false;
        owners_.erase(owners_.begin() + static_cast<std::ptrdiff_t>(i));
        return true;
    }
    if (!hide) return false;
    owners_.push_back(owner);
    return true;
}
bool HudHides::of(Owner owner) const {
    for (const Owner o : owners_)
        if (o == owner) return true;
    return false;
}

int hidehud_while_hidden(int saved) { return (saved < 0 ? 0 : saved) | 4; }
bool game_hud_effective_hidden(const HudHides& hides, bool remote_hidden) { return hides.active() || remote_hidden; }

namespace {
HudHides requests;
bool remote_hidden = false; // 0.7.2: window process's view of whether the world hides the HUD
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
bool subscribed = false;

void logf(const std::string& line) { if (log_fn) log_fn(line.c_str()); }

// ---- client.dll's HUD manager
// CHudManager keeps its parts in a list at +0x170 ({part, next} nodes). Each part (IManagedHudElement):
// slot 4 its flag, slot 5 enable(bool), slot 6 enabled. The barter screen hides and shows them through the
// manager (slots 113 / 114 with a flag mask), after a getter returning the manager's global:
//   call getter; mov edx,[eax]; push 0xA06D; mov ecx,eax; call [edx+0x1C8]; call getter; mov edx,[eax];
//   push 0x10; mov ecx,eax; call [edx+0x1C4]
// The getter is `mov eax,[global]; ret`. A part's vgui panel is the part - 0x170 (the interface's own
// slot 2 converts so); its slots 21 / 22 are SetVisible(bool) / IsVisible, the same functions as in the
// manager's own vtable (checked: a part without them is only switched off, which fades over 2 s).
const char* const manager_pattern =
    "E8 ?? ?? ?? ?? 8B 10 68 6D A0 00 00 8B C8 FF 92 C8 01 00 00 E8 ?? ?? ?? ?? 8B 10 6A 10 8B C8 FF 92 C4 01 00 00";
constexpr int hide_mask = 0x13FEFF; // all but the dialogue (0x100), signs (0x40000, 0x80000) and the credits (0x200000)
constexpr std::size_t list_offset = 0x170, part_panel = 0x170;
constexpr int slot_set_visible = 21, slot_is_visible = 22;
constexpr int max_remembered = 64;
typedef int(__fastcall* PartFlagsFn)(void*, void*);
typedef void(__fastcall* PartEnableFn)(void*, void*, int);
typedef char(__fastcall* PartEnabledFn)(void*, void*);
typedef void(__fastcall* PanelSetVisibleFn)(void*, void*, int);
typedef char(__fastcall* PanelVisibleFn)(void*, void*);

HMODULE hud_module = nullptr;      // the client.dll the manager was looked for in
void** manager_global = nullptr;
bool manager_failed = false;       // a fault while walking the list (until client.dll changes)
void* parts_off[max_remembered];   // the parts BLSE switched off
int parts_off_count = 0;
void* panels_hidden[max_remembered];
int panels_hidden_count = 0;

// cl_drawhud / hidehud before the first request
struct SavedCvar { const char* name; std::string saved; bool changed; };
SavedCvar saved_cvars[] = {{"cl_drawhud", {}, false}, {"hidehud", {}, false}};
bool applied = false;             // BLSE has the HUD hidden now

std::uintptr_t image_end(HMODULE m) {
    __try {
        auto* base = reinterpret_cast<const unsigned char*>(m);
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        return reinterpret_cast<std::uintptr_t>(base) + nt->OptionalHeader.SizeOfImage;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool in_module(const void* p, std::size_t n) {
    const auto at = reinterpret_cast<std::uintptr_t>(p), lo = reinterpret_cast<std::uintptr_t>(hud_module), hi = image_end(hud_module);
    return hud_module && at >= lo && at < hi && n <= hi - at;
}
int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
bool parse(const char* text,std::vector<std::uint8_t>& bytes, std::vector<std::uint8_t>& mask) {
    for (const char* p = text; *p;) {
        if (*p == ' ') { ++p; continue; }
        if (p[0] == '?' && p[1] == '?') { bytes.push_back(0); mask.push_back(0); p += 2; continue; }
        int hi = hex_digit(p[0]), lo = hi < 0 ? -1 : hex_digit(p[1]);
        if (hi < 0 || lo < 0) return false;
        bytes.push_back(static_cast<std::uint8_t>(hi * 16 + lo));
        mask.push_back(0xFF);
        p += 2;
    }
    return !bytes.empty();
}
const unsigned char* scan_sections(HMODULE m, const std::uint8_t* bytes, const std::uint8_t* mask, std::size_t n) {
    const unsigned char* found = nullptr;
    __try {
        auto* base = reinterpret_cast<const unsigned char*>(m);
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s) {
            if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            const Match r = find_unique(base + s->VirtualAddress, s->Misc.VirtualSize, bytes, mask, n);
            if (r.status == MatchStatus::ambiguous || (r.status == MatchStatus::unique && found)) return nullptr;
            if (r.status == MatchStatus::unique) found = base + s->VirtualAddress + r.offset;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
    return found;
}
// The pattern's one match in the module's executable sections, or null (none or several).
const unsigned char* find_code(HMODULE m, const char* pattern) {
    std::vector<std::uint8_t> bytes, mask;
    if (!parse(pattern, bytes, mask)) return nullptr;
    return scan_sections(m, bytes.data(), mask.data(), bytes.size());
}

bool find_manager() {
    HMODULE client = GetModuleHandleW(L"client.dll");
    if (!client) return false;
    if (client == hud_module) return manager_global != nullptr && !manager_failed;
    hud_module = client; // a new client.dll (engine restart): what was remembered is gone
    manager_global = nullptr;
    manager_failed = false;
    parts_off_count = panels_hidden_count = 0;
    const unsigned char* call = find_code(client, manager_pattern);
    const unsigned char* getter = nullptr;
    if (call) {
        std::int32_t rel = 0;
        std::memcpy(&rel, call + 1, 4);
        getter = call + 5 + rel;
    }
    if (!call || !in_module(getter, 6) || getter[0] != 0xA1 || getter[5] != 0xC3) {
        logf("game HUD: client.dll's HUD manager was not found: its parts stay shown (the subtitles still hide)");
        return false;
    }
    void** global = nullptr;
    std::memcpy(&global, getter + 1, 4);
    if (!in_module(global, 4)) { logf("game HUD: the HUD manager's global is outside client.dll: its parts stay shown"); return false; }
    manager_global = global;
    return true;
}
bool part_ok(void* part) {
    if (!part) return false;
    void** vtable = *static_cast<void***>(part);
    return in_module(vtable, 7 * sizeof(void*)) && in_module(vtable[4], 1) && in_module(vtable[5], 1) && in_module(vtable[6], 1);
}
bool remembered(void* const* list, int count, void* p) {
    for (int i = 0; i < count; ++i)
        if (list[i] == p) return true;
    return false;
}
void** panel_of(void* part, void** manager_vtable) {
    void** panel = reinterpret_cast<void**>(static_cast<unsigned char*>(part) - part_panel);
    void** vtable = static_cast<void**>(panel[0]);
    if (!in_module(vtable, (slot_is_visible + 1) * sizeof(void*))) return nullptr;
    if (vtable[slot_set_visible] != manager_vtable[slot_set_visible] || vtable[slot_is_visible] != manager_vtable[slot_is_visible]) return nullptr;
    return panel;
}
// hide: switch off the shown parts in the mask (remembering them); else switch on the remembered ones
// still in the list.
void walk(bool hide) {
    __try {
        auto* manager = static_cast<unsigned char*>(*manager_global);
        if (!manager) return; // no manager yet
        void** manager_vtable = *reinterpret_cast<void***>(manager);
        if (!in_module(manager_vtable, (slot_is_visible + 1) * sizeof(void*))) return;
        void** node = *reinterpret_cast<void***>(manager + list_offset);
        for (int guard = 0; node && guard < 128; ++guard, node = static_cast<void**>(node[1])) {
            void* part = node[0];
            if (!part_ok(part)) continue;
            void** vtable = *static_cast<void***>(part);
            void** panel = panel_of(part, manager_vtable);
            void** panel_vtable = panel ? static_cast<void**>(panel[0]) : nullptr;
            if (hide) {
                if (!(reinterpret_cast<PartFlagsFn>(vtable[4])(part, nullptr) & hide_mask)) continue;
                if (reinterpret_cast<PartEnabledFn>(vtable[6])(part, nullptr)) {
                    reinterpret_cast<PartEnableFn>(vtable[5])(part, nullptr, 0);
                    if (!remembered(parts_off, parts_off_count, part) && parts_off_count < max_remembered) parts_off[parts_off_count++] = part;
                }
                if (panel && reinterpret_cast<PanelVisibleFn>(panel_vtable[slot_is_visible])(panel, nullptr)) { // no fade-out
                    reinterpret_cast<PanelSetVisibleFn>(panel_vtable[slot_set_visible])(panel, nullptr, 0);
                    if (!remembered(panels_hidden, panels_hidden_count, panel) && panels_hidden_count < max_remembered) panels_hidden[panels_hidden_count++] = panel;
                }
            } else {
                if (panel && remembered(panels_hidden, panels_hidden_count, panel)) reinterpret_cast<PanelSetVisibleFn>(panel_vtable[slot_set_visible])(panel, nullptr, 1);
                if (remembered(parts_off, parts_off_count, part)) reinterpret_cast<PartEnableFn>(vtable[5])(part, nullptr, 1);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        manager_failed = true;
    }
}
void hide_parts() {
    if (find_manager()) {
        walk(true);
        if (manager_failed) logf("game HUD: a fault while hiding the HUD's parts: they are left as they are until client.dll loads again");
    }
}
void show_parts() {
    if (find_manager()) walk(false);
    parts_off_count = panels_hidden_count = 0;
}

void send_hud_hide(bool hidden) {
    if (split_role() != split_world) return;
    LinkWriter w;
    w.u8(hidden ? 1u : 0u);
    split_bridge_send("hudhide", w);
}

void apply() {
    if (split_role() == split_world) return; // role 1 has no client HUD; state is bridged via blse.link.hudhide
    const bool want = game_hud_effective_hidden(requests, split_role() == split_screen && remote_hidden);
    if (want && !applied) {
        applied = true;
        for (SavedCvar& c : saved_cvars) {
            CvarInfo info;
            c.changed = false;
            if (!cvar_get(c.name, info)) continue;
            c.saved = info.value;
            char value[16];
            if (!std::strcmp(c.name, "hidehud")) sprintf_s(value, "%d", hidehud_while_hidden(static_cast<int>(info.number)));
            else sprintf_s(value, "0");
            c.changed = cvar_set(c.name, value);
        }
        hide_parts();
        char line[160];
        sprintf_s(line, "game HUD: hidden (%d part(s) switched off%s)", parts_off_count, manager_global && !manager_failed ? "" : "; the HUD manager is not available");
        logf(line);
    } else if (!want && applied) {
        applied = false;
        for (SavedCvar& c : saved_cvars)
            if (c.changed) { cvar_set(c.name, c.saved.c_str()); c.changed = false; }
        show_parts();
        logf("game HUD: shown again");
    }
}

void on_hud_hide_msg(LinkReader& r) {
    if (split_role() != split_screen) return;
    const bool h = r.u8() != 0;
    if (!r.at_end()) return;
    remote_hidden = h;
    try { apply(); } catch (...) {}
}

void on_hud_hide_snapshot() {
    if (split_role() == split_world && requests.active()) send_hud_hide(true);
}

void on_hud_hide_drop() {
    if (split_role() != split_screen) return;
    if (remote_hidden) {
        remote_hidden = false;
        try { apply(); } catch (...) {}
    }
}

void on_level_end(const char*, const void*, std::size_t, void*) {
    if (!requests.active() && !applied && !remote_hidden) return;
    const bool was = requests.active();
    requests.clear();
    if (split_role() == split_world) {
        if (was) send_hud_hide(false);
        return;
    }
    if (split_role() == split_screen) remote_hidden = false;
    try { apply(); } catch (...) {}
}
}

void init_game_hud(MessageBus& bus, DWORD thread, void (*log)(const char*)) {
    main_thread = thread;
    log_fn = log;
    requests.clear();
    remote_hidden = false;
    if (applied) {
        try { apply(); } catch (...) {}
    }
    if (!subscribed) {
        subscribed = true;
        bus.subscribe(internal_owner, BLSE_MSG_LEVEL_SHUTDOWN, on_level_end, nullptr);
        split_bridge_on("hudhide", on_hud_hide_msg);
        split_bridge_snapshot(on_hud_hide_snapshot);
        split_bridge_on_drop(on_hud_hide_drop);
    }
}

bool set_game_hud_hidden(Owner owner, bool hide, std::string* why) {
    if (GetCurrentThreadId() != main_thread) { if (why) *why = "not on the main thread"; return false; }
    if (hide && !level_running()) { if (why) *why = "no level is running"; return false; }
    const bool was = requests.active();
    requests.set(owner, hide);
    if (split_role() == split_world) {
        if (requests.active() != was) send_hud_hide(requests.active());
        return true;
    }
    apply();
    return true;
}

bool game_hud_hidden() { return game_hud_effective_hidden(requests, split_role() == split_screen && remote_hidden); }
bool game_hud_hidden_by(Owner owner) { return requests.of(owner); }

void game_hud_tick() {
    if (split_role() == split_world) return;
    if (!applied || GetCurrentThreadId() != main_thread || !level_running()) return;
    if (manager_global && !manager_failed) hide_parts(); // some parts switch themselves on (the use icon, the stealth meter)
}

void game_hud_remove_owner(Owner owner) {
    if (!requests.of(owner)) return;
    const bool was = requests.active();
    requests.remove_owner(owner);
    if (GetCurrentThreadId() == main_thread) {
        if (split_role() == split_world) {
            if (requests.active() != was) send_hud_hide(requests.active());
            return;
        }
        try { apply(); } catch (...) {}
    }
}

// --- Python ---
namespace {
const py::Api* api = nullptr;

py::Object* m_hide_game_hud(py::Object*, py::Object* args) {
    py::Object* arg = nullptr;
    if (!api->ArgParseTuple(args, "|O:hide_game_hud", &arg)) return nullptr;
    if (!arg || arg == api->None) return api->IntFromLong(game_hud_hidden() ? 1 : 0);
    if (arg->type != api->IntType) { api->ErrSetString(*api->ExcTypeError, "hide_game_hud(on): 1 hides the game's HUD, 0 lets go"); return nullptr; }
    std::string why;
    bool ok = false;
    try { ok = set_game_hud_hidden(python_owner, api->IntAsLong(arg) != 0, &why); } catch (...) {}
    if (!ok) logf("game HUD: hide_game_hud refused: " + why);
    return api->IntFromLong(ok ? 1 : 0);
}

py::MethodDef methods[] = {
    {"hide_game_hud", m_hide_game_hud, py::meth_varargs, "hide_game_hud([on]) -> with on: 1 or 0. 1 hides the game's own HUD (health, blood, Disciplines, use icon, subtitles; not BLSE's overlay) until hide_game_hud(0) or the level ends; it comes back when no mod asks any more. Without: 1 if some mod has it hidden."},
    {nullptr, nullptr, 0, nullptr},
};
}

void install_game_hud_python(const py::Api& a, void (*logf_)(const char*)) {
    api = &a;
    game_hud_remove_owner(python_owner); // the previous Python start's request
    py::Object* modules = a.ImportGetModuleDict();
    py::Object* blse_module = modules ? a.DictGetItemString(modules, "blse") : nullptr;
    if (!blse_module) { if (logf_) logf_("game HUD: the blse module is missing; hide_game_hud is not added"); return; }
    for (py::MethodDef* m = methods; m->name; ++m) {
        py::Object* fn = a.CFunctionNew(m, nullptr);
        if (!fn || a.ObjectSetAttrString(blse_module, m->name, fn) != 0) { a.ErrClear(); if (logf_) logf_("game HUD: hide_game_hud could not be added"); }
        py::decref(fn);
    }
}
}
