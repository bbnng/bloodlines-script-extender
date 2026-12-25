#include "mod_paths.h"
#include "ini_files.h"
#include <windows.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <set>
namespace blse {
namespace {
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
std::string lowered(const std::string& s) {
    std::string r(s);
    for (char& c : r) c = lower(c);
    return r;
}
bool ends_with(const std::string& s, const char* suffix) {
    const std::size_t n = std::strlen(suffix);
    return s.size() > n && s.compare(s.size() - n, n, suffix) == 0;
}
std::string trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n' || s[a] == '\xEF' || s[a] == '\xBB' || s[a] == '\xBF')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}
}

std::size_t normalize_game_path(const char* path, char* out) {
    if (!path || !out) return 0;
    out[0] = 0;
    if (path[0] == '/' || path[0] == '\\') return 0; // absolute (or a UNC path)
    std::size_t n = 0;
    const char* p = path;
    while (*p) {
        // one component
        const char* start = p;
        while (*p && *p != '/' && *p != '\\') {
            const unsigned char c = static_cast<unsigned char>(*p);
            if (c < 0x20 || std::strchr(":\"<>|*?", *p)) return 0; // streams, devices and Win32 metacharacters
            ++p;
        }
        const std::size_t len = static_cast<std::size_t>(p - start);
        if (len == 1 && start[0] == '.') {
            // "./": skipped
        } else if (len == 2 && start[0] == '.' && start[1] == '.') {
            return 0;
        } else if (len) {
            // Win32 strips trailing spaces/dots from components, including '.. '. Do not
            // let a distinct index key become a parent path when writing a cached file.
            if (start[len - 1] == '.' || start[len - 1] == ' ') return 0;
            std::size_t stem = 0;
            while (stem < len && start[stem] != '.') ++stem;
            char device[5] = {};
            if (stem <= 4) {
                for (std::size_t i = 0; i < stem; ++i) device[i] = lower(start[i]);
                if (!std::strcmp(device, "con") || !std::strcmp(device, "prn") || !std::strcmp(device, "aux") || !std::strcmp(device, "nul") ||
                    (stem == 4 && (!std::strncmp(device, "com", 3) || !std::strncmp(device, "lpt", 3)) && device[3] >= '1' && device[3] <= '9')) return 0;
            }
            if (n && n + 1 > max_game_path) return 0;
            if (n) out[n++] = '/';
            if (n + len > max_game_path) return 0;
            for (std::size_t i = 0; i < len; ++i) out[n++] = lower(start[i]);
        }
        while (*p == '/' || *p == '\\') ++p;
    }
    out[n] = 0;
    return n;
}

bool normalize_game_path(const std::string& path, std::string& out) {
    if (path.find('\0') != std::string::npos) return false;
    char buffer[max_game_path + 1];
    const std::size_t n = normalize_game_path(path.c_str(), buffer);
    if (!n) return false;
    out.assign(buffer, n);
    return true;
}

ModOrder resolve_mod_order(const std::vector<std::string>& present, const std::string& order_text) {
    ModOrder r;
    std::vector<std::string> remaining(present);
    auto take = [&](const std::string& name, std::string& real) {
        const std::string key = lowered(name);
        for (std::size_t i = 0; i < remaining.size(); ++i)
            if (lowered(remaining[i]) == key) { real = remaining[i]; remaining.erase(remaining.begin() + static_cast<std::ptrdiff_t>(i)); return true; }
        return false;
    };
    std::size_t at = 0;
    while (at <= order_text.size()) {
        std::size_t end = order_text.find('\n', at);
        if (end == std::string::npos) end = order_text.size();
        std::string line = order_text.substr(at, end - at);
        at = end + 1;
        const std::size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        line = trim(line);
        if (line.empty()) continue;
        const bool off = line[0] == '-';
        if (off) line = trim(line.substr(1));
        std::string real;
        if (line.empty() || !take(line, real)) continue;
        (off ? r.disabled : r.order).push_back(real);
    }
    std::sort(remaining.begin(), remaining.end(), [](const std::string& a, const std::string& b) {
        const std::string la = lowered(a), lb = lowered(b);
        return la != lb ? la < lb : a < b;
    });
    for (const auto& name : remaining) { r.order.push_back(name); r.unlisted.push_back(name); }
    return r;
}

bool ModFileEntry::needs_build() const {
    for (const auto& s : sources)
        if (s.kind != ModFileKind::replace) return true;
    return false;
}

bool ModFileIndex::add(int mod, const std::string& relative, ModFileKind kind, const std::string& file) {
    std::string key;
    if (mod < 0 || !normalize_game_path(relative, key)) return false;
    ModFileEntry e;
    e.path = key;
    e.sources.push_back({mod, kind, file});
    entries_.push_back(std::move(e));
    finished_ = false;
    return true;
}

void ModFileIndex::finish() {
    std::stable_sort(entries_.begin(), entries_.end(), [](const ModFileEntry& a, const ModFileEntry& b) { return a.path < b.path; });
    std::vector<ModFileEntry> merged;
    for (auto& e : entries_) {
        if (!merged.empty() && merged.back().path == e.path) {
            for (auto& s : e.sources) merged.back().sources.push_back(std::move(s));
        } else {
            merged.push_back(std::move(e));
        }
    }
    conflicts_.clear();
    for (auto& e : merged) {
        // Load order, then (within one mod) a fixed order of kinds: the full file, the merge, .append,
        // .prepend. Not the order the folder scan found them (FAT32/exFAT drives do not sort names).
        std::stable_sort(e.sources.begin(), e.sources.end(), [](const ModFileSource& a, const ModFileSource& b) {
            return a.mod != b.mod ? a.mod < b.mod : static_cast<int>(a.kind) < static_cast<int>(b.kind);
        });
        e.winner = -1;
        ModConflict c;
        c.path = e.path;
        for (std::size_t i = 0; i < e.sources.size(); ++i) {
            if (e.sources[i].kind != ModFileKind::replace) continue;
            e.winner = static_cast<int>(i);
            if (c.mods.empty() || c.mods.back() != e.sources[i].mod) c.mods.push_back(e.sources[i].mod);
        }
        if (c.mods.size() > 1) conflicts_.push_back(std::move(c));
    }
    entries_.swap(merged);
    finished_ = true;
}

const ModFileEntry* ModFileIndex::find(const char* key) const {
    if (!finished_ || !key || entries_.empty()) return nullptr;
    std::size_t lo = 0, hi = entries_.size();
    while (lo < hi) { // no allocation: the file system calls this for every file the game opens
        const std::size_t mid = lo + (hi - lo) / 2;
        const int c = std::strcmp(entries_[mid].path.c_str(), key);
        if (c == 0) return &entries_[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return nullptr;
}

void merge_target(const std::string& relative, std::string& path, ModFileKind& kind) {
    const std::string low = lowered(relative);
    if (ends_with(low, ".append")) { path = relative.substr(0, relative.size() - 7); kind = ModFileKind::append; }
    else if (ends_with(low, ".prepend")) { path = relative.substr(0, relative.size() - 8); kind = ModFileKind::prepend; }
    else if (ends_with(low, ".dlg")) { path = relative; kind = ModFileKind::merge_lines; }
    else { path = relative; kind = ModFileKind::merge_keyvalues; }
}

void append_text(std::string& base, const std::string& addition) {
    if (!base.empty() && base.back() != '\n') base += "\r\n";
    base += addition;
}

int dlg_row_number(const std::string& line) {
    std::size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\xEF' || line[i] == '\xBB' || line[i] == '\xBF')) ++i;
    if (i >= line.size() || line[i] != '{') return -1;
    const std::size_t close = line.find('}', i);
    if (close == std::string::npos) return -1;
    const std::string t = trim(line.substr(i + 1, close - i - 1));
    if (t.empty() || t.size() > 9) return -1;
    for (char c : t) if (c < '0' || c > '9') return -1;
    return std::atoi(t.c_str());
}

namespace {
std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string l = text.substr(start, end - start);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        out.push_back(l);
        start = end + 1;
    }
    return out;
}
}

bool merge_dlg_lines(std::string& base, const std::string& merge, std::vector<int>* numbers) {
    std::vector<std::pair<int, std::string>> rows; // the merge's rows, the last of a number wins
    for (const auto& l : split_lines(merge)) {
        const int n = dlg_row_number(l);
        if (n < 0) continue;
        bool found = false;
        for (auto& r : rows) if (r.first == n) { r.second = l; found = true; }
        if (!found) rows.push_back({n, l});
    }
    if (rows.empty()) return false;
    std::vector<std::string> lines = split_lines(base);
    std::set<int> done;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const int n = dlg_row_number(lines[i]);
        if (n < 0) continue;
        for (const auto& r : rows) {
            if (r.first != n) continue;
            if (done.count(n)) { lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i)); --i; } // a second row with that number
            else { lines[i] = r.second; done.insert(n); }
            break;
        }
    }
    for (const auto& r : rows)
        if (!done.count(r.first)) lines.push_back(r.second); // new rows (the game sorts them by number)
    std::string out;
    for (const auto& l : lines) { if (l.empty()) continue; out += l; out += "\r\n"; }
    base.swap(out);
    if (numbers) { numbers->clear(); for (const auto& r : rows) numbers->push_back(r.first); }
    return true;
}

