#ifndef BLSE_GAME_FILES_H
#define BLSE_GAME_FILES_H
// The game's file system (b0.5.35; reading moved here from camera_sound.cpp): files are found the way
// the game finds them, in its folders and its .vpk packs, the mod's folder first.
//
// filesystem_stdio.dll, one object behind both VBaseFileSystem002 and VFileSystem005 (vtable
// 0x1001d1e8 in the analyzed file): slot 0 Open(name, options, path_id) (ret 0xc), 1 Close(handle),
// 2 Read(buffer, size, handle) (ret 0xc), 6 Size(handle) (named by their "FS: Tried to ... NULL file
// handle" messages); 22 FindFirst(wildcard, &find_handle) (ret 8, returns the first name or null),
// 23 FindNext(find_handle), 25 FindClose(find_handle) (the order of Source's IFileSystem; they call
// FindFirstFileA, FindNextFileA and FindClose). Each function's code is checked once.
#include <windows.h>
#include <cstddef>
#include <string>
#include <vector>
namespace blse {
// Main thread only (the thread that bound it). False if the file system differs.
bool game_files_available();
// Reads up to `size` bytes from the start of a file; its whole size in `total`. -1 if it cannot be opened.
int read_game_file_start(const char* path, unsigned char* out, int size, unsigned& total);
// The whole file if it is at most `limit` bytes. False if missing, larger, or unavailable.
bool read_game_file(const char* path, std::string& out, std::size_t limit);
// Names (not paths) matching a wildcard such as "vdata/items/*.txt", each once (case-insensitive),
// at most 8192. False if unavailable.
bool find_game_files(const char* wildcard, std::vector<std::string>& out);
// For tests: binds to these functions instead (null unbinds).
struct GameFileFunctions {
    void* (*open)(const char* path);
    void (*close)(void* handle);
    int (*read)(void* buffer, int size, void* handle);
    unsigned (*size)(void* handle);
    const char* (*find_first)(const char* wildcard, int* handle);
    const char* (*find_next)(int handle);
    void (*find_close)(int handle);
};
void set_game_file_functions(const GameFileFunctions* functions, unsigned long thread);
}
#endif
