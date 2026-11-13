#include "ini_files.h"
#include <windows.h>
#include <cstring>
#include <mutex>
#include <set>
namespace blse {
namespace {
std::wstring folder;
std::mutex file_lock; // plugins' threads may write too
constexpr std::size_t max_file = 1u << 20;

std::string trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}
bool same(const std::string& a, const char* b) { return !_stricmp(a.c_str(), b ? b : ""); }

// One line of a file, classified.
struct Line {
    enum Kind { other, section, pair } kind = other;
    std::string name, value; // section name; or key and value
};
Line classify(const std::string& raw) {
    Line l;
    const std::string t = trim(raw);
    if (t.empty() || t[0] == ';' || t[0] == '#') return l;
    if (t[0] == '[') {
        const std::size_t end = t.find(']');
        if (end == std::string::npos) return l;
        l.kind = Line::section;
        l.name = trim(t.substr(1, end - 1));
        return l;
    }
    const std::size_t eq = t.find('=');
    if (eq == std::string::npos || eq == 0) return l;
    l.kind = Line::pair;
    l.name = trim(t.substr(0, eq));
    l.value = trim(t.substr(eq + 1));
    if (l.value.size() >= 2 && l.value.front() == '"' && l.value.back() == '"') l.value = l.value.substr(1, l.value.size() - 2);
    if (l.name.empty()) l.kind = Line::other;
    return l;
}
// The lines (without their line breaks) and the line break the file uses.
std::vector<std::string> split(const std::string& text, std::string& eol) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF)
        start = 3;
    eol = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    while (start <= text.size()) {
        const std::size_t nl = text.find('\n', start);
        if (nl == std::string::npos) {
            if (start < text.size()) lines.push_back(text.substr(start));
            break;
        }
        std::string line = text.substr(start, nl - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
        start = nl + 1;
    }
    return lines;
}
bool valid_text(const char* s, std::size_t max, bool allow_empty, const char* forbidden) {
    if (!s) return false;
    const std::size_t n = std::strlen(s);
    if ((!allow_empty && n == 0) || n > max) return false;
    for (const char* p = s; *p; ++p)
        if (*p == '\r' || *p == '\n' || std::strchr(forbidden, *p)) return false;
    return true;
}
IniLocator locator = nullptr;
std::wstring path_of(const char* mod) {
    std::wstring p = locator ? locator(mod) : std::wstring();
    if (p.empty()) p = folder;
    for (const char* c = mod; *c; ++c) p.push_back(static_cast<wchar_t>(*c));
    return p + L".ini";
}
bool read_all(const std::wstring& path, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size = {};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart >= 0 && size.QuadPart <= static_cast<LONGLONG>(max_file);
    if (ok && size.QuadPart > 0) {
        out.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD got = 0;
        ok = ReadFile(h, &out[0], static_cast<DWORD>(out.size()), &got, nullptr) != 0 && got == out.size();
        out.resize(ok ? got : 0);
    }
    CloseHandle(h);
    // A UTF-16 file (saved as "Unicode"): not read, and never appended to in another encoding.
    if (ok && out.size() >= 2 && ((static_cast<unsigned char>(out[0]) == 0xFF && static_cast<unsigned char>(out[1]) == 0xFE) ||
                                  (static_cast<unsigned char>(out[0]) == 0xFE && static_cast<unsigned char>(out[1]) == 0xFF))) {
        out.clear();
        return false;
    }
    return ok;
}
bool write_all(const std::wstring& path, const std::string& text) {
    // Never commit a file our reader will subsequently refuse.
    if (text.size() > max_file) return false;
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) CreateDirectoryW(path.substr(0, slash).c_str(), nullptr); // the settings folder
    const std::wstring temp = path + L".tmp";
    HANDLE h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const bool ok = text.empty() || (WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &put, nullptr) && put == text.size());
    CloseHandle(h);
    if (!ok || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}
}

void set_ini_folder(const std::wstring& f) {
    folder = f;
    if (!folder.empty() && folder.back() != L'\\' && folder.back() != L'/') folder.push_back(L'\\');
}

void set_ini_locator(IniLocator locate) { locator = locate; }

std::wstring ini_path(const char* name) { return valid_ini_name(name) ? path_of(name) : std::wstring(); }

