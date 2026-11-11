#ifndef BLSE_LOG_H
#define BLSE_LOG_H
#include <string>
namespace blse {
namespace log {
// Opens (truncates) the log file. The previous file is kept as <path>.old.
// Falls back to %TEMP%\BLSE.log when `path` cannot be opened. Safe to call once.
void open(const std::wstring& path);
// Thread-safe. Writes a timestamped line; also sent to OutputDebugString.
// Messages written before open() go to the fallback location.
void write(const char* message);
void writef(const char* format, ...);
// Full path of the active log file, or empty if none could be opened.
std::wstring path();
// Calls `emit` for each of the most recent lines (up to 24, oldest first). Takes no lock and
// allocates nothing: meant for crash reports.
void recent(void (*emit)(const char* line, void* context), void* context);
void close();
}
}
#endif
