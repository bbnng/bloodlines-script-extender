#ifndef BLSE_ENTITY_OUTPUTS_H
#define BLSE_ENTITY_OUTPUTS_H
// blse.entity_output: published whenever a game entity fires an output (OnDeath, OnTrigger,
// OnOpen, OnDialogEnd, OnPlayerTookDamage, ... about 250 kinds in Bloodlines).
//
// Every output goes through CBaseEntityOutput::FireOutput in vampire.dll, which BLSE detours.
// The function's address and the entity layout are build-specific, so this is enabled only for
// recognized build profiles, after checking the function's entry bytes. The output's name comes
// from the entity's data description (GetDataDescMap), the same table the game uses for map files.
#include "message_bus.h"
#include <windows.h>
#include <cstddef>
#include <string>
namespace blse {
// Build-specific facts.
struct EntityLayout {
    const char* profile;          // build profile ID
    std::size_t fire_output_rva;  // CBaseEntityOutput::FireOutput(variant_t, activator, caller, float)
    unsigned char prologue[6];    // its first instructions (relocated into the trampoline)
    int datadesc_slot;            // CBaseEntity vtable slot of GetDataDescMap()
    std::size_t classname_offset; // string_t m_iClassname
    std::size_t name_offset;      // string_t m_iName (targetname)
};
const EntityLayout* entity_layout_for(const char* build_profile);

struct EntityOutputsResult { bool installed; const char* reason; };
EntityOutputsResult install_entity_outputs(HMODULE vampire_dll, const char* build_profile, MessageBus& bus,
                                           DWORD main_thread, void (*log)(const char*));

// Exposed for tests. Finds the external name ("OnDeath") of the output field at `output` inside
// `entity` by walking its data description maps; nullptr if unknown. Faults are contained.
const char* find_output_name(const void* entity, const void* output, const EntityLayout& layout,
                             const void* code_begin, const void* code_end);
// Copies the game string_t at entity+offset (or "" for a null entity/string) into out; faults contained.
void read_entity_string(const void* entity, std::size_t offset, char (&out)[128]);
// Payload: output NUL caller_class NUL caller_name NUL activator_class NUL activator_name.
std::string output_payload(const char* output, const void* caller, const void* activator, const EntityLayout& layout);
}
#endif
