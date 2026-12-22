// Which folders exist in each mod folder (Bin\loader\blse\mods\<mod>), kept current by a Windows
// change notification. The mod folders are the file system's last search paths, so every game file
// that exists nowhere was also tried in every mod folder: one failed disk open per mod. A mod without
// the file's folder cannot have the file, and that is answered here without touching the disk.
#ifndef BLSE_MOD_FOLDERS_H
#define BLSE_MOD_FOLDERS_H
#include <string>
#include <unordered_set>
#include <vector>
#include <windows.h>
namespace blse {
class ModFolders {
public:
    ModFolders() = default;
    ~ModFolders();
    ModFolders(const ModFolders&) = delete;
    ModFolders& operator=(const ModFolders&) = delete;
    // Reads the folders of every mod and starts watching `mods_root` (which holds them all). False if
    // the folders cannot be watched: may_have() then always says yes.
    bool start(const std::wstring& mods_root, const std::vector<std::wstring>& mods);
    // False only if mod `mod` certainly has no file with this game path, because the folder it would be
    // in does not exist there. Anything unusual (absolute or odd paths, short names, links) is a yes.
    bool may_have(std::size_t mod, const char* game_path);
    bool active() const { return watch_ != INVALID_HANDLE_VALUE; }
    std::size_t folder_count() const;
    unsigned rescans() const { return rescans_; }
private:
    struct Mod {
        std::wstring dir;
        std::unordered_set<std::string> folders; // game paths of its folders (lower case, '/')
        bool unknown = false;                    // has links, or could not be read: always "may have"
    };
    static void scan(Mod& mod);
    bool refresh(); // after a change: reads the folders again; false if watching ended
    std::vector<Mod> mods_;
    HANDLE watch_ = INVALID_HANDLE_VALUE;
    unsigned rescans_ = 0;
    SRWLOCK lock_ = SRWLOCK_INIT;
};
}
#endif
