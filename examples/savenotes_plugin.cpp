// savenotes: an example BLSE mod that keeps short notes inside the current save game.
//
//   savenotes_add <text>   add a note
//   savenotes_list         show the notes stored in this save
//   savenotes_remove <n>   remove note number n
//   savenotes_clear        remove all notes
//
// The notes are saved with the game (BLSE save data), so each save has its own list and loading
// a save shows how many notes it holds. Demonstrates console commands, save data and game events.
//
// Build (x86 MSVC prompt):  cl /nologo /EHsc /LD /MT /Iinclude examples\savenotes_plugin.cpp
// Install: copy savenotes_plugin.dll into the folder <game>\Bin\loader\blse\mods\savenotes\blse\plugins
#include "blse_api.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
const char* const key = "savenotes.notes"; // all notes, separated by '\n'
const std::size_t max_notes = 50, max_note_length = 200;

BLSE_HostAPI host; // copied: the structure passed to BLSE_PluginLoad is temporary

void print(const std::string& text) { host.console_print(host.context, text.c_str()); }

// The save data is the only state: it is replaced when a save is loaded and cleared on a new
// game, so it is read every time instead of being cached.
std::vector<std::string> load_notes() {
    std::vector<std::string> notes;
    std::size_t size = 0;
    if (!host.save_get(host.context, key, nullptr, 0, &size) || !size) return notes;
    std::string all(size, '\0');
    if (!host.save_get(host.context, key, &all[0], size, &size)) return notes;
    std::size_t start = 0;
    while (start <= all.size()) {
        const std::size_t end = all.find('\n', start);
        notes.push_back(all.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return notes;
}

bool store_notes(const std::vector<std::string>& notes) {
    if (notes.empty()) return host.save_set(host.context, key, nullptr, 0) == 1;
    std::string all;
    for (std::size_t i = 0; i < notes.size(); ++i) { if (i) all += '\n'; all += notes[i]; }
    return host.save_set(host.context, key, all.data(), all.size()) == 1;
}

void BLSE_CALL cmd_add(int, const char* const*, const char* args, void*) {
    std::string text = args;
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.pop_back();
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') text = text.substr(1, text.size() - 2);
    if (text.empty()) { print("usage: savenotes_add <text>\n"); return; }
    if (text.size() > max_note_length) text.resize(max_note_length);
    for (char& c : text) if (c == '\n' || c == '\r') c = ' ';
    std::vector<std::string> notes = load_notes();
    if (notes.size() >= max_notes) { print("savenotes: this save already has the maximum of 50 notes\n"); return; }
    notes.push_back(text);
    if (!store_notes(notes)) { print("savenotes: notes can only be added while a game is running\n"); return; }
    print("savenotes: note " + std::to_string(notes.size()) + " added (it is kept when you save the game)\n");
}

void BLSE_CALL cmd_list(int, const char* const*, const char*, void*) {
    const std::vector<std::string> notes = load_notes();
    if (notes.empty()) { print("savenotes: no notes in this save\n"); return; }
    for (std::size_t i = 0; i < notes.size(); ++i) print("  " + std::to_string(i + 1) + ". " + notes[i] + "\n");
}

void BLSE_CALL cmd_remove(int argc, const char* const* argv, const char*, void*) {
    std::vector<std::string> notes = load_notes();
    char* end = nullptr;
    const long n = argc > 1 ? std::strtol(argv[1], &end, 10) : 0;
    if (argc < 2 || *end || n < 1 || static_cast<std::size_t>(n) > notes.size()) { print("usage: savenotes_remove <number from savenotes_list>\n"); return; }
    notes.erase(notes.begin() + (n - 1));
    print(store_notes(notes) ? "savenotes: note removed\n" : "savenotes: could not update the notes\n");
}

void BLSE_CALL cmd_clear(int, const char* const*, const char*, void*) {
    print(store_notes({}) ? "savenotes: all notes removed\n" : "savenotes: could not update the notes\n");
}

void BLSE_CALL on_game_loaded(const char*, const void*, size_t, void*) {
    const std::size_t count = load_notes().size();
    if (count) print("savenotes: this save has " + std::to_string(count) + " note(s); type savenotes_list to read them\n");
}
}

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* api) {
    // Needs BLSE 0.4 (console). Check only what is used, so newer hosts work too.
    if (!api || api->api_version != BLSE_API_VERSION || !BLSE_HOST_HAS(api, console_print)) return 0;
    host = *api;
    host.struct_size = sizeof(host);
    const bool ok = host.add_command(host.context, "savenotes_add", "Adds a note to the current save. Usage: savenotes_add <text>", cmd_add, nullptr) &&
                    host.add_command(host.context, "savenotes_list", "Lists the notes stored in the current save.", cmd_list, nullptr) &&
                    host.add_command(host.context, "savenotes_remove", "Removes a note. Usage: savenotes_remove <number>", cmd_remove, nullptr) &&
                    host.add_command(host.context, "savenotes_clear", "Removes all notes from the current save.", cmd_clear, nullptr) &&
                    host.subscribe(host.context, BLSE_MSG_GAME_LOADED, on_game_loaded, nullptr);
    if (ok) host.log("ready: savenotes_add, savenotes_list, savenotes_remove, savenotes_clear");
    return ok ? 1 : 0;
}
