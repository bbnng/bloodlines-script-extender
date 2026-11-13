#include "plugin_info.h"
#include <windows.h>
#include <algorithm>
#include <cstring>
namespace blse {
namespace {
const char* skip_prefix(const char* s) {
    while (s && ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z'))) ++s;
    return s;
}
bool same(const std::string& a, const std::string& b) { return _stricmp(a.c_str(), b.c_str()) == 0; }
std::string trim(const std::string& s) {
    std::size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t')) --e;
    return s.substr(b, e - b);
}
// Copies up to `limit` bytes of a NUL-terminated string from plugin memory: the length, or -1 if
// unreadable or longer.
int copy_raw(const char* p, char* buffer, std::size_t limit) {
    std::size_t n = 0;
    __try {
        while (n < limit && p[n]) { buffer[n] = p[n]; ++n; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    return n >= limit ? -1 : static_cast<int>(n);
}
bool copy_string(const char* p, std::size_t limit, std::string& out) {
    out.clear();
    if (!p) return true;
    char buffer[1024];
    const int n = copy_raw(p, buffer, limit < sizeof(buffer) ? limit : sizeof(buffer));
    if (n < 0) return false;
    out.assign(buffer, static_cast<std::size_t>(n));
    return true;
}
// 1 copied, 0 invalid size, -1 unreadable.
int copy_info(const BLSE_PluginInfo* info, BLSE_PluginInfo& copy) {
    __try {
        const std::uint32_t size = info->struct_size;
        if (size < offsetof(BLSE_PluginInfo, name) + sizeof(void*) || size > 4096) return 0;
        copy.struct_size = size;
        // A future/short prefix may end inside a pointer. Only complete fields exist.
#define COPY_FIELD(field) if (size >= offsetof(BLSE_PluginInfo, field) + sizeof(copy.field)) copy.field = info->field
        COPY_FIELD(name);
        COPY_FIELD(version);
        COPY_FIELD(author);
        COPY_FIELD(description);
        COPY_FIELD(requires_blse);
        COPY_FIELD(dependencies);
#undef COPY_FIELD
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
}

int compare_versions(const char* a, const char* b) {
    a = skip_prefix(a ? a : "");
    b = skip_prefix(b ? b : "");
    while (*a || *b) {
        // Compare decimal components without integer overflow (valid metadata can have
        // components much larger than a 32-bit integer). Leading zeroes are insignificant.
        while (*a == '0') ++a;
        while (*b == '0') ++b;
        const char* x = a;
        const char* y = b;
        while (*a >= '0' && *a <= '9') ++a;
        while (*b >= '0' && *b <= '9') ++b;
        if (a - x != b - y) return a - x < b - y ? -1 : 1;
        const int compared = std::memcmp(x, y, static_cast<std::size_t>(a - x));
        if (compared) return compared < 0 ? -1 : 1;
        if (*a == '.') ++a; else if (*a) break;
        if (*b == '.') ++b; else if (*b) break;
    }
    return 0;
}

bool valid_version(const char* text) {
    if (!text || !*text) return false;
    const char* s = skip_prefix(text);
    if (s - text > 8) return false;
    bool digit = false;
    std::size_t n = 0;
    for (; *s; ++s, ++n) {
        if (n > 31) return false;
        if (*s >= '0' && *s <= '9') { digit = true; continue; }
        if (*s != '.' || !digit) return false; // no empty parts
        digit = false;
    }
    return digit;
}

bool valid_plugin_name(const char* name) {
    if (!name || !*name) return false;
    std::size_t n = 0;
    for (; name[n]; ++n) {
        const char c = name[n];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
        if (!ok || n >= 63) return false;
    }
    return true;
}

bool parse_dependencies(const char* text, std::vector<PluginDependency>& out, std::string& error) {
    out.clear();
    if (!text) return true;
    std::string all(text), item;
    for (std::size_t i = 0; i <= all.size(); ++i) {
        if (i < all.size() && all[i] != ',' && all[i] != ';') { item.push_back(all[i]); continue; }
        const std::string t = trim(item);
        item.clear();
        if (t.empty()) continue;
        PluginDependency d;
        const std::size_t ge = t.find(">=");
        d.name = trim(t.substr(0, ge));
        if (ge != std::string::npos) d.min_version = trim(t.substr(ge + 2));
        if (!valid_plugin_name(d.name.c_str())) { error = "invalid dependency name '" + d.name + "'"; return false; }
        if (ge != std::string::npos && !valid_version(d.min_version.c_str())) { error = "invalid version in dependency '" + t + "'"; return false; }
        out.push_back(d);
    }
    return true;
}

bool read_plugin_info(const BLSE_PluginInfo* info, const std::string& file, PluginMeta& out, std::string& error) {
    out = PluginMeta();
    out.file = file;
    out.name = file;
    if (!info) return true;
    BLSE_PluginInfo copy = {};
    const int copied = copy_info(info, copy);
    if (copied < 0) { error = "BLSE_Plugin cannot be read"; return false; }
    if (copied == 0) { error = "BLSE_Plugin has an invalid struct_size"; return false; }
    out.declared = true;
    std::string name, deps;
    if (!copy_string(copy.name, 64, name) || !copy_string(copy.version, 32, out.version) || !copy_string(copy.author, 128, out.author) ||
        !copy_string(copy.description, 512, out.description) || !copy_string(copy.requires_blse, 32, out.requires_blse) ||
        !copy_string(copy.dependencies, 1000, deps)) {
        error = "BLSE_Plugin has an unreadable or too long text";
        return false;
    }
    if (!name.empty()) {
        if (!valid_plugin_name(name.c_str())) { error = "invalid plugin name '" + name + "' (1-63 characters from A-Z a-z 0-9 _ . -)"; return false; }
        out.name = name;
    }
    if (!out.version.empty() && !valid_version(out.version.c_str())) { error = "invalid version '" + out.version + "'"; return false; }
    if (!out.requires_blse.empty() && !valid_version(out.requires_blse.c_str())) { error = "invalid required BLSE version '" + out.requires_blse + "'"; return false; }
    return parse_dependencies(deps.c_str(), out.dependencies, error);
}

std::string check_blse_requirement(const PluginMeta& p, const char* blse_version) {
    if (p.requires_blse.empty() || compare_versions(blse_version, p.requires_blse.c_str()) >= 0) return std::string();
    return "needs BLSE " + p.requires_blse + " or newer (this is " + std::string(blse_version ? blse_version : "?") + ")";
}

void plan_load_order(const std::vector<PluginMeta>& plugins, const char* blse_version, std::vector<std::size_t>& order,
                     std::vector<std::string>& refused) {
    const std::size_t n = plugins.size();
    order.clear();
    refused.assign(n, std::string());
    std::vector<std::size_t> by_file(n);
    for (std::size_t i = 0; i < n; ++i) by_file[i] = i;
    std::sort(by_file.begin(), by_file.end(), [&](std::size_t a, std::size_t b) { return _stricmp(plugins[a].file.c_str(), plugins[b].file.c_str()) < 0; });
    // Own requirements and duplicate names (the first by file name keeps the name).
    for (std::size_t k = 0; k < n; ++k) {
        const std::size_t i = by_file[k];
        refused[i] = check_blse_requirement(plugins[i], blse_version);
        for (std::size_t m = 0; m < k && refused[i].empty(); ++m)
            if (same(plugins[by_file[m]].name, plugins[i].name)) refused[i] = "another plugin (" + plugins[by_file[m]].file + ".dll) has the same name '" + plugins[i].name + "'";
    }
    // The plugin a dependency name refers to (declared name first, then file name), or n.
    auto find = [&](const std::string& name) {
        for (const std::size_t i : by_file) if (same(plugins[i].name, name)) return i;
        for (const std::size_t i : by_file) if (same(plugins[i].file, name)) return i;
        return n;
    };
    // Refusals spread to dependents until nothing changes.
    for (bool changed = true; changed;) {
        changed = false;
        for (const std::size_t i : by_file) {
            if (!refused[i].empty()) continue;
            for (const auto& d : plugins[i].dependencies) {
                const std::size_t j = find(d.name);
                std::string why;
                if (j == n) why = "needs the plugin '" + d.name + "', which is not installed";
                else if (j == i) why = "depends on itself";
                else if (!refused[j].empty()) why = "needs the plugin '" + d.name + "', which is not loaded";
                else if (!d.min_version.empty() && compare_versions(plugins[j].version.c_str(), d.min_version.c_str()) < 0)
                    why = "needs '" + d.name + "' " + d.min_version + " or newer (installed: " + (plugins[j].version.empty() ? std::string("no version") : plugins[j].version) + ")";
                if (!why.empty()) { refused[i] = why; changed = true; break; }
            }
        }
    }
    // Dependencies first: repeatedly take, in file-name order, every plugin whose dependencies are placed.
    std::vector<bool> placed(n, false);
    for (bool progress = true; progress;) {
        progress = false;
        for (const std::size_t i : by_file) {
            if (placed[i] || !refused[i].empty()) continue;
            bool ready = true;
            for (const auto& d : plugins[i].dependencies) ready = ready && placed[find(d.name)];
            if (!ready) continue;
            placed[i] = true;
            order.push_back(i);
            progress = true;
        }
    }
    for (const std::size_t i : by_file)
        if (!placed[i] && refused[i].empty()) refused[i] = "has a dependency cycle (directly or through its dependencies)";
}
}
