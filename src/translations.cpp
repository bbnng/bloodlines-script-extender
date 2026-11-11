#include "translations.h"
#include "ini_files.h"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

namespace blse {
namespace {
std::mutex lock;
std::wstring folder;
std::string language;
bool language_known = false;
std::string test_language;
struct Loaded { bool found = false; std::vector<TranslationEntry> entries; std::map<std::string, std::size_t> index; };
std::map<std::string, Loaded> files; // "<mod>_<language>" in lower case
std::map<std::string, std::map<std::string, std::string>> every_mod; // language -> key -> text (all files)
constexpr std::size_t max_file = 4 * 1024 * 1024;

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string normal_key(const char* key) {
    std::string k = key ? key : "";
    if (!k.empty() && k[0] == '$') k.erase(0, 1);
    return lower(k);
}
bool valid_key(const char* key) {
    const std::string k = normal_key(key);
    if (k.empty() || k.size() > 255) return false;
    for (unsigned char c : k)
        if (c < 0x21 || c == '=') return false;
    return true;
}
std::string utf16_to_utf8(const wchar_t* w, int n) {
    if (n <= 0) return std::string();
    const int size = WideCharToMultiByte(CP_UTF8, 0, w, n, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(size > 0 ? size : 0), '\0');
    if (size > 0) WideCharToMultiByte(CP_UTF8, 0, w, n, &s[0], size, nullptr, nullptr);
    return s;
}
std::string trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}
std::string unescape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char n = s[i + 1];
            if (n == 'n') { out += '\n'; ++i; continue; }
            if (n == 't') { out += '\t'; ++i; continue; }
            if (n == '\\') { out += '\\'; ++i; continue; }
        }
        out += s[i];
    }
    return out;
}
std::string read_file(const std::wstring& path, bool& found) {
    found = false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return std::string();
    std::string data;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(f, &size) && size.QuadPart >= 0 && static_cast<unsigned long long>(size.QuadPart) <= max_file) {
        data.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD got = 0;
        if (data.empty() || (ReadFile(f, &data[0], static_cast<DWORD>(data.size()), &got, nullptr) && got == data.size())) found = true;
        else data.clear();
    }
    CloseHandle(f);
    return data;
}
std::wstring widen(const std::string& s) {
    std::wstring w;
    for (unsigned char c : s) w += static_cast<wchar_t>(c); // names are ASCII (checked)
    return w;
}
void find_language() {
    if (language_known) return;
    language_known = true;
    if (!test_language.empty()) { language = test_language; return; }
    std::string setting;
    if (ini_get("blse", "Translations", "language", setting)) setting = lower(trim(setting));
    else ini_set("blse", "Translations", "language", "auto"); // so players can find the setting
    bool ok = !setting.empty() && setting != "auto" && setting.size() <= 32;
    for (char c : setting)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') ok = false;
    language = ok ? setting : language_name(PRIMARYLANGID(GetUserDefaultUILanguage()));
}
// Every mod's keys for a language (read at the first use): translations\*_<lang>.txt in name order,
// the first file with a key wins. Lock held.
const std::map<std::string, std::string>& every_mod_keys(const std::string& lang) {
    auto it = every_mod.find(lang);
    if (it != every_mod.end()) return it->second;
    auto& keys = every_mod[lang];
    if (folder.empty()) return keys;
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW found = {};
    HANDLE h = FindFirstFileW((folder + L"*_" + widen(lang) + L".txt").c_str(), &found);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) names.push_back(found.cFileName);
        } while (FindNextFileW(h, &found));
        FindClose(h);
    }
    std::sort(names.begin(), names.end());
    for (const auto& n : names) {
        bool ok = false;
        const std::string bytes = read_file(folder + n, ok);
        if (!ok) continue;
        // In one file the later line wins (as for a mod's own file); across files the first file stays.
        std::map<std::string, std::string> one;
        for (const auto& e : parse_translations(bytes)) one[e.key] = e.text;
        keys.insert(one.begin(), one.end());
    }
    return keys;
}

// The loaded file `<mod>_<lang>` (read at the first use). Lock held.
const Loaded& file_for(const std::string& mod, const std::string& lang) {
    const std::string name = lower(mod) + "_" + lang;
    auto it = files.find(name);
    if (it != files.end()) return it->second;
    Loaded& l = files[name];
    if (folder.empty()) return l;
    const std::string bytes = read_file(folder + widen(mod + "_" + lang + ".txt"), l.found);
    if (!l.found) return l;
    l.entries = parse_translations(bytes);
    for (std::size_t i = 0; i < l.entries.size(); ++i) l.index[l.entries[i].key] = i; // later lines win
    return l;
}
}

std::vector<TranslationEntry> parse_translations(const std::string& bytes) {
    std::string text;
    if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xFE) {
        const int n = static_cast<int>((bytes.size() - 2) / 2);
        std::wstring w(static_cast<std::size_t>(n), L'\0');
        if (n) std::memcpy(&w[0], bytes.data() + 2, static_cast<std::size_t>(n) * 2);
        text = utf16_to_utf8(w.c_str(), n);
    } else if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF && static_cast<unsigned char>(bytes[1]) == 0xBB &&
               static_cast<unsigned char>(bytes[2]) == 0xBF) {
        text = bytes.substr(3);
    } else {
        text = bytes;
    }
    std::vector<TranslationEntry> out;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        const std::string t = trim(line);
        if (t.empty() || t[0] == ';' || t[0] == '#' || t.compare(0, 2, "//") == 0) continue;
        std::size_t sep = line.find('\t');
        const std::size_t eq = line.find('=');
        if (sep == std::string::npos || (eq != std::string::npos && eq < sep)) sep = eq;
        if (sep == std::string::npos) continue;
        const std::string key = trim(line.substr(0, sep));
        if (!valid_key(key.c_str())) continue;
        out.push_back({normal_key(key.c_str()), unescape(trim(line.substr(sep + 1)))});
    }
    return out;
}

