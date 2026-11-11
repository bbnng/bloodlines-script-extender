#ifndef BLSE_JSON_FILES_H
#define BLSE_JSON_FILES_H
// JSON data files for mods (b0.5.40): Bin\loader\blse\data\<name>.json,
// shared by every save, read and written whole or one value at a time by a path. The game's Python
// (2.1) has no json module, so BLSE parses and writes JSON itself.
//
// Paths: "" is the whole document; "a.b" a member of a member; "list[2]" an element; "[0].name".
// Keys in paths may not contain '.', '[' or ']'. Setting a path makes the objects on the way;
// setting index == size appends to an array.
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
namespace blse {
struct Json {
    enum Type { null, boolean, integer, number, string, array, object } type = null;
    bool b = false;
    std::int64_t i = 0;
    double d = 0.0;
    std::string s;                                     // UTF-8
    std::vector<Json> items;                           // array
    std::vector<std::pair<std::string, Json>> members; // object, in file order

    static Json make(Type t) { Json j; j.type = t; return j; }
    const Json* member(const std::string& key) const;
    Json* member(const std::string& key);
};
// Parses JSON text (UTF-8, a BOM allowed). False with `error` ("line 3: expected ':'") if it is not
// valid or nests deeper than 160 (a value up to 64 deep, set at a path up to 64 deep, reads back).
bool json_parse(const std::string& text, Json& out, std::string& error);
// How deep a value nests (a number or string 0, [] 1, [[1]] 2). Values mods store are up to 64 deep.
int json_depth(const Json& value);
constexpr int json_max_value_depth = 64;
// Indented by 2 spaces (pretty) or on one line.
std::string json_dump(const Json& value, bool pretty);

// Paths (see above). get: null if there is no such value. set: false if the path is invalid or
// crosses a value that is not an object or array. remove: false if there was nothing.
bool json_path_valid(const std::string& path);
const Json* json_path_get(const Json& root, const std::string& path);
bool json_path_set(Json& root, const std::string& path, const Json& value);
bool json_path_remove(Json& root, const std::string& path);

// Files under the data folder: names of 1-200 characters, folders separated by '/', each part of
// A-Z a-z 0-9 _ - . and not starting with '.' (".json" is added).
void set_json_folder(const std::wstring& folder);
bool valid_json_name(const char* name);
enum class JsonRead { ok, missing, invalid, bad_name };
JsonRead json_read_file(const char* name, Json& out, std::string& error);
bool json_write_file(const char* name, const Json& value, bool pretty);
// The names (without ".json") of the files in a folder of the data folder ("" the top), sorted.
bool json_list_files(const char* folder, std::vector<std::string>& out);
}
#endif
