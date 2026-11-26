#include "shared_db.h"
#include "save_store.h"
#include "split_link.h"
#include <windows.h>

namespace blse {
namespace {
SaveStore* store = nullptr;
unsigned long db_thread = 0;
constexpr char db_key[] = "blse.db";
constexpr std::size_t max_db = 1u << 20;

// The stored text last parsed and what it parsed to: a mod reading every frame does not parse the
// whole database every time. Main thread only.
std::string cached_text;
Json cached_doc;
bool cached = false;

// The database as stored now (an empty object if nothing is stored or it is unreadable); null off
// the main thread or without a store.
const Json* current_db() {
    if (!store || GetCurrentThreadId() != db_thread) return nullptr; // Python: the main thread only
    std::string text;
    if (!store->get_reserved(db_key, text)) text.clear(); // nothing stored yet
    if (cached && text == cached_text) return &cached_doc;
    Json parsed;
    std::string error;
    if (text.empty() || !json_parse(text, parsed, error) || parsed.type != Json::object) parsed = Json::make(Json::object); // unreadable: start again
    cached_doc = std::move(parsed);
    cached_text.swap(text);
    cached = true;
    return &cached_doc;
}
}

void set_shared_db_store(SaveStore* s, unsigned long main_thread) {
    store = s;
    db_thread = main_thread;
    cached = false;
}

bool db_get(const std::string& path, Json& out) {
    if (split_refuse_world_feature(nullptr, nullptr)) return false;
    if (!json_path_valid(path)) return false;
    const Json* doc = current_db();
    const Json* at = doc ? json_path_get(*doc, path) : nullptr;
    if (!at) return false;
    out = *at;
    return true;
}

bool db_set(const std::string& path, const Json* value) {
    if (split_refuse_world_feature("saved data", "kept by the world process of the split; not saved here")) return false;
    if (path.empty() || !json_path_valid(path)) return false; // the root stays an object
    if (value && json_depth(*value) > json_max_value_depth) return false; // the stored document must read back
    const Json* now = current_db();
    if (!now) return false;
    Json doc = *now;
    if (!value) {
        if (!json_path_remove(doc, path)) return true; // nothing there: done
    } else if (!json_path_set(doc, path, *value)) {
        return false;
    }
    std::string text = json_dump(doc, false);
    if (text.size() > max_db) return false;
    if (doc.members.empty()) text.clear();
    if (!(text.empty() ? store->set_reserved(db_key, nullptr, 0) : store->set_reserved(db_key, text.data(), text.size()))) return false;
    // The cache follows what was stored (else the next read would parse the whole database again).
    cached_doc = std::move(doc);
    cached_text.swap(text);
    cached = true;
    return true;
}

bool db_keys(const std::string& path, std::vector<std::string>& out) {
    out.clear();
    if (split_refuse_world_feature(nullptr, nullptr)) return false;
    if (!json_path_valid(path)) return false;
    const Json* doc = current_db();
    const Json* at = doc ? json_path_get(*doc, path) : nullptr;
    if (!at || at->type != Json::object) return false;
    for (const auto& m : at->members) out.push_back(m.first);
    return true;
}
}