std::string text_file_utf8(const std::string& bytes) {
    const auto at = [&](std::size_t i) { return static_cast<unsigned char>(bytes[i]); };
    if (bytes.size() >= 3 && at(0) == 0xEF && at(1) == 0xBB && at(2) == 0xBF) return bytes.substr(3);
    const bool big_endian = bytes.size() >= 2 && at(0) == 0xFE && at(1) == 0xFF;
    if (!big_endian && (bytes.size() < 2 || at(0) != 0xFF || at(1) != 0xFE)) return bytes;
    std::wstring w((bytes.size() - 2) / 2, L'\0');
    if (w.empty()) return std::string();
    std::memcpy(&w[0], bytes.data() + 2, w.size() * 2);
    if (big_endian) for (wchar_t& c : w) c = static_cast<wchar_t>(((c & 0xFF) << 8) | ((c >> 8) & 0xFF));
    const int size = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size > 0 ? size : 0), '\0');
    if (size > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &out[0], size, nullptr, nullptr);
    return out;
}

bool parse_mod_manifest(const std::string& text, ModManifest& out, std::string& error) {
    out = ModManifest();
    out.present = true;
    std::string v;
    if (ini_lookup(text, "mod", "name", v)) out.name = trim(v);
    if (ini_lookup(text, "mod", "version", v)) out.version = trim(v);
    if (ini_lookup(text, "mod", "author", v)) out.author = trim(v);
    if (ini_lookup(text, "mod", "description", v)) out.description = trim(v);
    if (ini_lookup(text, "mod", "requires_blse", v)) out.requires_blse = trim(v);
    if (ini_lookup(text, "mod", "requires", v)) out.requires_text = trim(v);
    if (ini_lookup(text, "mod", "split_aware", v)) {
        const std::string sa = lowered(trim(v));
        if (sa.empty() || sa == "auto") {
            out.split_aware = SplitAware::auto_detect;
        } else if (sa == "1" || sa == "true" || sa == "yes" || sa == "both") {
            out.split_aware = SplitAware::both;
            out.split_aware_text = "both";
        } else if (sa == "0" || sa == "false" || sa == "no" || sa == "world") {
            out.split_aware = SplitAware::world_only;
            out.split_aware_text = "world";
        } else {
            error = "split_aware '" + trim(v) + "' must be 0, 1, world, both or auto";
            return false;
        }
    }
    if (!out.version.empty() && !valid_version(out.version.c_str())) { error = "version '" + out.version + "' is not a version (1.0, 2.3.1)"; return false; }
    if (!out.requires_blse.empty() && !valid_version(out.requires_blse.c_str())) { error = "requires_blse '" + out.requires_blse + "' is not a version (b0.5.48)"; return false; }
    return parse_dependencies(out.requires_text.c_str(), out.requires, error);
}

