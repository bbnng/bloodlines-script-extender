#include "save_store.h"
#include <cstdint>
#include <windows.h>
#include "patch_registry.h"
#include "message_bus.h"
#include "split_link.h"
#include <climits>
#include <cstring>
namespace blse {
namespace {
constexpr const char* attribute = "blse_data";
std::size_t quoted_length(unsigned char c);
}

// A key is pickled as one line (S'<key>'); values are split, keys cannot be. The limit holds also
// while BLSE's own reader is installed: a save must still load in the game without BLSE.
bool save_key_fits_line(const char* key) {
    if (!key) return false;
    std::size_t q = 3;
    for (const char* p = key; *p; ++p) q += quoted_length(static_cast<unsigned char>(*p));
    return q <= 120;
}

bool valid_save_key(const char* key) { return valid_topic(key) && !reserved_topic(key); }

GameSaveStore::Dict GameSaveStore::open(bool create, py::Object** dict) {
    *dict = nullptr;
    if (!py_.IsInitialized() || py_.ErrOccurred()) return Dict::error;
    py::Object* main = py_.ImportAddModule("__main__"); // borrowed
    if (!main) { py_.ErrClear(); return Dict::error; }
    py::Object* g = py_.ObjectGetAttrString(main, "G");
    if (!g) { py_.ErrClear(); return Dict::error; } // scripts not initialized yet
    Dict result = Dict::error;
    py::Object* value = py_.ObjectGetAttrString(g, attribute);
    if (!value) py_.ErrClear();
    if (value && value->type == py_.DictType) {
        *dict = value;
        value = nullptr;
        result = Dict::found;
    } else if (!value || value == py_.None || py_.ObjectIsTrue(value) == 0) {
        // Unset: G raised for the unknown name, or answered with a false value (None/0).
        result = Dict::absent;
        if (create) {
            py::Object* fresh = py_.DictNew();
            if (fresh && py_.ObjectSetAttrString(g, attribute, fresh) == 0) { *dict = fresh; result = Dict::found; }
            else { py::decref(fresh); py_.ErrClear(); result = Dict::error; }
        }
    } else {
        py_.ErrClear(); // ObjectIsTrue may have failed; something else owns G.blse_data: leave it alone
    }
    py::decref(value);
    py::decref(g);
    return result;
}

std::string version_key(const char* key) {
    if (!valid_save_key(key)) return std::string();
    std::string k = "blse.ver/";
    k += key;
    return k.size() <= max_topic_length ? k : std::string();
}

bool GameSaveStore::set(const char* key, const void* data, std::size_t size) { return valid_save_key(key) && store(key, data, size); }
bool GameSaveStore::get(const char* key, std::string& out) { return valid_save_key(key) && load(key, out); }
bool GameSaveStore::set_reserved(const char* key, const void* data, std::size_t size) {
    return valid_topic(key) && reserved_topic(key) && store(key, data, size);
}
bool GameSaveStore::get_reserved(const char* key, std::string& out) { return valid_topic(key) && reserved_topic(key) && load(key, out); }

bool GameSaveStore::store(const char* key, const void* data, std::size_t size) {
    if (split_refuse_world_feature("saved data", "kept by the world process of the split; not saved here")) return false;
    if (size > max_save_value || (!data && size)) return false;
    if ((data || size) && !save_key_fits_line(key)) return false;
    const bool remove = !data && !size;
    py::Object* dict = nullptr;
    const Dict state = open(!remove, &dict);
    if (state == Dict::absent) return remove; // removing from nothing succeeds
    if (state != Dict::found) return false;
    bool ok;
    if (remove) {
        ok = py_.DictGetItemString(dict, key) == nullptr || py_.DictDelItemString(dict, key) == 0;
    } else {
        // A long value as a list of short strings: the game cannot read a long line back (see the header).
        const std::string text(static_cast<const char*>(data), size);
        std::vector<std::string> pieces;
        try { pieces = split_for_pickle(text); } catch (...) { py::decref(dict); return false; }
        py::Object* value = nullptr;
        if (pieces.empty()) {
            value = py_.StringFromStringAndSize(text.data(), static_cast<int>(text.size()));
        } else {
            value = py_.ListNew(0);
            for (std::size_t i = 0; value && i < pieces.size(); ++i) {
                py::Object* piece = py_.StringFromStringAndSize(pieces[i].data(), static_cast<int>(pieces[i].size()));
                if (!piece || py_.ListAppend(value, piece) != 0) { py::decref(piece); py::decref(value); value = nullptr; break; }
                py::decref(piece);
            }
        }
        ok = value && py_.DictSetItemString(dict, key, value) == 0;
        py::decref(value);
    }
    if (!ok) py_.ErrClear();
    py::decref(dict);
    return ok;
}

bool GameSaveStore::load(const char* key, std::string& out) {
    if (split_refuse_world_feature(nullptr, nullptr)) return false;
    py::Object* dict = nullptr;
    if (open(false, &dict) != Dict::found) return false;
    bool ok = false;
    py::Object* value = py_.DictGetItemString(dict, key); // borrowed
    if (value && value->type == py_.ListType) { // a long value, in pieces (b0.5.40)
        std::string joined;
        ok = true;
        const int n = py_.ListSize(value);
        for (int i = 0; ok && i < n; ++i) {
            py::Object* piece = py_.ListGetItem(value, i);
            char* bytes = nullptr;
            int length = 0;
            if (!piece || piece->type != py_.StringType || py_.StringAsStringAndSize(piece, &bytes, &length) != 0 || length < 0) { ok = false; break; }
            try { joined.append(bytes, static_cast<std::size_t>(length)); } catch (...) { ok = false; }
        }
        if (ok) { try { out.swap(joined); } catch (...) { ok = false; } }
        else py_.ErrClear();
    } else if (value && value->type == py_.StringType) {
        char* bytes = nullptr;
        int length = 0;
        if (py_.StringAsStringAndSize(value, &bytes, &length) == 0 && length >= 0) {
            try { out.assign(bytes, static_cast<std::size_t>(length)); ok = true; } catch (...) {}
        } else {
            py_.ErrClear();
        }
    }
    py::decref(dict);
    return ok;
}

// ---------------------------------------------------------------- long lines in saved G (b0.5.40)
namespace {
// How long cPickle's text format writes a byte inside a quoted string (Python 2.1 repr), at most.
std::size_t quoted_length(unsigned char c) {
    if (c == '\\' || c == '\'' || c == '"' || c == '\t' || c == '\n' || c == '\r') return 2;
    return c >= 0x20 && c < 0x7f ? 1 : 4;
}
constexpr std::size_t piece_limit = 96; // quoted characters a piece; the line adds S'' and stays under 128
}

std::vector<std::string> split_for_pickle(const std::string& value) {
    std::size_t total = 0;
    for (unsigned char c : value) total += quoted_length(c);
    if (total <= piece_limit) return {};
    std::vector<std::string> pieces;
    std::string piece;
    std::size_t length = 0;
    for (unsigned char c : value) {
        const std::size_t n = quoted_length(c);
        if (length + n > piece_limit) {
            pieces.push_back(piece);
            piece.clear();
            length = 0;
        }
        piece += static_cast<char>(c);
        length += n;
    }
    if (!piece.empty()) pieces.push_back(piece);
    return pieces;
}

namespace {
// PyIRestore: +8 the engine's restore stream, +12 where G's data ends in it. Stream vtable: [0]
// the read position, [1] seek, [19] read(buffer, size, count) -> bytes read.
const py::Api* line_api = nullptr;
constexpr std::uint32_t rva_readline_entry = 0x58f634, rva_game_readline = 0x19bc80;
const unsigned char game_readline_code[8] = {0x83, 0xEC, 0x0C, 0x53, 0x56, 0x57, 0x33, 0xFF}; // sub esp,0Ch; push ebx/esi/edi; xor edi,edi
typedef int(__fastcall* TellFn)(void* stream, void* edx);
typedef void(__fastcall* SeekFn)(void* stream, void* edx, int position);
typedef int(__fastcall* ReadFn)(void* stream, void* edx, void* buffer, int size, int count);
constexpr std::size_t max_line = 64u << 20;

bool read_byte(void* stream, int end, char& c, bool& stop) {
    __try {
        void** vt = *static_cast<void***>(stream);
        if (end - reinterpret_cast<TellFn>(vt[0])(stream, nullptr) <= 0) { stop = true; return false; }
        if (reinterpret_cast<ReadFn>(vt[19])(stream, nullptr, &c, 1, 1) == 0) { stop = true; return false; }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        stop = true;
        return false;
    }
}
bool tell_and_seek_back(void* stream, int end, bool& more) {
    // After the line: skip further line ends; at the first other character, step back to it.
    __try {
        void** vt = *static_cast<void***>(stream);
        for (;;) {
            const int at = reinterpret_cast<TellFn>(vt[0])(stream, nullptr);
            char c = 0;
            if (end - at <= 0 || reinterpret_cast<ReadFn>(vt[19])(stream, nullptr, &c, 1, 1) == 0) return true;
            if (c != '\r' && c != '\n') { reinterpret_cast<SeekFn>(vt[1])(stream, nullptr, at); more = true; return true; }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool restore_fields(py::Object* self, void*& stream, int& end) {
    __try {
        stream = *reinterpret_cast<void**>(reinterpret_cast<unsigned char*>(self) + 8);
        end = *reinterpret_cast<int*>(reinterpret_cast<unsigned char*>(self) + 12);
        return stream != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The same as the game's readline (a line with its first line end; further line ends skipped),
// without the 128-character limit.
py::Object* __cdecl blse_readline(py::Object* self, py::Object*) {
    void* stream = nullptr;
    int end = 0;
    if (!line_api) return nullptr;
    if (!restore_fields(self, stream, end)) {
        line_api->ErrSetString(*line_api->ExcRuntimeError, "PyIRestore without a stream");
        return nullptr;
    }
    std::string line;
    bool stop = false;
    try {
        for (;;) {
            char c = 0;
            if (!read_byte(stream, end, c, stop)) break;
            line += c;
            if (c == '\r' || c == '\n' || line.size() >= max_line) break;
        }
    } catch (...) {
        line_api->ErrSetString(*line_api->ExcRuntimeError, "out of memory");
        return nullptr;
    }
    if (!stop) {
        bool more = false;
        tell_and_seek_back(stream, end, more);
    }
    return line_api->StringFromStringAndSize(line.data(), static_cast<int>(line.size()));
}
}

bool install_pickle_line_fix(void* vampire, const char* profile, const py::Api& api) {
    if (!vampire || !profile || std::strcmp(profile, "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd")) return false;
    auto* base = static_cast<unsigned char*>(vampire);
    void** entry = reinterpret_cast<void**>(base + rva_readline_entry);
    line_api = &api;
    void* now = nullptr;
    __try { now = *entry; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    if (now == reinterpret_cast<void*>(&blse_readline)) return true; // already in place
    if (now != base + rva_game_readline) return false;
    bool same = false;
    __try { same = std::memcmp(now, game_readline_code, sizeof(game_readline_code)) == 0; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (!same) return false;
    void* replacement = reinterpret_cast<void*>(&blse_readline);
    if (!write_protected(entry, &replacement, sizeof(replacement))) return false;
    claim_internal_patch(entry, sizeof(replacement), PatchKind::pointer, "saved G: lines longer than 127 characters", &now);
    return true;
}
}
