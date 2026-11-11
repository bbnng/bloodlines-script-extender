#ifndef BLSE_ENTITY_EVENTS_H
#define BLSE_ENTITY_EVENTS_H
// Entities appearing and disappearing while a level runs (vampire.dll, build-specific, entry bytes
// checked):
//   CBaseEntity::PostConstructor(classname) -> noted; blse.entity_spawned at the end of the frame,
//                                              when the entity is set up (name, keyvalues)
//   CBaseEntity::UpdateOnRemove()           -> blse.entity_removed, before the entity is destroyed
// Entities created while a level loads, and removed while it shuts down, are not reported.
#include "message_bus.h"
#include <windows.h>
#include <cstdint>
namespace blse {
struct EntityEventsResult { bool installed; const char* reason; };
EntityEventsResult install_entity_events(HMODULE vampire_dll, const char* build_profile, MessageBus& bus, DWORD main_thread,
                                         void (*log)(const char*));
// Publishes the entities noted since the last call (call at safe points on the main thread).
void flush_spawned_entities();
}
#endif