void check_mod_requirements(const std::vector<std::string>& order, const std::vector<ModManifest>& manifests,
                            const char* blse_version, std::vector<std::string>& refused, std::vector<std::string>& warnings) {
    const std::size_t n = order.size();
    refused.assign(n, std::string());
    warnings.clear();
    auto find = [&](const std::string& name) -> int {
        for (std::size_t i = 0; i < n; ++i) if (lowered(order[i]) == lowered(name)) return static_cast<int>(i);
        return -1;
    };
    for (std::size_t i = 0; i < n && i < manifests.size(); ++i) {
        const ModManifest& m = manifests[i];
        if (!m.requires_blse.empty() && compare_versions(blse_version, m.requires_blse.c_str()) < 0)
            refused[i] = "needs BLSE " + m.requires_blse + " or newer (this is " + std::string(blse_version ? blse_version : "?") + ")";
    }
    for (bool changed = true; changed;) { // a mod switched off can switch off the mods needing it
        changed = false;
        for (std::size_t i = 0; i < n && i < manifests.size(); ++i) {
            if (!refused[i].empty()) continue;
            for (const auto& d : manifests[i].requires) {
                const int j = find(d.name);
                std::string why;
                if (j < 0) why = "needs the mod " + d.name + " (not installed, or switched off in loadorder.txt)";
                else if (!refused[static_cast<std::size_t>(j)].empty()) why = "needs the mod " + d.name + ", which is off";
                else if (!d.min_version.empty()) {
                    const std::string& have = static_cast<std::size_t>(j) < manifests.size() ? manifests[static_cast<std::size_t>(j)].version : std::string();
                    if (compare_versions(have.empty() ? "0" : have.c_str(), d.min_version.c_str()) < 0)
                        why = "needs " + d.name + " " + d.min_version + " or newer (it is " + (have.empty() ? std::string("without a version") : have) + ")";
                }
                if (!why.empty()) { refused[i] = why; changed = true; break; }
            }
        }
    }
    for (std::size_t i = 0; i < n && i < manifests.size(); ++i) {
        if (!refused[i].empty()) continue;
        for (const auto& d : manifests[i].requires) {
            const int j = find(d.name);
            if (j > static_cast<int>(i))
                warnings.push_back(order[i] + " needs " + order[static_cast<std::size_t>(j)] + ", which comes after it in loadorder.txt: " +
                                   order[static_cast<std::size_t>(j)] + "'s files win over " + order[i] + "'s (move " + order[i] + " below it)");
        }
    }
}

