#ifndef BLSE_SHARED_DB_H
#define BLSE_SHARED_DB_H
// A database shared by every mod and saved with the game (b0.5.42):
// one JSON document in BLSE's save data (G.blse_data["blse.db"]), read and changed by path
// ("mymod.settings.speed", "mymod.list[2]"). Python mods and plugins see the same data, so they can
// exchange structured information; it is saved, loaded and cleared on a new game with the game's
// script globals. Main thread. Paths as for JSON files (json_files.h); start them with your mod's name.
#include "json_files.h"
#include <string>
#include <vector>
namespace blse {
class SaveStore;
void set_shared_db_store(SaveStore* store, unsigned long main_thread);
// The value at `path` ("" the whole database); false if there is none (or no save data yet).
bool db_get(const std::string& path, Json& out);
// Sets the value at `path` (making the objects on the way), or removes it (null). False if the path
// crosses a value that is not an object or list, or the database would grow past 1 MB.
bool db_set(const std::string& path, const Json* value);
// The keys of the object at `path` ("" the top), in order; false if it is not an object.
bool db_keys(const std::string& path, std::vector<std::string>& out);
}
#endif
