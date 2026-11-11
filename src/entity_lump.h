#ifndef BLSE_ENTITY_LUMP_H
#define BLSE_ENTITY_LUMP_H
// A map's entity text (the .bsp entity lump the server parses at a fresh map load) and patches to
// it in the format of Source's Stripper:Source, so several mods can change one map without
// replacing its .bsp. Pure code, tested offline.
//
// Entity text: { "key" "value" ... } blocks; keys repeat (outputs: "OnTrigger" several times).
//
// Patch file (<mod>/blse/maps/<map>.txt), sections in any order and number, applied in order:
//   filter:   { "classname" "npc_vhuman" "targetname" "bum1" }    removes the entities that match
//   add:      { "classname" "prop_dynamic" "origin" "0 0 0" ... } adds an entity
//   modify:
//   {
//       match:   { "targetname" "door_1" }          which entities (all pairs must match)
//       replace: { "spawnflags" "0" }               sets keys the entity already has
//       delete:  { "OnOpen" "relay_1,Trigger,,0,-1" } removes these pairs
//       insert:  { "OnOpen" "relay_2,Trigger,,0,-1" } adds pairs
//   }
// "remove:" is accepted for "filter:". A label may be followed by several { } blocks. Values
// compare case-insensitively; '*' and '?' are wildcards (Stripper's /regex/ is not supported).
// Comments: lines starting with "//", ";" or "#".
#include <string>
#include <utility>
#include <vector>
namespace blse {
typedef std::vector<std::pair<std::string, std::string>> EntityKeys;

bool parse_entity_text(const std::string& text, std::vector<EntityKeys>& out, std::string* error = nullptr);
std::string format_entity_text(const std::vector<EntityKeys>& entities);
// The first value of `key` (case-insensitive), or null.
const std::string* entity_value(const EntityKeys& e, const char* key);

struct EntityPatch {
    enum Kind { filter, add, modify } kind = filter;
    EntityKeys match;                         // filter, modify
    EntityKeys keys;                          // add
    EntityKeys replace, remove_pairs, insert; // modify
};
bool parse_entity_patches(const std::string& text, std::vector<EntityPatch>& out, std::string* error = nullptr);

struct EntityPatchCount { unsigned removed = 0, added = 0, modified = 0; };
EntityPatchCount apply_entity_patches(std::vector<EntityKeys>& entities, const std::vector<EntityPatch>& patches);

// Glob match: '*' any run, '?' one character, case-insensitive.
bool wildcard_match(const char* pattern, const char* text);
}
#endif
