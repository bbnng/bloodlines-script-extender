#include "game_entities.h"
#include "entity_outputs.h"
#include "split_link.h"
#include <windows.h>
#include <cstring>
namespace blse {
namespace {
const std::uintptr_t* list_global = nullptr;

const unsigned char* list_base() {
    if (!list_global || (split_role() == split_screen && split_linked())) return nullptr;
    __try { return reinterpret_cast<const unsigned char*>(*list_global); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

const void* entry_entity(const unsigned char* list, int index, bool check_serial, std::uint32_t serial) {
    __try {
        const unsigned char* entry = list + 4 + 12 * index;
        if (check_serial && *reinterpret_cast<const std::uint32_t*>(entry + 4) != serial) return nullptr;
        return *reinterpret_cast<const void* const*>(entry);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
}

void set_entity_list(const std::uintptr_t* global) { list_global = global; }

bool init_game_entities(void* vampire, const char* profile) {
    // Profile vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd: the global at 0x10566458 (preferred base 0x10000000).
    if (!vampire || !profile || std::strcmp(profile, "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd")) { list_global = nullptr; return false; }
    list_global = reinterpret_cast<const std::uintptr_t*>(reinterpret_cast<std::uintptr_t>(vampire) + (0x10566458 - 0x10000000));
    return true;
}

const void* entity_from_handle(std::uint32_t handle) {
    if (handle == 0xFFFFFFFFu) return nullptr;
    const unsigned char* list = list_base();
    return list ? entry_entity(list, static_cast<int>(handle & 0x1fff), true, handle >> 13) : nullptr;
}

const void* entity_by_index(int index) {
    if (index < 0 || index >= max_entities) return nullptr;
    const unsigned char* list = list_base();
    return list ? entry_entity(list, index, false, 0) : nullptr;
}

namespace {
int scan_non_null_raw(const unsigned char* list, int start, int end, const void** out, int capacity) {
    int count = 0;
    __try {
        const unsigned char* entry = list + 4 + static_cast<std::size_t>(start) * 12;
        for (int i = start; i < end && count < capacity; ++i, entry += 12) {
            const void* e = *reinterpret_cast<const void* const*>(entry);
            if (e) out[count++] = e;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return count;
}
}

int list_non_null_entities(int start, int end, const void** out, int capacity) {
    if (!out || capacity <= 0) return 0;
    if (start < 0) start = 0;
    if (end > max_entities) end = max_entities;
    if (start >= end) return 0;
    const unsigned char* list = list_base();
    return list ? scan_non_null_raw(list, start, end, out, capacity) : 0;
}

std::string entity_classname(const void* entity) {
    char text[128] = "";
    if (entity) read_entity_string(entity, 0x11c, text);
    return text;
}

std::string entity_name(const void* entity) {
    char text[128] = "";
    if (entity) read_entity_string(entity, 0x26c, text);
    return text;
}

std::string player_character_name() {
    // CBasePlayer::pl (+0x2068) + CPlayerState::netname (+0x10) = +0x2078 (FIELD_STRING).
    // (CVampirePlayer::m_sPlayerName at +0x1c54 holds a dangling Cmd_Argv pointer from vplayername.)
    const void* player = entity_by_index(1);
    char text[128] = "";
    if (player && is_character(player)) read_entity_string(player, 0x2078, text);
    return text;
}

const void* find_entity_by_name(const char* name, bool characters_only) {
    if (!name || !*name) return nullptr;
    const unsigned char* list = list_base();
    if (!list) return nullptr;
    for (int i = 0; i < max_entities; ++i) {
        const void* e = entry_entity(list, i, false, 0);
        if (!e) continue;
        char text[128] = "";
        read_entity_string(e, 0x26c, text);
        if (text[0] && !_stricmp(text, name) && (!characters_only || is_character(e))) return e;
    }
    return nullptr;
}

std::uint32_t entity_handle(const void* entity) {
    if (!entity) return 0xFFFFFFFFu;
    typedef const std::uint32_t* (__fastcall* GetHandleFn)(const void*, void*);
    __try {
        const auto get = reinterpret_cast<GetHandleFn>((*static_cast<void* const* const*>(entity))[1]);
        const std::uint32_t* handle = get(entity, nullptr);
        return handle ? *handle : 0xFFFFFFFFu;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0xFFFFFFFFu;
    }
}

bool is_character(const void* entity) {
    const std::uint32_t handle = entity_handle(entity);
    if (handle == 0xFFFFFFFFu) return false;
    const std::uint32_t index = handle & 0x1fff;
    __try {
        const auto* manager = static_cast<const unsigned char*>(entity) + stat_manager_offset;
        if (*reinterpret_cast<const std::uint32_t*>(manager + 0x1c) != index || *reinterpret_cast<const int*>(manager + 0x14) != 4) return false;
        const auto* const* lists = *reinterpret_cast<const unsigned char* const* const*>(manager + 0x18);
        for (int i = 0; i < 4; ++i)
            if (!lists[i] || *reinterpret_cast<const unsigned char* const*>(lists[i]) != manager) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const void* stat_list_owner(const void* list, int index) {
    const void* owner = entity_by_index(index);
    if (!list || !is_character(owner)) return nullptr;
    __try {
        const auto* manager = static_cast<const unsigned char*>(owner) + stat_manager_offset;
        return *static_cast<const unsigned char* const*>(list) == manager ? owner : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
namespace {
InventoryOverflowReader g_overflow_reader = nullptr;
int g_active_inventory_slots = inventory_slots;

bool read_inline_handles(const void* character, std::uint32_t* handles, int count) {
    __try {
        std::memcpy(handles, static_cast<const unsigned char*>(character) + inventory_offset,
                    static_cast<std::size_t>(count) * sizeof(std::uint32_t));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}
}

void set_inventory_overflow_reader(InventoryOverflowReader reader, int total_slots) {
    g_overflow_reader = reader;
    g_active_inventory_slots = (reader && total_slots > inventory_slots) ? total_slots : inventory_slots;
}

int active_inventory_slots() { return g_active_inventory_slots; }

bool read_inventory_handles(const void* character, std::vector<std::uint32_t>& out) {
    out.clear();
    if (!character) return false;
    if (g_overflow_reader) return g_overflow_reader(character, out);
    out.resize(inventory_slots, 0xFFFFFFFFu);
    return read_inline_handles(character, out.data(), inventory_slots);
}

int inventory_slot(const void* character, const void* item) {
    std::vector<std::uint32_t> handles;
    if (!item || !is_character(character) || !read_inventory_handles(character, handles)) return -1;
    for (int slot = 0; slot < static_cast<int>(handles.size()); ++slot)
        if (handles[static_cast<std::size_t>(slot)] != 0xFFFFFFFFu &&
            entity_from_handle(handles[static_cast<std::size_t>(slot)]) == item) return slot;
    return -1;
}

bool read_inventory(const void* character, std::vector<InventoryItem>& out) {
    out.clear();
    if (!is_character(character)) return false;
    std::vector<std::uint32_t> handles;
    if (!read_inventory_handles(character, handles)) return false;
    for (int slot = 0; slot < static_cast<int>(handles.size()); ++slot) {
        const std::uint32_t h = handles[static_cast<std::size_t>(slot)];
        if (h == 0xFFFFFFFFu) continue;
        const void* item = entity_from_handle(h);
        if (!item) continue;
        out.push_back({slot, entity_classname(item), entity_name(item)});
    }
    return true;
}
}
