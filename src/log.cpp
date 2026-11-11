#include "log.h"
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace blse {
namespace log {
namespace {
std::mutex lock;
HANDLE file = INVALID_HANDLE_VALUE;
std::wstring active;
bool attempted = false;
// The most recent lines, for crash reports (read there without the lock: best effort).
constexpr int ring_size = 24;
char ring[ring_size][224];
unsigned ring_next = 0;
// The file stops growing at this size (a mod logging every frame); the ring still records.
constexpr unsigned long long max_log_bytes = 64ull << 20;
unsigned long long written_bytes = 0;
bool full = false;

HANDLE create(const std::wstring& target) {
    return CreateFileW(target.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                       CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void open_locked(const std::wstring& preferred) {
    attempted = true;
    if (!preferred.empty()) {
        MoveFileExW(preferred.c_str(), (preferred + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
        file = create(preferred);
        if (file != INVALID_HANDLE_VALUE) { active = preferred; written_bytes = 0; full = false; return; }
    }
    wchar_t temp[MAX_PATH + 1];
    const DWORD n = GetTempPathW(_countof(temp), temp);
    if (!n || n >= _countof(temp)) return;
    const std::wstring fallback = std::wstring(temp) + L"BLSE.log";
    file = create(fallback);
    if (file != INVALID_HANDLE_VALUE) { active = fallback; written_bytes = 0; full = false; }
}
}

void open(const std::wstring& target) {
    std::lock_guard<std::mutex> guard(lock);
    if (file != INVALID_HANDLE_VALUE) return;
    open_locked(target);
}

void write(const char* message) {
    if (!message) return;
    SYSTEMTIME t; GetLocalTime(&t);
    char prefix[32];
    const int p = sprintf_s(prefix, "[%02u:%02u:%02u.%03u] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    std::lock_guard<std::mutex> guard(lock);
    char* slot = ring[ring_next % ring_size];
    const int prefix_length = p > 0 ? p : 0;
    std::memcpy(slot, prefix, static_cast<std::size_t>(prefix_length));
    strncpy_s(slot + prefix_length, sizeof(ring[0]) - static_cast<std::size_t>(prefix_length), message, _TRUNCATE);
    ++ring_next;
    const std::size_t length = strlen(message);
    // One call and one write per line where it fits (a mod logging every frame paid for
    // three OutputDebugString calls, each an exception inside Windows, and three writes).
    // whole: "BLSE: " (debugger output only), the time, the message, CR LF.
    char whole[1200];
    const bool joined = p > 0 && 6 + static_cast<std::size_t>(p) + length + 3 <= sizeof(whole);
    if (joined) {
        std::memcpy(whole, "BLSE: ", 6);
        std::memcpy(whole + 6, prefix, static_cast<std::size_t>(p));
        std::memcpy(whole + 6 + p, message, length);
        std::memcpy(whole + 6 + p + length, "\r\n", 3); // with the terminating NUL
        OutputDebugStringA(whole);
    } else {
        OutputDebugStringA("BLSE: "); OutputDebugStringA(message); OutputDebugStringA("\n");
    }
    if (file == INVALID_HANDLE_VALUE && !attempted) open_locked(std::wstring());
    if (file == INVALID_HANDLE_VALUE || full) return;
    DWORD wrote = 0;
    written_bytes += static_cast<unsigned long long>(p > 0 ? p : 0) + length + 2;
    if (written_bytes > max_log_bytes) {
        full = true;
        static const char note[] = "BLSE: the log reached 64 MiB; nothing more is written to it in this session\r\n";
        WriteFile(file, note, static_cast<DWORD>(sizeof(note) - 1), &wrote, nullptr);
        return;
    }
    // Unbuffered WriteFile: data reaches the OS immediately and survives a game crash.
    if (joined) { WriteFile(file, whole + 6, static_cast<DWORD>(static_cast<std::size_t>(p) + length + 2), &wrote, nullptr); return; }
    if (p > 0) WriteFile(file, prefix, static_cast<DWORD>(p), &wrote, nullptr);
    WriteFile(file, message, static_cast<DWORD>(length), &wrote, nullptr);
    WriteFile(file, "\r\n", 2, &wrote, nullptr);
}

void writef(const char* format, ...) {
    char buffer[2048];
    va_list args; va_start(args, format);
    const int n = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (n < 0) return;
    write(buffer);
}

void recent(void (*emit)(const char* line, void* context), void* context) {
    if (!emit) return;
    const unsigned end = ring_next;
    const unsigned count = end < static_cast<unsigned>(ring_size) ? end : static_cast<unsigned>(ring_size);
    for (unsigned i = end - count; i != end; ++i) {
        char line[sizeof(ring[0])];
        std::memcpy(line, ring[i % ring_size], sizeof(line));
        line[sizeof(line) - 1] = 0;
        emit(line, context);
    }
}

std::wstring path() {
    std::lock_guard<std::mutex> guard(lock);
    return active;
}

void close() {
    std::lock_guard<std::mutex> guard(lock);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    file = INVALID_HANDLE_VALUE;
    active.clear();
    attempted = false;
}
}
}
