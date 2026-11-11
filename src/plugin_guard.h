#ifndef BLSE_PLUGIN_GUARD_H
#define BLSE_PLUGIN_GUARD_H
// Crash isolation for native plugin code. BLSE runs every call into a plugin (its load function,
// message callbacks, console commands, damage filters) through `guarded`, which catches hardware
// exceptions (access violations, illegal instructions, division by zero, ...) raised inside the
// call. The plugin manager then disables the plugin instead of letting the game crash.
//
// Not caught, on purpose:
// - informational and success codes (e.g. debugger output, thread naming): not errors;
// - C++ exceptions (they keep propagating to BLSE's own handlers, as before);
// - stack overflows (the thread cannot safely continue);
// - exception code 0xE0B15E01 (`uncaught_test_exception`), reserved for testing crash reports:
//   a test plugin raises it to crash the game on purpose.
// A caught crash can leave the plugin's and the game's state half-changed. Destructors of frames
// between the crash and the guard do not run (BLSE is built with /EHsc).
#include <windows.h>
#include <cstddef>
#include <cstdint>
namespace blse {
constexpr DWORD uncaught_test_exception = 0xE0B15E01;

struct Fault {
    DWORD code = 0;
    const void* address = nullptr; // instruction that faulted
    int access = -1;               // access violations: 0 read, 1 write, 8 execute; else -1
    ULONG_PTR target = 0;          // access violations: the address that was accessed
    const char* host_call = nullptr; // b0.5.37: the BLSE function the plugin had called, if one was running
};

// The exception filter used by `guarded`: records the fault and decides whether to handle it.
int fault_filter(const EXCEPTION_POINTERS* info, Fault& fault);

// Runs `f()`. Returns false if it raised a hardware exception (recorded in `fault`).
template <class F> bool guarded_call(F& f, Fault& fault) {
    __try {
        f();
        return true;
    } __except (fault_filter(GetExceptionInformation(), fault)) {
        return false;
    }
}
const char* swap_host_call(const char* name); // returns the previous one
// The plugin's own code runs outside any BLSE function it called (its handler, run from inside
// `publish`, is not BLSE's publish crashing).
// A C++ exception leaving the plugin's code counts as its crash too (code cpp_exception_code):
// otherwise it would end the delivery of an event to every later subscriber.
constexpr DWORD cpp_exception_code = 0xE06D7363;
template <class F> bool guarded(F& f, Fault& fault) {
    const char* outer = swap_host_call(nullptr);
    bool ok = false;
    try {
        ok = guarded_call(f, fault);
    } catch (...) {
        fault = Fault();
        fault.code = cpp_exception_code;
        ok = false;
    }
    swap_host_call(outer);
    return ok;
}

// Global state that a caught crash can leave wrong: the frames between the crash and the guard are
// skipped without running destructors (BLSE uses /EHsc), so scopes such as "delivering an event"
// or "inside game code" would stay open. Modules register readers and writers for such state
// (once, at static initialization); guarded calls take a checkpoint and restore it after a crash.
using StateRead = std::uintptr_t (*)();
using StateWrite = void (*)(std::uintptr_t);
bool register_fault_state(StateRead read, StateWrite write);
class FaultCheckpoint {
public:
    FaultCheckpoint();
    void restore() const;
private:
    static constexpr int capacity = 16;
    std::uintptr_t values_[capacity];
    int count_;
};

// The BLSE function a plugin called that is running now (b0.5.37): a crash inside it (in BLSE, the
// game or Python, called from there) is reported with its name. Kept like the other fault state.
const char* current_host_call();
class HostCallScope {
public:
    explicit HostCallScope(const char* name);
    ~HostCallScope();
    HostCallScope(const HostCallScope&) = delete;
    HostCallScope& operator=(const HostCallScope&) = delete;
private:
    const char* previous_;
};

// "access violation writing 0x00000000 at foo.dll+0x1234" (UTF-8, always NUL-terminated).
void describe_fault(const Fault& fault, char* out, std::size_t capacity);
}
#endif
