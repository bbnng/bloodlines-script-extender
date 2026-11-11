#ifndef BLSE_CRASH_REPORT_H
#define BLSE_CRASH_REPORT_H
// A BLSE section in the game's own crash log. When the game crashes, launcher.dll writes
// crash(<n>).log ("Vampire Crash Data Log": exception, module, the game's scope trace, ...) and
// then calls every handler registered with tier0.dll's AddCrashHandler(name, fn, priority),
// each under its own exception guard. BLSE's handler adds what only BLSE knows: its version,
// the current map, which mod code was running, which BLSE events were being delivered, the
// loaded plugins and the most recent BLSE log lines, and (b0.5.25) the registers, return
// addresses and objects on the stack at the exception, recorded by a vectored handler when it was
// raised.
//
// The section is written while the process is crashing: it allocates nothing and uses only
// static state.
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <string>
namespace blse {
using CrashPrintf = void (__cdecl*)(void* file, const char* format, ...);
struct CrashReportInfo {
    const char* version;
    const char* build_profile; // may be null
    DWORD main_thread;
};
// Registers the section with tier0.dll. Once per process. `reason` describes a failure.
bool install_crash_report(const CrashReportInfo& info, const char** reason);
// Writes the section with `print` (Crash_printf in the game; tests pass their own).
void write_crash_section(CrashPrintf print, void* file, const CrashReportInfo& info, DWORD crashing_thread);

// BLSE's own crash log, for the crashes the game does not report: those on threads other than its
// main thread (the game's report comes from a __try around its main loop) and any other exception
// nothing handled. A process-wide unhandled-exception filter writes
// <directory>crash-<date>_<time>.log (exception, module and offset, registers, stack, the BLSE
// section above, loaded modules) and a minidump next to it, then passes the exception on to the
// filter that was installed before. The last 10 reports are kept. `directory` ends with '\'.
bool install_thread_crash_log(const CrashReportInfo& info, const std::wstring& directory, const char** reason);
// Installs the filter again if something replaced it (call at each engine start, main thread).
void reassert_thread_crash_log();
// Writes the log (without a minidump) for `ex` on the calling thread to `path`. For tests.
bool write_thread_crash_log(EXCEPTION_POINTERS* ex, const wchar_t* path);
// What a register or stack value points to, as the crash logs describe it (b0.5.25): "code
// module+0x..", "object of class Name" (from the object's RTTI) or "text \"...\"", else "".
// Allocates nothing. Exposed for tests.
void describe_crash_value(std::uintptr_t value, char* out, std::size_t size);
}
#endif
