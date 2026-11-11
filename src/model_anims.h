#ifndef BLSE_MODEL_ANIMS_H
#define BLSE_MODEL_ANIMS_H
// Animations attached to models at run time (docs/python/animation.md).
//
// VTMB models already take their animations from included models (studiohdr +0x194 count, +0x198
// offset, 0x74-byte entries). The engine links them once per model load. BLSE hooks engine.dll's
// Mod_LoadStudioModel (rva 0xa3c90, cdecl (model_t*, file buffer, bool)); for a model with
// registrations it hands the original a grown copy of the file: extra include entries appended at
// the END of the model's include list (every original sequence keeps its number), and in replace
// mode the original same-named sequences renamed "<name>@orig" (activity none, weight 0) in the
// file that defines them. The engine's own linker then loads the mod's file through the search
// paths (mod folders included), maps bones by name and numbers the sequences.
//
// Targets: a model path ("models/.../x.mdl"; case and '/' or '\' do not matter). A model that other
// models include (seen as an include in this session, or under models/character/shared/) is a
// shared target: every model whose DIRECT includes contain it gets the animation file appended, the
// shared file itself never does (numbers inside the trees stay). Any other target gets it itself.
// Replace: the anim file's own sequence names are hidden in the target (an exact target: its own
// sequences only) or, for a shared target, in the target and every model in its include tree (read
// from the files). A top-level model whose tree uses a file where names are hidden gets the
// replacer appended too (e.g. the player's model reaching a shared file by another path), so no
// model loses a name without getting its replacement. Two replacers of one name: the later
// registration wins (its include comes first).
//
// The hook is installed with the first registration (nothing when no mod uses it). Registrations
// apply to models loaded afterwards; a model already loaded gets them at its next load.
#include "message_bus.h"
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>
namespace blse {
constexpr unsigned model_anims_replace = 1; // BLSE_ANIMS_REPLACE

struct ModelAnimRegistration {
    Owner owner = 0;
    std::string target;   // normalized ("models/...mdl", lower case, '/')
    std::string file;     // normalized
    bool replace = false;
    std::string who;      // for logs: "mod <folder>", "python", the plugin's name
    unsigned order = 0;   // registration order (later wins between replacers)
};

// engine.dll's Mod_LoadStudioModel is checked (bytes) on the supported build; nothing is installed.
// Then registrations already made install the hook. `log` is BLSE's log. Again after engine restarts.
bool init_model_anims(HMODULE engine_dll, const char* build_profile, DWORD main_thread, void (*log)(const char*));
bool model_anims_available();
// Reads <mod>/blse/animations.txt of every enabled mod folder, in load order (once).
void model_anims_read_mod_files(void (*log)(const char*));
// 1 registered, 0 invalid paths, -1 not available on this game build. `who` names the source in logs.
int add_model_animations(Owner owner, const char* target, const char* anim_file, unsigned flags, const char* who);
void model_anims_remove_owner(Owner owner);
std::vector<ModelAnimRegistration> model_anim_registrations();
// For blse_debug: models seen by the hook and model files read (both kept for the session).
void model_anims_counts(std::size_t& models_seen, std::size_t& files_read);
// What was applied to each model loaded since the hook went in: "model\tfile" lines (added
// includes) and "model\t-<name>" lines (hidden sequences), only models whose path contains
// `filter` (all for null or ""). Registrations first: "registered\ttarget\tfile\tadd|replace\twho".
std::string model_anims_report(const char* filter);
// Console `anim_models [text]`.
void model_anims_console(void (*print)(const char*), const char* filter);

// --- pure parts (tests) ---
// "Models\Character\X.MDL" -> "models/character/x.mdl"; a path without "models/" gets it. False
// for empty, absolute, ".." or non-.mdl paths.
bool normalize_model_path(const char* path, std::string& out);
bool is_shared_folder(const std::string& normalized); // under models/character/shared/
// The direct include paths of a studio file (normalized; unreadable entries skipped).
bool studio_includes(const unsigned char* file, std::size_t size, std::vector<std::string>& out);
// Its own sequence names (as spelled).
bool studio_sequence_names(const unsigned char* file, std::size_t size, std::vector<std::string>& out);
// Builds the grown copy: `add` include paths appended after the model's own entries (old entries'
// offsets rebased; new entries +8 0x7fffffff, +0xc 0, +0x14..+0x73 0xff, a bone table of
// numbones * 0x38 bytes), own sequences named in `hide` (lower case) renamed "<name>@orig" with no
// activity (+4 ""; +0xc -1) and weight 0 (+0x10). +0x194/+0x198/+0x8c updated, checksum kept.
// False (with `error`) if the file does not look like a version 2531 model.
bool rewrite_studio_file(const unsigned char* file, std::size_t size, const std::vector<std::string>& add, const std::set<std::string>& hide,
                         std::vector<unsigned char>& out, std::vector<std::string>* hidden, std::string* error);
// Which registrations apply to a model: those whose target is the model (unless the model is an
// include itself) or one of its direct includes (shared targets). Order: replacers latest first,
// then the others in registration order; a file the model already includes, or the model itself,
// is skipped; each file once.
// `also`: registrations (by order) that apply to this model whatever their target (replacers whose
// hidden originals this model's tree uses).
std::vector<const ModelAnimRegistration*> plan_model_includes(const std::string& model, const std::vector<std::string>& includes, bool model_is_include,
                                                                const std::vector<ModelAnimRegistration>& regs, const std::set<unsigned>& also = {});
// Every model reachable from `roots` through include tables (the roots too), at most `limit`.
// `includes_of` returns a model's direct includes, or null if unknown.
typedef std::function<const std::vector<std::string>*(const std::string&)> IncludesOf;
std::set<std::string> include_closure(const std::vector<std::string>& roots, const IncludesOf& includes_of, std::size_t limit = 512);
// Parses blse/animations.txt: "<target> <animation file> [replace]" per line ('#' or '//' comments,
// "quoted paths" for spaces). Bad lines go to `errors` ("line N: why").
struct AnimationLine { std::string target, file; bool replace = false; };
std::vector<AnimationLine> parse_animation_list(const std::string& text, std::vector<std::string>& errors);
}
#endif