void sort_new_mods(std::vector<std::string>& names, const std::map<std::string, ModManifest>& manifests) {
    std::vector<std::string> sorted = names;
    std::sort(sorted.begin(), sorted.end(), [](const std::string& a, const std::string& b) {
        const std::string la = lowered(a), lb = lowered(b);
        return la != lb ? la < lb : a < b;
    });
    std::vector<std::string> out;
    std::set<std::string> placed, visiting;
    // Depth first: a folder's requirements among the new ones are placed before it (a cycle is cut).
    struct Walk {
        const std::vector<std::string>& all;
        const std::map<std::string, ModManifest>& man;
        std::vector<std::string>& out;
        std::set<std::string>& placed;
        std::set<std::string>& visiting;
        void go(const std::string& name) {
            const std::string key = lowered(name);
            if (placed.count(key) || visiting.count(key)) return;
            visiting.insert(key);
            const auto m = man.find(key);
            if (m != man.end())
                for (const auto& d : m->second.requires)
                    for (const auto& other : all)
                        if (lowered(other) == lowered(d.name)) go(other);
            visiting.erase(key);
            placed.insert(key);
            out.push_back(name);
        }
    } walk{sorted, manifests, out, placed, visiting};
    for (const auto& name : sorted) walk.go(name);
    names.swap(out);
}

void prepend_text(std::string& base, const std::string& addition) {
    std::string r = addition;
    if (!r.empty() && r.back() != '\n') r += "\r\n";
    base.insert(0, r);
}
}
