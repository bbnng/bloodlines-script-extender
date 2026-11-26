#ifndef BLSE_ITEM_CLASSES_H
#define BLSE_ITEM_CLASSES_H
// New item classes from mods (docs/python/items.md).
//
// Every entity class of vampire.dll is an exported function named after the class; the game's
// CreateEntityByName (rva 0x136580) is GetProcAddress(vampire.dll, name) and fails for any other
// name. An item's data (names, models, pictures, stats, ammunition, sounds) is read from
// vdata/items/<classname>.txt by the entity's classname. So a new class name that is created as an
// existing item's C++ class gets the existing item's behavior and its own file's data.
//
// BLSE registers `new class -> template class` and, with the first registration, hooks:
//   - vampire.dll's CreateEntityByName: a registered name is created the way the template's export
//     does it (the game's allocator, the template's constructor and vtable, PostConstructor with the
//     NEW name, which sets m_iClassname +0x11c and makes the edict). Every way the game makes
//     entities goes through it: maps, give/GiveItem, merchants, spawning, loading saves.
//   - client.dll's C_BaseEntity::GetClassname (rva 0xa28b0): the client names an entity after its
//     own C++ class; for a client entity whose server entity (same index; one process in single
//     player) has a registered classname, the hook returns that name, so the client reads the new
//     file too (view model, HUD and inventory pictures).
//
// Templates: item exports whose create function has the common shape (184 of the 202 items; the 18
// others are listed in docs/python/items.md: containers, item_g_keyring, item_w_remington_m_700, ...).
#include "message_bus.h"
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
struct ItemClassRegistration {
    Owner owner = 0;
    std::string classname;  // lower case
    std::string template_class;
    std::string who;        // "mod <folder>", "python", the plugin's name
};

// vampire.dll's CreateEntityByName is checked (bytes) on the supported build; nothing is installed
// until a class is registered. Registrations made before are checked then. Again after restarts.
bool init_item_classes(HMODULE vampire_dll, const char* build_profile, DWORD main_thread, void (*log)(const char*));
// client.dll's GetClassname is checked and, if classes are registered, hooked (once client.dll is loaded).
void init_item_classes_client(HMODULE client_dll);
bool item_classes_available();
// Reads <mod>/blse/items.txt of every enabled mod folder, in load order (once).
void item_classes_read_mod_files(void (*log)(const char*));
// 1 registered, 0 invalid (names, a template BLSE cannot copy, a class the game has), -1 not
// available on this game build. `error` says why for 0. The same class again: the later
// registration wins (logged when the template differs).
int add_item_class(Owner owner, const char* classname, const char* template_class, const char* who, std::string* error = nullptr);
void item_classes_remove_owner(Owner owner);
std::vector<ItemClassRegistration> item_class_registrations();
// The template of a registered class ("" if none).
std::string item_class_template(const char* classname);
// "classname<TAB>template<TAB>who<TAB>created" lines (created: entities made this session).
std::string item_classes_report();
// Console `item_classes`.
void item_classes_console(void (*print)(const char*));
// 0.7.2: split bridge notifications for removed entities and level shutdown.
void item_classes_entity_removed(std::uint32_t handle, const char* classname);
void item_classes_level_shutdown();

// --- pure parts (tests) ---
// A new item class name: 6-63 characters of a-z 0-9 _, starting with "item_" (case is folded).
bool valid_item_class_name(const char* name, std::string& lowered);
// The template's create function, as the game's exports have it:
//   push esi; push <size>; call <new>; mov esi,eax; add esp,4; test esi,esi; je +n; mov ecx,esi;
//   call <ctor>; mov dword [esi],<vtable>; mov eax,[esi]; push <name>; mov ecx,esi;
//   call [eax+1A8h]; mov eax,esi; pop esi; ret
// `at` is the code's address (for the relative calls). False if the bytes differ.
struct CreateShape { std::uint32_t size = 0; std::uintptr_t allocator = 0, constructor = 0, vtable = 0, name = 0; };
constexpr std::size_t create_code_size = 52;
bool parse_create_function(const unsigned char* code, std::size_t n, std::uintptr_t at, CreateShape& out);
// Parses blse/items.txt: "<new class> <template class>" per line ('#' or '//' comments). Bad lines
// go to `errors` ("line N: why").
struct ItemClassLine { std::string classname, template_class; };
std::vector<ItemClassLine> parse_item_class_list(const std::string& text, std::vector<std::string>& errors);
// The game class behind `template_class`: while it is a registered class, its template (at most 8
// steps; a loop ends on a registered name, which then cannot be resolved).
std::string final_item_template(const std::vector<ItemClassRegistration>& registered, std::string template_class);

// Split mode: the game window's classnames for entities of new item classes (tested in unit_tests).
class RemoteItemClasses {
public:
    void set(int index, const std::string& classname);
    void remove(int index);
    void clear();
    const char* get(int index) const;
    std::size_t size() const;
private:
    const char* intern_locked(const std::string& name);
    mutable std::vector<std::pair<int, const char*>> entries_;
    std::vector<const char*> pool_; // lasting strdup copies: safe to return after unlock/clear
};
const char* resolve_client_item_classname(int role, bool linked, const char* remote_name, const char* local_server_name);
#ifdef BLSE_OFFLINE_TESTS
void item_classes_ensure_split_for_tests();
void item_classes_reader_for_tests(const void* payload, std::size_t size);
const char* item_classes_remote_get_for_tests(int index);
#endif
}
#endif