std::vector<std::string> ini_move_old_files() {
    std::vector<std::string> lines;
    if (folder.empty() || !locator) return lines;
    std::vector<std::string> names;
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((folder + L"*.ini").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return lines;
    do {
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring w = d.cFileName;
        if (w.size() <= 4 || _wcsicmp(w.c_str() + w.size() - 4, L".ini")) continue;
        std::string name;
        bool ascii = true;
        for (std::size_t i = 0; i + 4 < w.size(); ++i) { if (w[i] > 127) ascii = false; name.push_back(static_cast<char>(w[i])); }
        if (ascii && valid_ini_name(name.c_str())) names.push_back(name);
    } while (FindNextFileW(h, &d));
    FindClose(h);
    for (const auto& name : names) {
        const std::wstring there = locator(name.c_str());
        if (there.empty()) continue; // stays in the settings folder
        const std::wstring from = folder + std::wstring(name.begin(), name.end()) + L".ini";
        const std::wstring to = there + std::wstring(name.begin(), name.end()) + L".ini";
        if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) {
            lines.push_back("settings: config\\" + name + ".ini is not used: " + name + ".ini in its new place is (delete one of them)");
            continue;
        }
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) lines.push_back("settings: config\\" + name + ".ini moved to " + name + ".ini in its new place");
        else lines.push_back("settings: config\\" + name + ".ini could not be moved (Windows error " + std::to_string(GetLastError()) + ")");
    }
    std::wstring dir = folder;
    if (!dir.empty()) dir.pop_back();
    RemoveDirectoryW(dir.c_str()); // only when empty
    return lines;
}

std::string lower_name(const std::string& s) {
    std::string out = s;
    for (char& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

bool valid_ini_name(const char* mod) {
    if (!mod || !*mod || *mod == '.' || std::strlen(mod) > 63) return false;
    // Windows' device names (con, nul, aux, prn, com1-9, lpt1-9) are not files, with any extension:
    // reading config\con.ini would wait for console input.
    char base[8] = {};
    std::size_t n = 0;
    for (; mod[n] && mod[n] != '.' && n < sizeof(base) - 1; ++n) base[n] = static_cast<char>(mod[n] | 0x20);
    if (!mod[n] || mod[n] == '.') {
        if (!std::strcmp(base, "con") || !std::strcmp(base, "nul") || !std::strcmp(base, "aux") || !std::strcmp(base, "prn")) return false;
        if (n == 4 && (!std::strncmp(base, "com", 3) || !std::strncmp(base, "lpt", 3)) && base[3] >= '1' && base[3] <= '9') return false;
    }
    for (const char* p = mod; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-' || *p == '.'))
            return false;
    return true;
}
// Names are compared trimmed (as the file is read), so names with spaces or tabs at their ends are refused.
bool untrimmed(const char* s) {
    const std::size_t n = std::strlen(s);
    return n && (s[0] == ' ' || s[0] == '\t' || s[n - 1] == ' ' || s[n - 1] == '\t');
}
bool valid_ini_section(const char* section) { return valid_text(section, 127, true, "]") && !untrimmed(section); }
bool valid_ini_key(const char* key) {
    return valid_text(key, 127, false, "=[") && key[0] != ';' && key[0] != '#' && !untrimmed(key);
}
bool valid_ini_value(const char* value) { return valid_text(value, 4095, true, ""); }

bool ini_lookup(const std::string& text, const char* section, const char* key, std::string& value) {
    std::string eol, current;
    for (const auto& raw : split(text, eol)) {
        const Line l = classify(raw);
        if (l.kind == Line::section) current = l.name;
        else if (l.kind == Line::pair && same(current, section) && same(l.name, key)) { value = l.value; return true; }
    }
    return false;
}

std::string ini_update(const std::string& text, const char* section, const char* key, const char* value) {
    std::string eol;
    std::vector<std::string> lines = split(text, eol);
    // A value with spaces at its ends, or in quotes itself, is written in quotes.
    std::string written = value ? value : "";
    if (value && !written.empty() &&
        (written.front() == ' ' || written.back() == ' ' || written.front() == '\t' || written.back() == '\t' ||
         (written.size() >= 2 && written.front() == '"' && written.back() == '"')))
        written = "\"" + written + "\"";
    const std::string line = std::string(key) + " = " + written;
    std::string current;
    bool in_section = !section || !*section;
    std::ptrdiff_t section_end = -1; // the line after the section's last key-value line
    if (in_section) section_end = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const Line l = classify(lines[i]);
        if (l.kind == Line::section) {
            current = l.name;
            in_section = same(current, section);
            if (in_section && section_end < 0) section_end = static_cast<std::ptrdiff_t>(i) + 1;
            continue;
        }
        if (l.kind != Line::pair || !in_section) continue;
        section_end = static_cast<std::ptrdiff_t>(i) + 1;
        if (!same(l.name, key)) continue;
        if (value) {
            lines[i] = line; // the first one is the one read; later copies are left as they were
            section_end = -2;
            break;
        }
        // Removing: every copy in the section goes (otherwise a later copy would become the value).
        lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i));
        --i;
        section_end = -2;
    }
    if (section_end != -2 && value) {
        if (section_end >= 0) lines.insert(lines.begin() + section_end, line);
        else {
            if (!lines.empty() && !trim(lines.back()).empty()) lines.push_back("");
            lines.push_back("[" + std::string(section) + "]");
            lines.push_back(line);
        }
    }
    std::string out;
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) out = "\xEF\xBB\xBF"; // the file's BOM stays
    for (const auto& l : lines) {
        out += l;
        out += eol;
    }
    return out;
}

