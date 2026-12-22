#include "script_loader.h"
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>
namespace blse {
namespace {
constexpr int py_file_input = 257;

std::string utf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "?";
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    s.resize(static_cast<std::size_t>(n - 1));
    return s;
}

bool read_file(const std::wstring& path, std::string& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size = {};
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart >= 0 && static_cast<unsigned long long>(size.QuadPart) <= max_script_size;
    if (ok) {
        out.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD got = 0;
        ok = out.empty() || (ReadFile(f, &out[0], static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size());
    }
    CloseHandle(f);
    return ok;
}

// Reports the pending Python error of a failed script, never letting SystemExit quit the game.
void report(const py::Api& py, const std::string& name, const char* stage, void (*log)(const char*)) {
    char line[200];
    sprintf_s(line, "script %.64s.py: %s failed (traceback printed to the game console)", name.c_str(), stage);
    log(line);
    if (py.ErrExceptionMatches(*py.ExcSystemExit)) log("  SystemExit from a script was ignored");
    else py.ErrPrint();
    py.ErrClear();
}

// Runs one script. Returns true on success.
bool run_one(const py::Api& py, const std::wstring& path, const std::string& name, std::string source, void (*log)(const char*)) {
    char line[200];
    if (!normalize_source(source)) {
        sprintf_s(line, "script %.64s.py: contains NUL bytes; skipped", name.c_str());
        log(line);
        return false;
    }
    const std::string module_name = script_module_prefix + name;
    py::Object* modules = py.ImportGetModuleDict();
    if (!modules) { py.ErrClear(); return false; }
    // A module of this name that BLSE did not create this engine start would be replaced; the
    // name prefix makes a clash with game modules impossible, so an existing one is a re-run.
    py::Object* module = py.ImportAddModule(module_name.c_str()); // borrowed
    py::Object* globals = module ? py.ModuleGetDict(module) : nullptr;
    if (!globals) { report(py, name, "module creation", log); return false; }
    py::Object* builtins = py.ImportImportModule("__builtin__");
    py::Object* file = py.StringFromString(utf8(path).c_str());
    const bool prepared = builtins && file && py.DictSetItemString(globals, "__builtins__", builtins) == 0 &&
                          py.DictSetItemString(globals, "__file__", file) == 0;
    py::decref(builtins);
    py::decref(file);
    if (!prepared) { report(py, name, "module setup", log); py.DictDelItemString(modules, module_name.c_str()); py.ErrClear(); return false; }

    const std::string filename = utf8(path);
    py::Object* code = py.CompileString(source.c_str(), filename.c_str(), py_file_input);
    py::Object* result = code ? py.EvalCode(code, globals, globals) : nullptr;
    const char* stage = code ? "running" : "compiling";
    py::decref(code);
    if (!result) {
        report(py, name, stage, log);
        // Like a failed import: the half-initialized module is not left in sys.modules.
        if (py.DictGetItemString(modules, module_name.c_str())) py.DictDelItemString(modules, module_name.c_str());
        py.ErrClear();
        return false;
    }
    py::decref(result);
    return true;
}
bool is_ident_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
bool is_ident_char(char c) {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

std::vector<std::wstring> list_py_files(const std::wstring& base) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW data = {};
    HANDLE search = FindFirstFileW((base + L"*.py").c_str(), &data);
    if (search == INVALID_HANDLE_VALUE) return names;
    do {
        // FindFirstFile also matches "*.pyc"-like short-name aliases; require the exact extension.
        const std::wstring n = data.cFileName;
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && n.size() > 3 && !_wcsicmp(n.c_str() + n.size() - 3, L".py"))
            names.push_back(n);
    } while (FindNextFileW(search, &data));
    FindClose(search);
    std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    return names;
}
}

bool valid_script_name(const std::wstring& stem) {
    if (stem.empty() || stem.size() > 64) return false;
    for (std::size_t i = 0; i < stem.size(); ++i) {
        const wchar_t c = stem[i];
        const bool alpha = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'_';
        if (!alpha && !(i && c >= L'0' && c <= L'9')) return false;
    }
    return true;
}

