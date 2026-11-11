#ifndef BLSE_SAVE_STORE_H
#define BLSE_SAVE_STORE_H
// Key/value data that is saved with the game.
//
// The game keeps script globals (`__main__.G`, used by every Python mod including the
// Unofficial Patch) in a dict that it pickles into each save game and restores on load
// (vampire.dll). GameSaveStore keeps BLSE's values in that dict as
// G.blse_data = {key: string}, so they are saved, loaded and cleared on a new game exactly like
// the game's own variables, without touching the save format.
#include "python_api.h"
#include <cstddef>
#include <string>
#include <vector>
namespace blse {
constexpr std::size_t max_save_value = 1u << 20; // per value; keeps save games reasonable

// Keys follow the topic rules (1..128 bytes); the "blse." prefix is reserved.
bool valid_save_key(const char* key);
// Whether a key, pickled as one line of G, can be read back by the game's own reader (so a save
// loads without BLSE): at most 117 printable characters (quotes, backslashes and control bytes
// count more). Values are split instead (split_for_pickle).
bool save_key_fits_line(const char* key);

class SaveStore {
public:
    virtual ~SaveStore() = default;
    // Stores a copy of the bytes; data == nullptr with size 0 removes the key. False on failure.
    virtual bool set(const char* key, const void* data, std::size_t size) = 0;
    // True if the key exists; `out` receives the value.
    virtual bool get(const char* key, std::string& out) = 0;
    // BLSE's own entries under the reserved "blse." prefix (record versions, the session marker).
    virtual bool set_reserved(const char*, const void*, std::size_t) { return false; }
    virtual bool get_reserved(const char*, std::string&) { return false; }
};

// The reserved key that holds the version of `key`'s record ("blse.ver/<key>"); empty if too long.
std::string version_key(const char* key);
// Session marker (b0.5.25): present in the game's script globals from the first level of a game on.
// A level start without it (and not from a save) is a new game.
constexpr const char* session_key = "blse.session";

// Must be used on the game's main thread with the interpreter initialized. Operations fail
// (return false) while G does not exist yet, if G.blse_data holds something other than a
// dict, or while a Python exception is pending (it is never cleared or replaced).
// The game writes G into saves (and a level's state at a transition) with cPickle's text format,
// one line per string, and reads it back with its own readline (PyIRestore, vampire.dll rva
// 0x19bc80), which keeps only the first 128 characters of a longer line and writes past its
// buffer from 256 on: a G string longer than about 125 characters (quoted) breaks the next load or
// transition (cPickle.UnpicklingError, then a crash at the next use of G).
// So BLSE stores a longer value as a list of short strings (b0.5.40), which load joins again, and
// replaces the game's readline with one without the limit (install_pickle_line_fix): always on, part of
// BLSE's save system (save integrity), not a switchable game fix (b0.5.49). Mods that write G directly
// are protected too; a game fixes mod must not patch the same pointer.
bool install_pickle_line_fix(void* vampire_dll, const char* build_profile, const py::Api& api);
// Exposed for tests: how a value is split for G (empty: it is stored as one string).
std::vector<std::string> split_for_pickle(const std::string& value);

class GameSaveStore final : public SaveStore {
public:
    explicit GameSaveStore(const py::Api& api) : py_(api) {}
    bool set(const char* key, const void* data, std::size_t size) override;
    bool get(const char* key, std::string& out) override;
    bool set_reserved(const char* key, const void* data, std::size_t size) override;
    bool get_reserved(const char* key, std::string& out) override;
private:
    bool store(const char* key, const void* data, std::size_t size);
    bool load(const char* key, std::string& out);
    enum class Dict { found, absent, error };
    // On `found`, *dict is a new reference to G.blse_data. With `create`, a missing one is made.
    Dict open(bool create, py::Object** dict);
    const py::Api& py_;
};
}
#endif