std::string ini_drop_empty_section(const std::string& text, const char* section) {
    std::string eol;
    std::vector<std::string> lines = split(text, eol);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const Line l = classify(lines[i]);
        if (l.kind != Line::section || !same(l.name, section)) continue;
        std::size_t end = i + 1;
        while (end < lines.size()) {
            const Line k = classify(lines[end]);
            if (k.kind == Line::pair) return text; // it holds keys
            if (k.kind == Line::section) break;
            ++end;
        }
        std::size_t begin = i;
        if (end == lines.size() && begin > 0 && trim(lines[begin - 1]).empty()) --begin; // the file's last section
        lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(begin), lines.begin() + static_cast<std::ptrdiff_t>(end));
        std::string out;
        if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) out = "\xEF\xBB\xBF";
        for (const auto& line : lines) { out += line; out += eol; }
        return out;
    }
    return text;
}

std::vector<std::string> ini_section_names(const std::string& text) {
    std::set<std::string> seen; // lower-cased (names are compared without regard to case)
    std::vector<std::string> out;
    std::string eol;
    for (const auto& raw : split(text, eol)) {
        const Line l = classify(raw);
        if (l.kind != Line::section) continue;
        if (seen.insert(lower_name(l.name)).second) out.push_back(l.name);
    }
    return out;
}

std::vector<std::string> ini_key_names(const std::string& text, const char* section) {
    std::set<std::string> seen; // lower-cased (names are compared without regard to case)
    std::vector<std::string> out;
    std::string eol, current;
    for (const auto& raw : split(text, eol)) {
        const Line l = classify(raw);
        if (l.kind == Line::section) current = l.name;
        else if (l.kind == Line::pair && same(current, section)) {
            if (seen.insert(lower_name(l.name)).second) out.push_back(l.name);
        }
    }
    return out;
}

bool ini_get(const char* mod, const char* section, const char* key, std::string& value) {
    if (folder.empty() || !valid_ini_name(mod) || !valid_ini_section(section) || !valid_ini_key(key)) return false;
    std::string text;
    {
        std::lock_guard<std::mutex> hold(file_lock);
        if (!read_all(path_of(mod), text)) return false;
    }
    return ini_lookup(text, section, key, value);
}

bool ini_set(const char* mod, const char* section, const char* key, const char* value) {
    if (folder.empty() || !valid_ini_name(mod) || !valid_ini_section(section) || !valid_ini_key(key) || (value && !valid_ini_value(value)))
        return false;
    std::lock_guard<std::mutex> hold(file_lock);
    const std::wstring path = path_of(mod);
    std::string text;
    if (!read_all(path, text) && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false; // there, but unreadable
    if (!value && text.empty()) return true;
    const std::string updated = ini_update(text, section, key, value);
    if (updated == text) return true; // unchanged: the file is not rewritten
    return write_all(path, updated);
}

bool ini_remove_empty_section(const char* mod, const char* section) {
    if (folder.empty() || !valid_ini_name(mod) || !valid_ini_section(section)) return false;
    std::lock_guard<std::mutex> hold(file_lock);
    const std::wstring path = path_of(mod);
    std::string text;
    if (!read_all(path, text)) return true; // no file: nothing to remove
    const std::string updated = ini_drop_empty_section(text, section);
    return updated == text || write_all(path, updated);
}

bool ini_sections(const char* mod, std::vector<std::string>& out) {
    out.clear();
    if (folder.empty() || !valid_ini_name(mod)) return false;
    std::string text;
    {
        std::lock_guard<std::mutex> hold(file_lock);
        if (!read_all(path_of(mod), text)) return false;
    }
    out = ini_section_names(text);
    return true;
}

bool ini_keys(const char* mod, const char* section, std::vector<std::string>& out) {
    out.clear();
    if (folder.empty() || !valid_ini_name(mod) || !valid_ini_section(section)) return false;
    std::string text;
    {
        std::lock_guard<std::mutex> hold(file_lock);
        if (!read_all(path_of(mod), text)) return false;
    }
    out = ini_key_names(text, section);
    return true;
}
}