bool script_is_split_aware(const std::string& source) {
    const std::size_t n = source.size();
    std::size_t i = 0;
    if (n >= 3 && static_cast<unsigned char>(source[0]) == 0xEF &&
        static_cast<unsigned char>(source[1]) == 0xBB && static_cast<unsigned char>(source[2]) == 0xBF)
        i = 3;
    while (i < n) {
        const char c = source[i];
        if (c == '#') {
            while (i < n && source[i] != '\n' && source[i] != '\r') ++i;
            continue;
        }
        if (c == '\'' || c == '"') {
            const bool triple = i + 2 < n && source[i + 1] == c && source[i + 2] == c;
            i += triple ? 3 : 1;
            const std::size_t start = i;
            bool escaped = false;
            std::size_t end = n;
            while (i < n) {
                if (escaped) { escaped = false; ++i; continue; }
                if (source[i] == '\\') { escaped = true; ++i; continue; }
                if (triple) {
                    if (i + 2 < n && source[i] == c && source[i + 1] == c && source[i + 2] == c) {
                        end = i;
                        i += 3;
                        break;
                    }
                } else {
                    if (source[i] == c) { end = i; ++i; break; }
                    if (source[i] == '\n' || source[i] == '\r') { end = i; break; }
                }
                ++i;
            }
            if (end - start == 15 && source.compare(start, 15, "blse.split_link") == 0) return true;
            continue;
        }
        if (is_ident_start(c)) {
            const std::size_t start = i;
            ++i;
            while (i < n && is_ident_char(source[i])) ++i;
            const std::size_t len = i - start;
            if ((len == 10 && source.compare(start, 10, "split_role") == 0) ||
                (len == 12 && source.compare(start, 12, "split_linked") == 0) ||
                (len == 10 && source.compare(start, 10, "split_send") == 0))
                return true;
            continue;
        }
        ++i;
    }
    return false;
}

bool directory_has_split_aware_script(const std::wstring& directory) {
    std::wstring base = directory;
    if (!base.empty() && base.back() != L'\\' && base.back() != L'/') base += L'\\';
    for (const auto& file : list_py_files(base)) {
        const std::wstring stem = file.substr(0, file.size() - 3);
        if (!valid_script_name(stem)) continue;
        std::string source;
        if (read_file(base + file, source) && script_is_split_aware(source)) return true;
    }
    return false;
}

bool normalize_source(std::string& s) {
    if (s.find('\0') != std::string::npos) return false;
    if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xEF && static_cast<unsigned char>(s[1]) == 0xBB &&
        static_cast<unsigned char>(s[2]) == 0xBF) s.erase(0, 3);
    std::string out;
    out.reserve(s.size() + 1);
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r') { out.push_back('\n'); if (i + 1 < s.size() && s[i + 1] == '\n') ++i; }
        else out.push_back(s[i]);
    }
    if (out.empty() || out.back() != '\n') out.push_back('\n');
    s.swap(out);
    return true;
}

ScriptRun run_scripts(const py::Api& py, const std::wstring& directory, void (*log)(const char*), ScriptSplitPolicy policy) {
    ScriptRun r;
    std::wstring base = directory;
    if (!base.empty() && base.back() != L'\\' && base.back() != L'/') base += L'\\';
    const std::vector<std::wstring> names = list_py_files(base);
    if (names.empty()) return r;

    for (const auto& file : names) {
        const std::wstring stem = file.substr(0, file.size() - 3);
        const std::string name = utf8(stem);
        char line[240];
        if (!valid_script_name(stem)) {
            sprintf_s(line, "script %.80s: skipped (file names must be letters, digits and '_', not starting with a digit)", utf8(file).c_str());
            log(line);
            ++r.skipped;
            continue;
        }
        if (policy == ScriptSplitPolicy::skip_all) {
            ++r.skipped;
            continue;
        }
        if (!py.IsInitialized() || py.ErrOccurred()) { log("scripts: Python is not ready; remaining scripts skipped"); break; }
        std::string source;
        if (!read_file(base + file, source)) {
            sprintf_s(line, "script %.64s.py: could not be read (or larger than 4 MiB)", name.c_str());
            log(line);
            ++r.failed;
            continue;
        }
        if (policy == ScriptSplitPolicy::split_aware_only && !script_is_split_aware(source)) {
            sprintf_s(line, "script %.64s.py: skipped in the game window's process (runs in the world process; use blse.split_role() to opt in)", name.c_str());
            log(line);
            ++r.skipped;
            continue;
        }
        if (run_one(py, base + file, name, std::move(source), log)) {
            sprintf_s(line, "script %.64s.py: ok", name.c_str());
            log(line);
            ++r.run;
        } else {
            ++r.failed;
        }
    }
    return r;
}
}