const char* language_name(unsigned id) {
    switch (id) {
    case LANG_GERMAN: return "german";
    case LANG_FRENCH: return "french";
    case LANG_SPANISH: return "spanish";
    case LANG_ITALIAN: return "italian";
    case LANG_RUSSIAN: return "russian";
    case LANG_UKRAINIAN: return "ukrainian";
    case LANG_POLISH: return "polish";
    case LANG_CZECH: return "czech";
    case LANG_HUNGARIAN: return "hungarian";
    case LANG_PORTUGUESE: return "portuguese";
    case LANG_DUTCH: return "dutch";
    case LANG_SWEDISH: return "swedish";
    case LANG_TURKISH: return "turkish";
    case LANG_JAPANESE: return "japanese";
    case LANG_KOREAN: return "korean";
    case LANG_CHINESE: return "chinese";
    default: return "english";
    }
}

void set_translations_folder(const std::wstring& f) {
    std::lock_guard<std::mutex> g(lock);
    folder = f;
    files.clear();
    every_mod.clear();
}

void reload_translations() {
    std::lock_guard<std::mutex> g(lock);
    language_known = false;
    files.clear();
    every_mod.clear();
}

std::string translation_language() {
    std::lock_guard<std::mutex> g(lock);
    find_language();
    return language;
}

namespace {
// One key of `mod` ("" every mod) without placeholders; lock held.
bool lookup(const std::string& mod, const std::string& k, std::string& out) {
    for (const std::string& lang : {language, std::string("english")}) {
        if (mod.empty()) {
            const auto& keys = every_mod_keys(lang);
            auto it = keys.find(k);
            if (it != keys.end()) { out = it->second; return true; }
        } else {
            const Loaded& l = file_for(mod, lang);
            auto it = l.index.find(k);
            if (it != l.index.end()) { out = l.entries[it->second].text; return true; }
        }
        if (lang == "english") break;
    }
    return false;
}
// A text with placeholders; lock held. False if its key has no translation.
bool translate_with_params(const std::string& mod, const std::string& text, std::string& out, int depth) {
    std::string key;
    std::vector<std::string> params;
    if (depth > 4 || !split_placeholders(text, key, params) || !valid_key(key.c_str())) return false;
    std::string templ;
    if (!lookup(mod, normal_key(key.c_str()), templ)) return false;
    for (auto& p : params) {
        std::string t;
        if (!p.empty() && p[0] == '$' && translate_with_params(mod, p, t, depth + 1)) p = t;
    }
    out = fill_placeholders(templ, params);
    return true;
}
}

bool translate(const char* mod, const char* key, std::string& out) {
    if (!mod || !valid_ini_name(mod) || !key) return false;
    std::string bare;
    std::vector<std::string> params;
    if (!split_placeholders(key, bare, params) || !valid_key(bare.c_str())) return false;
    std::lock_guard<std::mutex> g(lock);
    find_language();
    if (translate_with_params(mod, key, out, 0)) return true;
    out = bare[0] == '$' ? bare.substr(1) : bare;
    return true;
}

bool translate_text(const char* text, std::string& out) {
    if (!text || text[0] != '$') return false;
    std::lock_guard<std::mutex> g(lock);
    find_language();
    return translate_with_params(std::string(), text, out, 0);
}

std::string ui_text(const char* text) {
    if (!text) return std::string();
    std::string out;
    try {
        if (text[0] == '$' && translate_text(text, out)) return out;
    } catch (...) {}
    return text;
}

std::string fill_placeholders(const std::string& templ, const std::vector<std::string>& params) {
    std::string out;
    std::size_t next = 0;
    for (std::size_t i = 0; i < templ.size(); ++i) {
        if (templ[i] == '{' && i + 1 < templ.size() && templ[i + 1] == '}' && next < params.size()) {
            out += params[next++];
            ++i;
        } else {
            out += templ[i];
        }
    }
    return out;
}

bool split_placeholders(const std::string& text, std::string& key, std::vector<std::string>& params) {
    params.clear();
    const std::size_t open = text.find('{');
    key = text.substr(0, open);
    if (open == std::string::npos) return text.find('}') == std::string::npos;
    std::size_t i = open;
    while (i < text.size()) {
        if (text[i] != '{') return false; // only {...} groups after the key
        const std::size_t close = text.find('}', i);
        if (close == std::string::npos || text.find('{', i + 1) < close) return false;
        params.push_back(text.substr(i + 1, close - i - 1));
        i = close + 1;
    }
    return true;
}

bool translation_keys(const char* mod, std::vector<std::string>& out) {
    out.clear();
    if (!mod || !valid_ini_name(mod)) return false;
    std::lock_guard<std::mutex> g(lock);
    find_language();
    const Loaded* l = &file_for(mod, language);
    if (!l->found) l = &file_for(mod, "english");
    std::set<std::string> seen;
    for (const auto& e : l->entries)
        if (seen.insert(e.key).second) out.push_back(e.key);
    return true;
}

void set_translation_language_for_tests(const char* lang) {
    std::lock_guard<std::mutex> g(lock);
    test_language = lang ? lang : "";
    language_known = false;
    files.clear();
}
}
