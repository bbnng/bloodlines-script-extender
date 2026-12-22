#include "mod_folders.h"
#include "mod_paths.h"
#include <cstring>
namespace blse {
namespace {
constexpr std::size_t max_folders = 20000; // per mod; more: not followed
constexpr unsigned max_rescans = 200;      // a mod that keeps making folders: watching is not worth it
struct ReadLock {
    explicit ReadLock(SRWLOCK& l) : lock(l) { AcquireSRWLockShared(&lock); }
    ~ReadLock() { ReleaseSRWLockShared(&lock); }
    SRWLOCK& lock;
};
struct WriteLock {
    explicit WriteLock(SRWLOCK& l) : lock(l) { AcquireSRWLockExclusive(&lock); }
    ~WriteLock() { ReleaseSRWLockExclusive(&lock); }
    SRWLOCK& lock;
};
bool plain(const char* text) {
    for (; *text; ++text)
        if (static_cast<unsigned char>(*text) >= 0x80 || *text == '~') return false; // code pages, short names
    return true;
}
}

ModFolders::~ModFolders() {
    if (watch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(watch_);
}

void ModFolders::scan(Mod& mod) {
    mod.folders.clear();
    mod.unknown = false;
    const DWORD own = GetFileAttributesW(mod.dir.c_str());
    if (own == INVALID_FILE_ATTRIBUTES || !(own & FILE_ATTRIBUTE_DIRECTORY) || (own & FILE_ATTRIBUTE_REPARSE_POINT)) {
        mod.unknown = true;
        return;
    }
    std::vector<std::pair<std::wstring, std::string>> todo = {{mod.dir, std::string()}};
    while (!todo.empty()) {
        const std::pair<std::wstring, std::string> at = todo.back();
        todo.pop_back();
        WIN32_FIND_DATAW d;
        const HANDLE h = FindFirstFileW((at.first + L"\\*").c_str(), &d);
        if (h == INVALID_HANDLE_VALUE) { mod.unknown = true; return; }
        do {
            if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !std::wcscmp(d.cFileName, L".") || !std::wcscmp(d.cFileName, L"..")) continue;
            // A change behind a link does not reach the notification.
            if ((d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || mod.folders.size() >= max_folders) {
                FindClose(h);
                mod.unknown = true;
                return;
            }
            std::string name;
            bool ascii = true;
            for (const wchar_t* c = d.cFileName; *c; ++c) {
                if (*c >= 0x80) { ascii = false; break; }
                name += static_cast<char>(*c >= L'A' && *c <= L'Z' ? *c - L'A' + L'a' : *c);
            }
            if (!ascii) continue; // paths with such names are never answered here
            const std::string path = at.second.empty() ? name : at.second + '/' + name;
            mod.folders.insert(path);
            todo.push_back({at.first + L"\\" + d.cFileName, path});
        } while (FindNextFileW(h, &d));
        const DWORD end = GetLastError();
        FindClose(h);
        if (end != ERROR_NO_MORE_FILES) { mod.unknown = true; return; }
    }
}

bool ModFolders::start(const std::wstring& mods_root, const std::vector<std::wstring>& mods) {
    WriteLock lock(lock_);
    if (watch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(watch_);
    mods_.clear();
    rescans_ = 0;
    // The watch first: a folder made while reading is then a change, not a miss.
    watch_ = FindFirstChangeNotificationW(mods_root.c_str(), TRUE, FILE_NOTIFY_CHANGE_DIR_NAME);
    if (watch_ == INVALID_HANDLE_VALUE) return false;
    for (const auto& dir : mods) {
        mods_.push_back(Mod());
        mods_.back().dir = dir;
        scan(mods_.back());
    }
    return true;
}

bool ModFolders::refresh() {
    WriteLock lock(lock_);
    if (watch_ == INVALID_HANDLE_VALUE) return false;
    if (WaitForSingleObject(watch_, 0) != WAIT_OBJECT_0) return true; // another thread was here first
    if (++rescans_ > max_rescans || !FindNextChangeNotification(watch_)) {
        FindCloseChangeNotification(watch_);
        watch_ = INVALID_HANDLE_VALUE;
        return false;
    }
    for (auto& m : mods_) scan(m);
    return true;
}

bool ModFolders::may_have(std::size_t mod, const char* game_path) {
    char key[max_game_path + 1];
    if (!game_path || !normalize_game_path(game_path, key) || !plain(key)) return true;
    char* slash = std::strrchr(key, '/');
    if (!slash) return true; // directly in the mod folder
    *slash = 0;
    for (;;) {
        bool changed = false;
        {
            ReadLock lock(lock_);
            if (watch_ == INVALID_HANDLE_VALUE || mod >= mods_.size()) return true;
            changed = WaitForSingleObject(watch_, 0) == WAIT_OBJECT_0;
            if (!changed) return mods_[mod].unknown || mods_[mod].folders.count(key) != 0;
        }
        if (!refresh()) return true;
    }
}

std::size_t ModFolders::folder_count() const {
    std::size_t n = 0;
    for (const auto& m : mods_) n += m.folders.size();
    return n;
}
}
