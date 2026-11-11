#include "dialog_control.h"
#include <windows.h>
#include <algorithm>
#include <cstring>
namespace blse {
namespace {
std::string normalized(const char* s) {
    std::string out = s ? s : "";
    for (char& c : out) {
        if (c == '\\') c = '/';
        else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

// A filter's replacement text, copied if it is readable and not too long (a bad pointer from a
// plugin must not crash the game here, outside the plugin's crash guard).
bool copy_text(const char* p, char* out, std::size_t capacity) {
    __try {
        const std::size_t n = strnlen(p, capacity);
        if (n >= capacity) return false;
        std::memcpy(out, p, n + 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool valid_key(const char* key) {
    if (!key || !*key) return false;
    std::size_t n = 0;
    while (key[n]) if (++n > 259) return false;
    return true;
}
}

bool dialog_file_matches(const std::string& key, const char* path) {
    if (key == "*") return true;
    const std::string p = normalized(path);
    if (p.size() < key.size()) return false;
    if (p.size() == key.size()) return p == key;
    return p.compare(p.size() - key.size(), key.size(), key) == 0 && p[p.size() - key.size() - 1] == '/';
}

DialogControl::Rule* DialogControl::find(Owner owner, const char* file, int line) {
    const std::string key = normalized(file);
    for (auto& r : rules_) if (r.owner == owner && r.line == line && r.file == key) return &r;
    return nullptr;
}

void DialogControl::prune() {
    rules_.erase(std::remove_if(rules_.begin(), rules_.end(), [](const Rule& r) { return !r.hide && r.text.empty(); }), rules_.end());
}

bool DialogControl::hide(Owner owner, const char* file, int line, bool hidden) {
    if (!valid_key(file) || line <= 0) return false;
    if (Rule* r = find(owner, file, line)) r->hide = hidden;
    else if (hidden) rules_.push_back({owner, normalized(file), line, true, std::string()});
    prune();
    return true;
}

bool DialogControl::set_text(Owner owner, const char* file, int line, const char* text) {
    if (!valid_key(file) || line <= 0 || (text && std::strlen(text) > max_dialog_text)) return false;
    const std::string t = text ? text : "";
    if (Rule* r = find(owner, file, line)) r->text = t;
    else if (!t.empty()) rules_.push_back({owner, normalized(file), line, false, t});
    prune();
    return true;
}

void DialogControl::clear(Owner owner) {
    rules_.erase(std::remove_if(rules_.begin(), rules_.end(), [owner](const Rule& r) { return r.owner == owner; }), rules_.end());
}

bool DialogControl::add_filter(Owner owner, BLSE_DialogFilterFn fn, void* user) {
    if (!owner || !fn) return false;
    filters_.push_back({owner, fn, user});
    return true;
}

void DialogControl::remove_owner(Owner owner) {
    clear(owner);
    filters_.erase(std::remove_if(filters_.begin(), filters_.end(), [owner](const Filter& f) { return f.owner == owner; }), filters_.end());
}

void DialogControl::decide(BLSE_DialogLine& d, bool& visible, std::string& text) const {
    visible = true;
    text.clear();
    bool replaced = false;
    for (const auto& r : rules_) {
        if (r.line != d.line || !dialog_file_matches(r.file, d.file)) continue;
        if (r.hide && d.is_reply) visible = false;
        if (!replaced && !r.text.empty()) { text = r.text; replaced = true; }
    }
    if (!filters_.empty()) {
        d.visible = visible ? 1 : 0;
        d.replace_text = nullptr;
        const std::vector<Filter> snapshot = filters_; // a filter may add filters
        for (const auto& f : snapshot) {
            OwnerScope scope(f.owner);
            f.fn(&d, f.user);
            if (d.replace_text) {
                // Copied now: the pointer only has to be valid until the filter returns.
                std::vector<char> copy(max_dialog_text + 1);
                if (copy_text(d.replace_text, copy.data(), copy.size())) { text.assign(copy.data()); replaced = true; }
                d.replace_text = nullptr;
            }
        }
        visible = !d.is_reply || d.visible != 0;
    }
}

std::size_t reply_prefix_length(const char* shown) {
    if (!shown) return 0;
    std::size_t n = 0;
    while (shown[n] == '\x7f') ++n;
    if (n && shown[n] == ' ' && shown[n + 1] == ' ') n += 2;
    return n;
}
}
