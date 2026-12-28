// The game's weapon selection list and the selected Discipline: see weapon_select.h.
#include "weapon_select.h"
#include "game_events.h"
#include "inline_hook.h"
#include "signature.h"
#include "split_bridge.h"
#include "split_link.h"
#include "stats.h"
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
namespace blse {

bool weapon_list_paint_skipped(bool hide, int category) { return hide && category >= 1 && category <= 6; }
bool discipline_list_paint_skipped(bool hide_weapons, bool hide_disciplines, int category) {
    if (hide_weapons && category >= 1 && category <= 6) return true;
    if (hide_disciplines && category == 0) return true;
    return false;
}

void lower_stat_name(const char* in, char* out, std::size_t capacity) {
    if (!out || !capacity) return;
    std::size_t k = 0;
    for (; in && in[k] && k + 1 < capacity; ++k) {
        const char c = in[k];
        out[k] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    out[k] = 0;
}

namespace {
void (*log_fn)(const char*) = nullptr;
void logf(const char* line) { if (log_fn) log_fn(line); }

// CHudWeaponSelection's paint; its 3rd byte on is the local player global's address.
const char* const paint_pattern =
    "56 8B 35 ?? ?? ?? ?? 57 8B F9 85 F6 74 2B E8 ?? ?? ?? ?? 84 C0 75 22 8B 06 8B CE FF 90 9C 02 00 00";
// C_BaseCombatWeapon's item data: mov ax,[ecx+0x95E]; push eax; call lookup; add esp,4; ret
const char* const weapon_info_pattern = "66 8B 81 5E 09 00 00 50 E8 ?? ?? ?? ?? 83 C4 04 C3";
// GetWeapon (slot 166), where it picks the list of the items the local player carries and looks a handle up:
// +16 the list's address (first member: the handles, +0xC how many), +61 the client entity list pointer's.
const char* const carried_pattern =
    "8B 81 24 16 00 00 BD ?? ?? ?? ?? 85 C0 75 05 BD ?? ?? ?? ?? 8B 5D 0C 33 C0 85 DB 89 6C 24 24 89 44 24 10 0F 8E ?? ?? ?? ?? "
    "8B 7D 00 8D 14 85 00 00 00 00 8B 04 87 83 F8 FF 74 21 8B 35 ?? ?? ?? ?? 8B C8 81 E1 FF 1F 00 00 C1 E8 0D";
// GetDiscAtIndex (client.dll 0x100A94D0): sub esp,0Ch; push ebx; push ebp; mov eax, offset dword_105F8E70
const char* const disc_order_pattern =
    "83 EC 0C 53 55 B8 ?? ?? ?? ?? 56 57 8B D9 C7 44 24 10 00 00 00 00";
constexpr int max_disc_slots = 17;
constexpr std::size_t stat_list_values = 8; // CVStatList_t: +8 pointer to pointer to int[] values
constexpr std::size_t weapon_position = 0x79C; // m_iInvenPos; 255: being taken away
constexpr int no_position = 255, max_carried = 4096;
constexpr std::size_t hud_open = 0x1C;
constexpr std::size_t player_category = 0x1614, player_index = 0x1618;
constexpr std::size_t player_discipline = 0x14D8, player_discipline_level = 0x14E0;
constexpr std::size_t player_stat_count = 0x1178, player_stat_lists = 0x117C, stat_list_kind = 0x10;
constexpr int stat_kind_disciplines = 2, no_discipline = 31;
constexpr int slot_get_weapon = 166, slot_highlighted = 167, slot_listed = 177;
constexpr int slot_active_weapon = 148;   // player: the weapon in hand (CTargeted 0x100641DE reads it so)
constexpr int slot_clip_size = 148;       // weapon, argument 0: rounds the clip holds ("5/6")
constexpr std::size_t weapon_ammo_type = 0x7A4, weapon_clip = 0x7AC;
constexpr std::size_t player_ammo = 0xFDC; // + 4 * ammo type: rounds carried (0x10097F80)
constexpr std::size_t info_uses_ammo = 9288;
constexpr std::size_t info_classname = 8;
constexpr int max_positions = 7; // the game's list shows positions 0..6 of a bucket

typedef void(__fastcall* PaintFn)(void*, void*, int);
typedef void*(__fastcall* GetWeaponFn)(void*, void*, int, int, int);
typedef void*(__fastcall* GetHighlightedFn)(void*, void*);
typedef char(__fastcall* ListedFn)(void*, void*);
typedef const unsigned char*(__fastcall* WeaponInfoFn)(void*, void*);
typedef void*(__fastcall* ActiveWeaponFn)(void*, void*);
typedef int(__fastcall* ClipSizeFn)(void*, void*, int);

HMODULE client = nullptr;
bool looked = false;            // the patterns were searched in this client.dll
unsigned char* paint = nullptr; // null: unknown client.dll
void** player_global = nullptr;
WeaponInfoFn weapon_info = nullptr;
const unsigned char* carried_list = nullptr; // null: not found, weapon_ammo is unavailable
void** client_entities = nullptr;
const int* disc_order_table = nullptr; // client.dll's 17-entry F1..F7 discipline display order
InlineHook paint_hook;
HMODULE hooked_in = nullptr;
bool hide_lists = false;
std::vector<Owner> disc_hide_owners;
bool remote_hide_disc = false;
void* hud_element = nullptr;    // CHudWeaponSelection, seen at its paint

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
unsigned char* scan_sections(HMODULE m, const std::uint8_t* bytes, const std::uint8_t* mask, std::size_t n) {
    unsigned char* found = nullptr;
    __try {
        auto* base = reinterpret_cast<unsigned char*>(m);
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
unsigned char* find_code(HMODULE m, const char* pattern) {
    std::vector<std::uint8_t> bytes, mask;
    for (const char* p = pattern; *p;) {
        if (*p == ' ') { ++p; continue; }
        if (p[0] == '?' && p[1] == '?') { bytes.push_back(0); mask.push_back(0); p += 2; continue; }
        const int hi = hex_digit(p[0]), lo = hi < 0 ? -1 : hex_digit(p[1]);
        if (hi < 0 || lo < 0) return nullptr;
        bytes.push_back(static_cast<std::uint8_t>(hi * 16 + lo));
        mask.push_back(0xFF);
        p += 2;
    }
    return bytes.empty() ? nullptr : scan_sections(m, bytes.data(), mask.data(), bytes.size());
}

// Finds the code in the current client.dll (again after an engine restart). False: unavailable.
bool find_client() {
    // Cached per engine start (weapon_select_engine_restart clears client / looked).
    if (looked && client) return paint && weapon_info && player_global;
    HMODULE m = GetModuleHandleW(L"client.dll");
    if (!m) return false;
    if (m != client || !looked) {
        client = m;
        looked = true;
        paint = find_code(m, paint_pattern);
        weapon_info = reinterpret_cast<WeaponInfoFn>(find_code(m, weapon_info_pattern));
        player_global = nullptr;
        hud_element = nullptr;
        if (paint) std::memcpy(&player_global, paint + 3, 4);
        if (!paint || !weapon_info || !player_global)
            logf("weapon selection: client.dll's weapon list was not found (another client.dll?): weapon_selection, "
                 "selected_discipline and BLSE_HUD_PART_WEAPON_LIST are unavailable");
        carried_list = nullptr;
        client_entities = nullptr;
        disc_order_table = nullptr;
        if (const unsigned char* code = find_code(m, carried_pattern)) {
            std::memcpy(&carried_list, code + 16, 4);
            std::memcpy(&client_entities, code + 61, 4);
        } else logf("weapon selection: the list of carried items was not found (another client.dll?): weapon_ammo is unavailable");
        if (const unsigned char* code = find_code(m, disc_order_pattern)) {
            std::memcpy(&disc_order_table, code + 6, 4);
        }
    }
    return paint && weapon_info && player_global;
}

int category_of(void* player) {
    __try { return *reinterpret_cast<int*>(static_cast<unsigned char*>(player) + player_category); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
void* local_player() {
    __try { return player_global ? *player_global : nullptr; } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

void __fastcall hook_paint(void* self, void* edx, int arg) {
    hud_element = self;
    const bool hide_disc = !disc_hide_owners.empty() || (split_role() == split_screen && remote_hide_disc);
    if ((hide_lists || hide_disc) && level_running()) {
        void* player = local_player();
        if (player && discipline_list_paint_skipped(hide_lists, hide_disc, category_of(player))) return;
    }
    reinterpret_cast<PaintFn>(paint_hook.original())(self, edx, arg);
}

bool install_paint_hook() {
    if (!find_client()) return false;
    if (paint_hook.original() && hooked_in == client) return true;
    if (paint_hook.original() && jumps_to(paint, reinterpret_cast<void*>(&hook_paint))) { hooked_in = client; return true; }
    unsigned char expected[7];
    std::memcpy(expected, paint, sizeof(expected)); // push esi; mov esi,[player global] (checked by the pattern)
    const HookResult r = paint_hook.install(paint, expected, sizeof(expected), reinterpret_cast<void*>(&hook_paint),
                                            internal_owner, "BLSE: weapon selection list");
    const bool ok = r == HookResult::installed || r == HookResult::already_installed;
    if (ok) hooked_in = client;
    else {
        char line[160];
        sprintf_s(line, "weapon selection: the weapon list could not be hooked (%s): it stays shown", describe(r));
        logf(line);
    }
    return ok;
}

void copy_name(char* out, std::size_t capacity, const char* in) {
    std::size_t k = 0;
    for (; in && in[k] && k + 1 < capacity; ++k) out[k] = in[k];
    out[k] = 0;
}

// The rounds of a weapon the player carries; all -1 if it uses no ammunition. Within a __try.
void ammo_of(unsigned char* player, void* w, const unsigned char* info, std::int32_t& clip, std::int32_t& clip_size, std::int32_t& reserve) {
    clip = clip_size = reserve = -1;
    auto* wp = static_cast<unsigned char*>(w);
    const int type = *reinterpret_cast<int*>(wp + weapon_ammo_type);
    if (!info || type <= 0 || type >= 64 || *reinterpret_cast<const int*>(info + info_uses_ammo) == 0) return;
    const int in_clip = *reinterpret_cast<int*>(wp + weapon_clip);
    clip = in_clip < 0 ? 0 : in_clip;
    clip_size = reinterpret_cast<ClipSizeFn>((*reinterpret_cast<void***>(w))[slot_clip_size])(w, nullptr, 0);
    reserve = *reinterpret_cast<int*>(player + player_ammo + 4 * static_cast<std::size_t>(type));
}

bool read_carried(void* player, const char* classname, BLSE_WeaponAmmo& out) {
    __try {
        const auto* handles = *reinterpret_cast<const std::uint32_t* const*>(carried_list);
        const int count = *reinterpret_cast<const int*>(carried_list + 0xC);
        const auto* entities = static_cast<const unsigned char*>(*client_entities);
        if (!handles || !entities || count <= 0 || count > max_carried) return false;
        for (int i = 0; i < count; ++i) {
            const std::uint32_t h = handles[i];
            if (h == 0xFFFFFFFFu) continue;
            const unsigned char* entry = entities + 12 * static_cast<std::size_t>(h & 0x1FFF); // +4 the entity, +8 its serial number
            if (*reinterpret_cast<const std::uint32_t*>(entry + 8) != h >> 13) continue;
            void* w = *reinterpret_cast<void* const*>(entry + 4);
            if (!w || *reinterpret_cast<const int*>(static_cast<unsigned char*>(w) + weapon_position) == no_position) continue;
            const unsigned char* info = weapon_info(w, nullptr);
            if (!info || _stricmp(reinterpret_cast<const char*>(info + info_classname), classname) != 0) continue;
            ammo_of(static_cast<unsigned char*>(player), w, info, out.clip, out.clip_size, out.reserve);
            return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out.clip = out.clip_size = out.reserve = -1;
        return false;
    }
}

bool read_selection(void* player, BLSE_WeaponSelection& out) {
    __try {
        auto* p = static_cast<unsigned char*>(player);
        void** vtable = *reinterpret_cast<void***>(p);
        out.open = hud_element && *(static_cast<unsigned char*>(hud_element) + hud_open) ? 1 : 0;
        out.clip = out.clip_size = out.reserve = -1;
        if (void* w = reinterpret_cast<ActiveWeaponFn>(vtable[slot_active_weapon])(player, nullptr)) {
            const unsigned char* info = weapon_info(w, nullptr);
            if (info) copy_name(out.active, sizeof(out.active), reinterpret_cast<const char*>(info + info_classname));
            ammo_of(p, w, info, out.clip, out.clip_size, out.reserve);
        }
        out.category = *reinterpret_cast<int*>(p + player_category);
        out.index = *reinterpret_cast<int*>(p + player_index);
        if (out.category < 1 || out.category > 6) return true;
        void* highlighted = reinterpret_cast<GetHighlightedFn>(vtable[slot_highlighted])(player, nullptr);
        for (int pos = 0; pos < max_positions && out.item_count < 8; ++pos) {
            void* w = reinterpret_cast<GetWeaponFn>(vtable[slot_get_weapon])(player, nullptr, out.category - 1, pos, 1);
            if (!w) continue;
            void** wv = *static_cast<void***>(w);
            if (!reinterpret_cast<ListedFn>(wv[slot_listed])(w, nullptr)) continue;
            const unsigned char* info = weapon_info(w, nullptr);
            if (!info) continue;
            copy_name(out.items[out.item_count], sizeof(out.items[0]), reinterpret_cast<const char*>(info + info_classname));
            if (w == highlighted) out.highlighted = out.item_count;
            ++out.item_count;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_discipline(void* player, char* name, std::size_t capacity, int& level) {
    __try {
        auto* p = static_cast<unsigned char*>(player);
        const int id = *reinterpret_cast<int*>(p + player_discipline);
        level = *reinterpret_cast<int*>(p + player_discipline_level);
        if (id < 0 || id == no_discipline) { level = 0; return true; }
        const int count = *reinterpret_cast<int*>(p + player_stat_count);
        void** lists = *reinterpret_cast<void***>(p + player_stat_lists);
        for (int i = 0; lists && i < count && i < 64; ++i) {
            auto* list = static_cast<unsigned char*>(lists[i]);
            if (!list || *reinterpret_cast<int*>(list + stat_list_kind) != stat_kind_disciplines) continue;
            char stat[64];
            if (!read_stat_name(list, id, stat)) return false;
            lower_stat_name(stat, name, capacity);
            return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_discipline_list_raw(void* player, BLSE_DisciplineList& out) {
    __try {
        auto* p = static_cast<unsigned char*>(player);
        const int cat = *reinterpret_cast<int*>(p + player_category);
        const bool is_open = hud_element && *(static_cast<unsigned char*>(hud_element) + hud_open) != 0;
        out.open = (is_open && cat == 0) ? 1 : 0;
        out.highlighted = *reinterpret_cast<int*>(p + player_index);
        out.count = 0;

        const int selected_id = *reinterpret_cast<int*>(p + player_discipline);
        const int list_count = *reinterpret_cast<int*>(p + player_stat_count);
        void** lists = *reinterpret_cast<void***>(p + player_stat_lists);
        unsigned char* disc_list = nullptr;
        for (int i = 0; lists && i < list_count && i < 64; ++i) {
            auto* list = static_cast<unsigned char*>(lists[i]);
            if (list && *reinterpret_cast<int*>(list + stat_list_kind) == stat_kind_disciplines) {
                disc_list = list;
                break;
            }
        }
        if (!disc_list) return false;
        const int* const* vals_ptr = *reinterpret_cast<const int* const**>(disc_list + stat_list_values);
        const int* vals = vals_ptr ? *vals_ptr : nullptr;
        if (!vals) return false;

        for (int slot = 0; slot < max_disc_slots && out.count < BLSE_DISCIPLINE_LIST_MAX; ++slot) {
            const int id = disc_order_table ? disc_order_table[slot] : slot;
            if (id < 0 || id >= max_disc_slots) continue;
            const int val = vals[id];
            if (val < 0 || val >= 15) continue; // 15 = 4-bit sentinel for unowned Discipline on client
            char stat[64] = {};
            if (!read_stat_name(disc_list, id, stat) || !stat[0]) continue;
            BLSE_DisciplineListEntry& e = out.entries[out.count++];
            lower_stat_name(stat, e.name, sizeof(e.name));
            e.level = val;
            e.usable = val > 0 ? 1 : 0;
            e.selected = (id == selected_id) ? 1 : 0;
            e.stat_id = id;
        }
        if (out.highlighted < 0 || out.highlighted >= out.count) out.highlighted = -1;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ================================================================ 0.8: split-link weapon selection bridge
bool weapon_split_wired = false;
bool world_weapon_watch_wanted = false;
bool world_weapon_watch_sent = false;
bool screen_weapon_watch = false;
bool has_mirrored_ws = false;
BLSE_WeaponSelection mirrored_ws = {};
bool has_mirrored_disc = false;
std::string mirrored_disc_name;
int mirrored_disc_level = 0;
bool has_mirrored_dl = false;
BLSE_DisciplineList mirrored_dl = {};
std::uint64_t last_sent_weapon_hash = 0;
bool last_sent_weapon_valid = false;

enum : std::uint8_t {
    wep_op_watch = 1,
    wep_op_state = 2,
    wep_op_hide_disc = 3,
};

void copy_wstr(const std::string& src, char* dst, std::size_t cap) {
    if (!dst || !cap) return;
    const std::size_t n = src.size() < cap - 1 ? src.size() : cap - 1;
    if (n) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

void request_weapon_watch() {
    if (split_role() != split_world) return;
    world_weapon_watch_wanted = true;
    if (!world_weapon_watch_sent && split_linked()) {
        LinkWriter w;
        w.u8(wep_op_watch);
        if (split_bridge_send("weapon", w)) world_weapon_watch_sent = true;
    }
}

void on_weapon_link_msg(LinkReader& r) {
    const std::uint8_t op = r.u8();
    if (!r.ok()) return;
    if (split_role() == split_screen) {
        if (op == wep_op_watch) {
            if (!r.at_end()) return;
            screen_weapon_watch = true;
            last_sent_weapon_valid = false;
            weapon_select_tick();
        } else if (op == wep_op_hide_disc) {
            const bool hide = r.u8() != 0;
            if (!r.at_end()) return;
            remote_hide_disc = hide;
            if (hide) install_paint_hook();
        }
    } else if (split_role() == split_world) {
        if (op == wep_op_state) {
            const bool have_ws = r.u8() != 0;
            BLSE_WeaponSelection ws = {};
            ws.struct_size = sizeof(ws);
            ws.highlighted = -1;
            if (have_ws) {
                ws.open = r.u8() ? 1 : 0;
                ws.category = r.i32();
                ws.index = r.i32();
                ws.highlighted = r.i32();
                const std::uint8_t ic = r.u8();
                if (ic > 8) return;
                ws.item_count = ic;
                for (std::uint8_t i = 0; i < ic && r.ok(); ++i) copy_wstr(r.str(), ws.items[i], sizeof(ws.items[i]));
                copy_wstr(r.str(), ws.active, sizeof(ws.active));
                ws.clip = r.i32();
                ws.clip_size = r.i32();
                ws.reserve = r.i32();
            }
            const bool have_disc = r.u8() != 0;
            std::string dname;
            int dlevel = 0;
            if (have_disc) {
                dname = r.str();
                dlevel = r.i32();
            }
            bool have_dl = false;
            BLSE_DisciplineList dl = {};
            dl.struct_size = sizeof(dl);
            dl.highlighted = -1;
            if (!r.at_end()) {
                have_dl = r.u8() != 0;
                if (have_dl) {
                    dl.open = r.u8() ? 1 : 0;
                    dl.highlighted = r.i32();
                    const std::uint8_t dc = r.u8();
                    if (dc > BLSE_DISCIPLINE_LIST_MAX) return;
                    dl.count = dc;
                    for (std::uint8_t i = 0; i < dc && r.ok(); ++i) {
                        copy_wstr(r.str(), dl.entries[i].name, sizeof(dl.entries[i].name));
                        dl.entries[i].level = r.i32();
                        dl.entries[i].usable = r.u8() ? 1 : 0;
                        dl.entries[i].selected = r.u8() ? 1 : 0;
                        dl.entries[i].stat_id = r.i32();
                    }
                }
            }
            if (!r.at_end()) return;
            has_mirrored_ws = have_ws;
            mirrored_ws = ws;
            has_mirrored_disc = have_disc;
            mirrored_disc_name = std::move(dname);
            mirrored_disc_level = dlevel;
            has_mirrored_dl = have_dl;
            mirrored_dl = dl;
        }
    }
}

void on_weapon_link_up() {
    if (split_role() == split_screen) {
        last_sent_weapon_valid = false;
    } else if (split_role() == split_world) {
        if (world_weapon_watch_wanted) {
            LinkWriter w;
            w.u8(wep_op_watch);
            world_weapon_watch_sent = split_bridge_send("weapon", w);
        }
        if (!disc_hide_owners.empty()) {
            LinkWriter w;
            w.u8(wep_op_hide_disc);
            w.u8(1u);
            split_bridge_send("weapon", w);
        }
    }
}

void on_weapon_link_down() {
    if (split_role() == split_screen) {
        screen_weapon_watch = false;
        remote_hide_disc = false;
        last_sent_weapon_valid = false;
    } else if (split_role() == split_world) {
        world_weapon_watch_sent = false;
        has_mirrored_ws = false;
        has_mirrored_disc = false;
        has_mirrored_dl = false;
        mirrored_disc_name.clear();
        mirrored_disc_level = 0;
        std::memset(&mirrored_ws, 0, sizeof(mirrored_ws));
        mirrored_ws.highlighted = -1;
        std::memset(&mirrored_dl, 0, sizeof(mirrored_dl));
        mirrored_dl.highlighted = -1;
    }
}
}

void init_weapon_select(void (*log)(const char*)) {
    log_fn = log;
    init_weapon_select_split();
}

void init_weapon_select_split() {
    if (weapon_split_wired) return;
    weapon_split_wired = true;
    split_bridge_on("weapon", on_weapon_link_msg);
    split_bridge_on_link(on_weapon_link_up, on_weapon_link_down);
}

void weapon_select_level_shutdown() {
    last_sent_weapon_valid = false;
    const bool had_disc_hide = !disc_hide_owners.empty();
    disc_hide_owners.clear();
    remote_hide_disc = false;
    if (split_role() == split_world) {
        if (had_disc_hide && split_linked()) {
            LinkWriter w;
            w.u8(wep_op_hide_disc);
            w.u8(0u);
            split_bridge_send("weapon", w);
        }
        has_mirrored_ws = false;
        has_mirrored_disc = false;
        has_mirrored_dl = false;
        mirrored_disc_name.clear();
        mirrored_disc_level = 0;
        std::memset(&mirrored_ws, 0, sizeof(mirrored_ws));
        mirrored_ws.highlighted = -1;
        std::memset(&mirrored_dl, 0, sizeof(mirrored_dl));
        mirrored_dl.highlighted = -1;
    } else if (had_disc_hide) {
        logf("weapon selection: the game's Available Disciplines list is shown again");
    }
}

void weapon_select_engine_restart() {
    // client.dll is loaded again on engine restart: forget cached pointers and re-verify the hook.
    client = nullptr;
    looked = false;
    paint = nullptr;
    player_global = nullptr;
    weapon_info = nullptr;
    carried_list = nullptr;
    client_entities = nullptr;
    disc_order_table = nullptr;
    hud_element = nullptr;
    hooked_in = nullptr;
    disc_hide_owners.clear();
    remote_hide_disc = false;
    // screen_weapon_watch stays: the world process asks once per link, and the link outlives this restart.
    world_weapon_watch_wanted = false;
    world_weapon_watch_sent = false;
    last_sent_weapon_valid = false;
    has_mirrored_ws = false;
    has_mirrored_disc = false;
    has_mirrored_dl = false;
    mirrored_disc_name.clear();
    mirrored_disc_level = 0;
    std::memset(&mirrored_ws, 0, sizeof(mirrored_ws));
    mirrored_ws.highlighted = -1;
    std::memset(&mirrored_dl, 0, sizeof(mirrored_dl));
    mirrored_dl.highlighted = -1;
}

void weapon_select_tick() {
    if (split_role() != split_screen || !screen_weapon_watch || !split_linked()) return;
    BLSE_WeaponSelection ws = {};
    ws.struct_size = sizeof(ws);
    const bool have_ws = read_weapon_selection(ws);
    char dname[64] = {};
    int dlevel = 0;
    const bool have_disc = read_selected_discipline(dname, sizeof(dname), dlevel);
    BLSE_DisciplineList dl = {};
    dl.struct_size = sizeof(dl);
    const bool have_dl = read_discipline_list(dl);
    LinkWriter w;
    w.u8(wep_op_state);
    w.u8(have_ws ? 1u : 0u);
    if (have_ws) {
        w.u8(ws.open ? 1u : 0u);
        w.i32(ws.category);
        w.i32(ws.index);
        w.i32(ws.highlighted);
        const int ic = ws.item_count < 0 ? 0 : (ws.item_count > 8 ? 8 : ws.item_count);
        w.u8(static_cast<std::uint8_t>(ic));
        for (int i = 0; i < ic; ++i) w.str(ws.items[i]);
        w.str(ws.active);
        w.i32(ws.clip);
        w.i32(ws.clip_size);
        w.i32(ws.reserve);
    }
    w.u8(have_disc ? 1u : 0u);
    if (have_disc) {
        w.str(dname);
        w.i32(dlevel);
    }
    w.u8(have_dl ? 1u : 0u);
    if (have_dl) {
        w.u8(dl.open ? 1u : 0u);
        w.i32(dl.highlighted);
        const int dc = dl.count < 0 ? 0 : (dl.count > BLSE_DISCIPLINE_LIST_MAX ? BLSE_DISCIPLINE_LIST_MAX : dl.count);
        w.u8(static_cast<std::uint8_t>(dc));
        for (int i = 0; i < dc; ++i) {
            w.str(dl.entries[i].name);
            w.i32(dl.entries[i].level);
            w.u8(dl.entries[i].usable ? 1u : 0u);
            w.u8(dl.entries[i].selected ? 1u : 0u);
            w.i32(dl.entries[i].stat_id);
        }
    }
    const std::uint64_t h = fnv1a_bytes(fnv1a_begin(), w.data().data(), w.data().size());
    if (last_sent_weapon_valid && h == last_sent_weapon_hash) return;
    if (split_bridge_send("weapon", w)) {
        last_sent_weapon_valid = true;
        last_sent_weapon_hash = h;
    }
}

bool set_discipline_list_hidden(Owner owner, bool hide) {
    if (hide && !level_running() && !(split_role() == split_world && world_level_running())) return false;
    const bool was = !disc_hide_owners.empty();
    auto it = disc_hide_owners.end();
    for (auto p = disc_hide_owners.begin(); p != disc_hide_owners.end(); ++p) {
        if (*p == owner) { it = p; break; }
    }
    if (hide) {
        if (split_role() != split_world && !install_paint_hook()) return false;
        if (it == disc_hide_owners.end()) disc_hide_owners.push_back(owner);
    } else if (it != disc_hide_owners.end()) {
        disc_hide_owners.erase(it);
    }
    const bool now = !disc_hide_owners.empty();
    if (split_role() == split_world && now != was && split_linked()) {
        LinkWriter w;
        w.u8(wep_op_hide_disc);
        w.u8(now ? 1u : 0u);
        split_bridge_send("weapon", w);
    } else if (split_role() != split_world && now != was) {
        logf(now ? "weapon selection: the game's Available Disciplines list is hidden (a HUD replacement draws its own)"
                 : "weapon selection: the game's Available Disciplines list is shown again");
    }
    return true;
}

void discipline_list_remove_owner(Owner owner) {
    const bool was = !disc_hide_owners.empty();
    for (auto p = disc_hide_owners.begin(); p != disc_hide_owners.end(); ++p) {
        if (*p == owner) { disc_hide_owners.erase(p); break; }
    }
    const bool now = !disc_hide_owners.empty();
    if (split_role() == split_world && now != was && split_linked()) {
        LinkWriter w;
        w.u8(wep_op_hide_disc);
        w.u8(0u);
        split_bridge_send("weapon", w);
    } else if (split_role() != split_world && was && !now) {
        logf("weapon selection: the game's Available Disciplines list is shown again");
    }
}

bool discipline_list_hidden() {
    return !disc_hide_owners.empty() || (split_role() == split_screen && remote_hide_disc);
}

bool read_discipline_list(BLSE_DisciplineList& out) {
    const uint32_t size = out.struct_size;
    std::memset(&out, 0, sizeof(out));
    out.struct_size = size;
    out.highlighted = -1;
    if (split_role() == split_world) {
        if (!split_linked() || !world_level_running()) return false;
        request_weapon_watch();
        if (!has_mirrored_dl) return false;
        out = mirrored_dl;
        out.struct_size = size;
        return true;
    }
    if (!level_running() || !find_client()) return false;
    install_paint_hook();
    void* player = local_player();
    if (!player) return false;
    return read_discipline_list_raw(player, out);
}

void set_weapon_list_hidden(bool hide) {
    if (hide == hide_lists) {
        if (hide) install_paint_hook(); // client.dll may have loaded again
        return;
    }
    hide_lists = hide;
    if (hide && !install_paint_hook()) hide_lists = false;
    else logf(hide ? "weapon selection: the game's weapon lists are hidden (a HUD replacement draws its own)"
                   : "weapon selection: the game's weapon lists are shown again");
}

bool read_weapon_ammo(const char* classname, BLSE_WeaponAmmo& out) {
    out.clip = out.clip_size = out.reserve = -1;
    if (!classname || !classname[0] || split_role() == split_world || !level_running() || !find_client() || !carried_list || !client_entities)
        return false;
    void* player = local_player();
    return player && read_carried(player, classname, out);
}

bool read_weapon_selection(BLSE_WeaponSelection& out) {
    const uint32_t size = out.struct_size;
    std::memset(&out, 0, sizeof(out));
    out.struct_size = size;
    out.highlighted = -1;
    if (split_role() == split_world) {
        if (!split_linked() || !world_level_running()) return false;
        request_weapon_watch();
        if (!has_mirrored_ws) return false;
        out = mirrored_ws;
        out.struct_size = size;
        return true;
    }
    if (!level_running() || !find_client()) return false;
    install_paint_hook(); // the open flag is read from the list's HUD element, seen at its paint
    void* player = local_player();
    if (!player) return false;
    return read_selection(player, out);
}

bool read_selected_discipline(char* name, std::size_t capacity, int& level) {
    if (name && capacity) name[0] = 0;
    level = 0;
    if (!name || !capacity) return false;
    if (split_role() == split_world) {
        if (!split_linked() || !world_level_running()) return false;
        request_weapon_watch();
        if (!has_mirrored_disc) return false;
        copy_wstr(mirrored_disc_name, name, capacity);
        level = mirrored_disc_level;
        return true;
    }
    if (!level_running() || !find_client()) return false;
    void* player = local_player();
    if (!player) return false;
    return read_discipline(player, name, capacity, level);
}
}
