// Loads blse.vtm in a plain process (no game modules) and checks it degrades gracefully,
// then simulates an engine restart.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    wchar_t full[MAX_PATH];
    if (!GetFullPathNameW(argv[1], MAX_PATH, full, nullptr)) return 3;
    std::wstring dir(full);
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
    const std::wstring log_path = dir + L"blse\\blse.log";
    HMODULE runtime = LoadLibraryW(full);
    if (!runtime) return 4;
    auto loaded_vampire = reinterpret_cast<void (__cdecl*)()>(GetProcAddress(runtime, "loaded_vampire"));
    if (!loaded_vampire) return 5;
    loaded_vampire();
    loaded_vampire();
    HANDLE f = CreateFileW(log_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return 6;
    char buf[8192] = {}; DWORD n = 0;
    ReadFile(f, buf, sizeof(buf) - 1, &n, nullptr);
    CloseHandle(f);
    const char* expected[] = {"BLSE 0.6.3 starting", "build profile: unknown", "Python: vampire_python21.dll is not loaded",
                              "0 plugin(s) loaded", "startup complete", "engine restart #1"};
    for (const char* e : expected) if (!std::strstr(buf, e)) { std::printf("runtime smoke: missing log line '%s'\n%s", e, buf); return 7; }
    std::puts("runtime smoke test passed");
    return 0;
}
