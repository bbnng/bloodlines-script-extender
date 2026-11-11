#include <cctype>
#include "json_files.h"
#include <windows.h>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace blse {
int json_depth(const Json& value) {
    int deepest = 0;
    for (const auto& i : value.items) { const int d = json_depth(i); if (d > deepest) deepest = d; }
    for (const auto& m : value.members) { const int d = json_depth(m.second); if (d > deepest) deepest = d; }
    return value.type == Json::array || value.type == Json::object ? deepest + 1 : 0;
}

const Json* Json::member(const std::string& key) const {
    for (const auto& m : members)
        if (m.first == key) return &m.second;
    return nullptr;
}
Json* Json::member(const std::string& key) {
    for (auto& m : members)
        if (m.first == key) return &m.second;
    return nullptr;
}

namespace {
constexpr int max_depth = 64;       // paths, and values given to BLSE
constexpr int max_read_depth = 160; // reading: a value 64 deep set at a path 64 deep is read back
constexpr std::size_t max_file = 4u << 20;

// ---------------------------------------------------------------- parsing
struct Parser {
    const std::string& t;
    std::size_t at = 0;
    int line = 1;
    std::string error;
    explicit Parser(const std::string& text) : t(text) {}

    bool fail(const char* what) {
        if (error.empty()) error = "line " + std::to_string(line) + ": " + what;
        return false;
    }
    void space() {
        while (at < t.size()) {
            const char c = t[at];
            if (c == '\n') ++line;
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
            ++at;
        }
    }
    bool literal(const char* word) {
        const std::size_t n = std::strlen(word);
        if (t.compare(at, n, word) != 0) return false;
        at += n;
        return true;
    }
    static void put_utf8(std::string& out, unsigned cp) {
        if (cp < 0x80) out += static_cast<char>(cp);
        else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
        else { out += static_cast<char>(0xF0 | (cp >> 18)); out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
    }
    bool hex4(unsigned& v) {
        if (at + 4 > t.size()) return false;
        v = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = t[at++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool string(std::string& out) {
        ++at; // the opening quote
        for (;;) {
            if (at >= t.size()) return fail("a string is not closed");
            const unsigned char c = static_cast<unsigned char>(t[at++]);
            if (c == '"') return true;
            if (c < 0x20) return fail("a line break or control character inside a string");
            if (c != '\\') { out += static_cast<char>(c); continue; }
            if (at >= t.size()) return fail("a string is not closed");
            const char e = t[at++];
            switch (e) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                unsigned cp = 0;
                if (!hex4(cp)) return fail("a bad \\u escape");
                if (cp >= 0xD800 && cp <= 0xDBFF) { // a surrogate pair
                    unsigned low = 0;
                    if (!literal("\\u") || !hex4(low) || low < 0xDC00 || low > 0xDFFF) return fail("a bad \\u surrogate pair");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return fail("a bad \\u surrogate pair");
                }
                put_utf8(out, cp);
                break;
            }
            default: return fail("an unknown escape in a string");
            }
        }
    }
    bool number(Json& out) {
        const std::size_t start = at;
        if (t[at] == '-') ++at;
        if (at >= t.size() || !(t[at] >= '0' && t[at] <= '9')) return fail("a bad number");
        if (t[at] == '0') ++at;
        else while (at < t.size() && t[at] >= '0' && t[at] <= '9') ++at;
        bool whole = true;
        if (at < t.size() && t[at] == '.') {
            whole = false;
            ++at;
            if (at >= t.size() || !(t[at] >= '0' && t[at] <= '9')) return fail("a bad number");
            while (at < t.size() && t[at] >= '0' && t[at] <= '9') ++at;
        }
        if (at < t.size() && (t[at] == 'e' || t[at] == 'E')) {
            whole = false;
            ++at;
            if (at < t.size() && (t[at] == '+' || t[at] == '-')) ++at;
            if (at >= t.size() || !(t[at] >= '0' && t[at] <= '9')) return fail("a bad number");
            while (at < t.size() && t[at] >= '0' && t[at] <= '9') ++at;
        }
        const std::string text = t.substr(start, at - start);
        if (whole) {
            errno = 0;
            char* end = nullptr;
            const long long v = std::strtoll(text.c_str(), &end, 10);
            if (errno == 0 && end && *end == 0) { out = Json::make(Json::integer); out.i = v; return true; }
        }
        out = Json::make(Json::number);
        out.d = std::strtod(text.c_str(), nullptr);
        return true;
    }
    bool value(Json& out, int depth) {
        if (depth > max_read_depth) return fail("nested more than 160 deep");
        space();
        if (at >= t.size()) return fail("a value is missing");
        const char c = t[at];
        if (c == '{') {
            ++at;
            out = Json::make(Json::object);
            space();
            if (at < t.size() && t[at] == '}') { ++at; return true; }
            std::unordered_map<std::string, std::size_t> index; // key -> position in members
            for (;;) {
                space();
                if (at >= t.size() || t[at] != '"') return fail("expected a key in quotes");
                std::string key;
                if (!string(key)) return false;
                space();
                if (at >= t.size() || t[at] != ':') return fail("expected ':'");
                ++at;
                Json v;
                if (!value(v, depth + 1)) return false;
                const auto found = index.find(key);
                if (found != index.end()) out.members[found->second].second = std::move(v); // a repeated key: the last one counts
                else {
                    index.emplace(key, out.members.size());
                    out.members.emplace_back(std::move(key), std::move(v));
                }
                space();
                if (at < t.size() && t[at] == ',') { ++at; continue; }
                if (at < t.size() && t[at] == '}') { ++at; return true; }
                return fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            ++at;
            out = Json::make(Json::array);
            space();
            if (at < t.size() && t[at] == ']') { ++at; return true; }
            for (;;) {
                Json v;
                if (!value(v, depth + 1)) return false;
                out.items.push_back(std::move(v));
                space();
                if (at < t.size() && t[at] == ',') { ++at; continue; }
                if (at < t.size() && t[at] == ']') { ++at; return true; }
                return fail("expected ',' or ']'");
            }
        }
        if (c == '"') { out = Json::make(Json::string); return string(out.s); }
        if (c == '-' || (c >= '0' && c <= '9')) return number(out);
        if (literal("true")) { out = Json::make(Json::boolean); out.b = true; return true; }
        if (literal("false")) { out = Json::make(Json::boolean); return true; }
        if (literal("null")) { out = Json(); return true; }
        return fail("an unexpected character");
    }
};

// ---------------------------------------------------------------- writing
void dump_string(std::string& out, const std::string& s) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (c < 0x20) {
                char esc[8];
                sprintf_s(esc, "\\u%04x", c);
                out += esc;
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    out += '"';
}
void dump_number(std::string& out, double d) {
    if (!std::isfinite(d)) { out += "null"; return; } // JSON has no NaN or infinity
    char text[40];
    sprintf_s(text, "%.15g", d);
    if (std::strtod(text, nullptr) != d) sprintf_s(text, "%.17g", d);
    out += text;
    if (!std::strpbrk(text, ".eE")) out += ".0"; // stays a decimal number when read again
}
void dump(std::string& out, const Json& v, bool pretty, int indent) {
    auto newline = [&](int level) {
        if (!pretty) return;
        out += '\n';
        out.append(static_cast<std::size_t>(level) * 2, ' ');
    };
    switch (v.type) {
    case Json::null: out += "null"; break;
    case Json::boolean: out += v.b ? "true" : "false"; break;
    case Json::integer: out += std::to_string(v.i); break;
    case Json::number: dump_number(out, v.d); break;
    case Json::string: dump_string(out, v.s); break;
    case Json::array:
        if (v.items.empty()) { out += "[]"; break; }
        out += '[';
        for (std::size_t k = 0; k < v.items.size(); ++k) {
            if (k) out += ',';
            newline(indent + 1);
            dump(out, v.items[k], pretty, indent + 1);
        }
        newline(indent);
        out += ']';
        break;
    case Json::object:
        if (v.members.empty()) { out += "{}"; break; }
        out += '{';
        for (std::size_t k = 0; k < v.members.size(); ++k) {
            if (k) out += ',';
            newline(indent + 1);
            dump_string(out, v.members[k].first);
            out += pretty ? ": " : ":";
            dump(out, v.members[k].second, pretty, indent + 1);
        }
        newline(indent);
        out += '}';
        break;
    }
}

// ---------------------------------------------------------------- paths
struct Step { bool index; std::string key; std::size_t at; };
bool split_path(const std::string& path, std::vector<Step>& steps) {
    steps.clear();
    std::size_t p = 0;
    while (p < path.size()) {
        if (path[p] == '[') {
            const std::size_t close = path.find(']', p);
            if (close == std::string::npos || close == p + 1 || close - p > 10) return false;
            std::size_t n = 0;
            for (std::size_t k = p + 1; k < close; ++k) {
                if (path[k] < '0' || path[k] > '9') return false;
                n = n * 10 + static_cast<std::size_t>(path[k] - '0');
            }
            steps.push_back({true, std::string(), n});
            p = close + 1;
            if (p < path.size() && path[p] != '.' && path[p] != '[') return false;
            if (p < path.size() && path[p] == '.') { ++p; if (p >= path.size() || path[p] == '.' || path[p] == '[') return false; }
            continue;
        }
        std::size_t end = p;
        while (end < path.size() && path[end] != '.' && path[end] != '[' && path[end] != ']') ++end;
        if (end == p || (end < path.size() && path[end] == ']')) return false;
        steps.push_back({false, path.substr(p, end - p), 0});
        p = end;
        if (p < path.size() && path[p] == '.') { ++p; if (p >= path.size() || path[p] == '.' || path[p] == '[') return false; }
    }
    return steps.size() <= static_cast<std::size_t>(max_depth);
}

std::mutex file_lock;
std::wstring folder;

std::wstring file_path(const char* name, const wchar_t* extension) {
    std::wstring p = folder;
    for (const char* c = name; *c; ++c) p.push_back(*c == '/' ? L'\\' : static_cast<wchar_t>(*c));
    return p + extension;
}
// Windows' device names (con, nul, aux, prn, com1-9, lpt1-9) are not files, with any extension.
bool device_name(const std::string& part) {
    std::string base = part.substr(0, part.find('.'));
    for (char& c : base) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (base == "con" || base == "nul" || base == "aux" || base == "prn") return true;
    return base.size() == 4 && (base.compare(0, 3, "com") == 0 || base.compare(0, 3, "lpt") == 0) && base[3] >= '1' && base[3] <= '9';
}
bool valid_part(const std::string& part) {
    if (part.empty() || part[0] == '.' || part.back() == '.' || device_name(part)) return false;
    for (char c : part)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) return false;
    return true;
}
bool valid_folder(const char* name, bool allow_empty) {
    if (!name) return false;
    const std::string n = name;
    if (n.empty()) return allow_empty;
    if (n.size() > 200) return false;
    std::size_t start = 0;
    int parts = 0;
    for (;;) {
        const std::size_t slash = n.find('/', start);
        if (!valid_part(n.substr(start, slash == std::string::npos ? std::string::npos : slash - start)) || ++parts > 8) return false;
        if (slash == std::string::npos) return true;
        start = slash + 1;
    }
}
}

bool json_parse(const std::string& text, Json& out, std::string& error) {
    std::string body = text;
    if (body.size() >= 3 && body.compare(0, 3, "\xEF\xBB\xBF") == 0) body.erase(0, 3);
    Parser p(body);
    Json v;
    if (!p.value(v, 0)) { error = p.error; return false; }
    p.space();
    if (p.at != body.size()) { p.fail("more text after the value"); error = p.error; return false; }
    out = std::move(v);
    error.clear();
    return true;
}

std::string json_dump(const Json& value, bool pretty) {
    std::string out;
    dump(out, value, pretty, 0);
    if (pretty) out += '\n';
    return out;
}

bool json_path_valid(const std::string& path) {
    std::vector<Step> steps;
    return split_path(path, steps);
}

const Json* json_path_get(const Json& root, const std::string& path) {
    std::vector<Step> steps;
    if (!split_path(path, steps)) return nullptr;
    const Json* at = &root;
    for (const Step& s : steps) {
        if (s.index) {
            if (at->type != Json::array || s.at >= at->items.size()) return nullptr;
            at = &at->items[s.at];
        } else {
            if (at->type != Json::object) return nullptr;
            at = at->member(s.key);
            if (!at) return nullptr;
        }
    }
    return at;
}

bool json_path_set(Json& root, const std::string& path, const Json& value) {
    std::vector<Step> steps;
    if (!split_path(path, steps)) return false;
    Json* at = &root;
    for (const Step& s : steps) {
        if (s.index) {
            if (at->type == Json::null) *at = Json::make(Json::array);
            if (at->type != Json::array || s.at > at->items.size()) return false;
            if (s.at == at->items.size()) at->items.emplace_back();
            at = &at->items[s.at];
        } else {
            if (at->type == Json::null) *at = Json::make(Json::object);
            if (at->type != Json::object) return false;
            Json* m = at->member(s.key);
            if (!m) {
                at->members.emplace_back(s.key, Json());
                m = &at->members.back().second;
            }
            at = m;
        }
    }
    *at = value;
    return true;
}

bool json_path_remove(Json& root, const std::string& path) {
    std::vector<Step> steps;
    if (!split_path(path, steps)) return false;
    if (steps.empty()) {
        if (root.type == Json::null) return false;
        root = Json();
        return true;
    }
    Json* parent = &root;
    for (std::size_t k = 0; k + 1 < steps.size(); ++k) {
        const Step& s = steps[k];
        if (s.index) {
            if (parent->type != Json::array || s.at >= parent->items.size()) return false;
            parent = &parent->items[s.at];
        } else {
            if (parent->type != Json::object) return false;
            parent = parent->member(s.key);
            if (!parent) return false;
        }
    }
    const Step& last = steps.back();
    if (last.index) {
        if (parent->type != Json::array || last.at >= parent->items.size()) return false;
        parent->items.erase(parent->items.begin() + static_cast<std::ptrdiff_t>(last.at));
        return true;
    }
    if (parent->type != Json::object) return false;
    for (auto it = parent->members.begin(); it != parent->members.end(); ++it)
        if (it->first == last.key) { parent->members.erase(it); return true; }
    return false;
}

void set_json_folder(const std::wstring& f) {
    std::lock_guard<std::mutex> g(file_lock);
    folder = f;
    if (!folder.empty() && folder.back() != L'\\' && folder.back() != L'/') folder.push_back(L'\\');
}

bool valid_json_name(const char* name) { return valid_folder(name, false); }

JsonRead json_read_file(const char* name, Json& out, std::string& error) {
    error.clear();
    if (!valid_json_name(name)) return JsonRead::bad_name;
    std::string text;
    {
        std::lock_guard<std::mutex> g(file_lock);
        if (folder.empty()) return JsonRead::missing;
        HANDLE h = CreateFileW(file_path(name, L".json").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return JsonRead::missing;
        LARGE_INTEGER size = {};
        bool ok = GetFileSizeEx(h, &size) && size.QuadPart <= static_cast<LONGLONG>(max_file);
        if (ok && size.QuadPart > 0) {
            text.resize(static_cast<std::size_t>(size.QuadPart));
            DWORD got = 0;
            ok = ReadFile(h, &text[0], static_cast<DWORD>(text.size()), &got, nullptr) && got == text.size();
        }
        CloseHandle(h);
        if (!ok) { error = "the file could not be read (or is larger than 4 MB)"; return JsonRead::invalid; }
    }
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) { out = Json(); return JsonRead::ok; } // an empty file: null
    return json_parse(text, out, error) ? JsonRead::ok : JsonRead::invalid;
}

bool json_write_file(const char* name, const Json& value, bool pretty) {
    if (!valid_json_name(name)) return false;
    const std::string text = json_dump(value, pretty);
    if (text.size() > max_file) return false;
    std::lock_guard<std::mutex> g(file_lock);
    if (folder.empty()) return false;
    // The folders on the way.
    CreateDirectoryW(folder.c_str(), nullptr);
    const std::string n = name;
    for (std::size_t slash = n.find('/'); slash != std::string::npos; slash = n.find('/', slash + 1))
        CreateDirectoryW(file_path(n.substr(0, slash).c_str(), L"").c_str(), nullptr);
    const std::wstring path = file_path(name, L".json");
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

bool json_list_files(const char* folder_name, std::vector<std::string>& out) {
    out.clear();
    if (!valid_folder(folder_name, true)) return false;
    std::lock_guard<std::mutex> g(file_lock);
    if (folder.empty()) return false;
    const std::wstring pattern = (*folder_name ? file_path(folder_name, L"\\") : folder) + L"*.json";
    WIN32_FIND_DATAW found = {};
    HANDLE h = FindFirstFileW(pattern.c_str(), &found);
    if (h == INVALID_HANDLE_VALUE) return true; // no folder, or no files: none
    do {
        if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring w = found.cFileName;
        if (w.size() <= 5) continue;
        w.resize(w.size() - 5); // ".json"
        std::string name;
        bool ascii = true;
        for (wchar_t c : w) { if (c > 0x7F) ascii = false; name.push_back(static_cast<char>(c)); }
        if (ascii && valid_part(name)) out.push_back(name);
    } while (FindNextFileW(h, &found));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return true;
}
}
