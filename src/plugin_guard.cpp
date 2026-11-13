#include "plugin_guard.h"
#include <cstdio>
namespace blse {
namespace {
constexpr DWORD cpp_exception = 0xE06D7363; // MSVC's code for `throw`

const char* exception_name(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case cpp_exception: return "a C++ exception it did not catch";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer division by zero";
    case EXCEPTION_INT_OVERFLOW: return "integer overflow";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "floating-point division by zero";
    case EXCEPTION_FLT_INVALID_OPERATION: return "invalid floating-point operation";
    case EXCEPTION_FLT_OVERFLOW: return "floating-point overflow";
    case EXCEPTION_FLT_UNDERFLOW: return "floating-point underflow";
    case EXCEPTION_FLT_INEXACT_RESULT: return "inexact floating-point result";
    case EXCEPTION_FLT_DENORMAL_OPERAND: return "denormal floating-point operand";
    case EXCEPTION_FLT_STACK_CHECK: return "floating-point stack check";
    case EXCEPTION_DATATYPE_MISALIGNMENT: return "misaligned data access";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
    case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
    case EXCEPTION_BREAKPOINT: return "breakpoint";
    case EXCEPTION_GUARD_PAGE: return "guard page access";
    case EXCEPTION_INVALID_HANDLE: return "invalid handle";
    case 0xC0000409: return "security check failure"; // STATUS_STACK_BUFFER_OVERRUN
    }
    return "exception";
}
}

namespace {
// Zero-initialized arrays (no constructors): registration may happen during static initialization.
constexpr int max_states = 16;
StateRead state_reads[max_states];
StateWrite state_writes[max_states];
int state_count;
}

bool register_fault_state(StateRead read, StateWrite write);
namespace {
// Any-thread host functions also create scopes. They must not overwrite the main
// thread's crash attribution (or restore a pointer to its expired nested scope).
thread_local const char* host_call = nullptr;
const bool host_call_registered = register_fault_state([]() -> std::uintptr_t { return reinterpret_cast<std::uintptr_t>(host_call); },
                                                       [](std::uintptr_t v) { host_call = reinterpret_cast<const char*>(v); });
}
const char* current_host_call() { return host_call; }
const char* swap_host_call(const char* name) {
    const char* previous = host_call;
    host_call = name;
    return previous;
}
HostCallScope::HostCallScope(const char* name) : previous_(host_call) { host_call = name; }
HostCallScope::~HostCallScope() { host_call = previous_; }

bool register_fault_state(StateRead read, StateWrite write) {
    if (!read || !write || state_count >= max_states) return false;
    state_reads[state_count] = read;
    state_writes[state_count] = write;
    ++state_count;
    return true;
}

FaultCheckpoint::FaultCheckpoint() : values_(), count_(state_count < capacity ? state_count : capacity) {
    for (int i = 0; i < count_; ++i) values_[i] = state_reads[i]();
}

void FaultCheckpoint::restore() const {
    for (int i = count_ - 1; i >= 0; --i) state_writes[i](values_[i]);
}

int fault_filter(const EXCEPTION_POINTERS* info, Fault& fault) {
    if (!info || !info->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD& r = *info->ExceptionRecord;
    // Only warnings (0x8...) and errors (0xC...) are faults; 0x4... codes are informational
    // (OutputDebugString, SetThreadName) and are normally handled by whoever raised them.
    if (!(r.ExceptionCode & 0x80000000u) || r.ExceptionCode == cpp_exception || r.ExceptionCode == EXCEPTION_STACK_OVERFLOW ||
        r.ExceptionCode == uncaught_test_exception)
        return EXCEPTION_CONTINUE_SEARCH;
    fault.code = r.ExceptionCode;
    fault.address = r.ExceptionAddress;
    fault.access = -1;
    fault.target = 0;
    fault.host_call = host_call;
    if ((r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || r.ExceptionCode == EXCEPTION_IN_PAGE_ERROR) && r.NumberParameters >= 2) {
        fault.access = static_cast<int>(r.ExceptionInformation[0]);
        fault.target = r.ExceptionInformation[1];
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

void describe_fault(const Fault& fault, char* out, std::size_t capacity) {
    if (!out || !capacity) return;
    char access[64] = "";
    if (fault.access >= 0) {
        const char* verb = fault.access == 1 ? "writing" : fault.access == 8 ? "executing" : "reading";
        sprintf_s(access, " %s 0x%08lx", verb, static_cast<unsigned long>(fault.target));
    }
    char where[400] = "";
    HMODULE module = nullptr;
    if (fault.address &&
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(fault.address), &module) && module) {
        wchar_t path[MAX_PATH] = {};
        char name[300] = "?";
        if (GetModuleFileNameW(module, path, MAX_PATH)) {
            const wchar_t* base = path;
            for (const wchar_t* p = path; *p; ++p) if (*p == L'\\' || *p == L'/') base = p + 1;
            if (!WideCharToMultiByte(CP_UTF8, 0, base, -1, name, sizeof(name), nullptr, nullptr)) strcpy_s(name, "?");
        }
        sprintf_s(where, " at %s+0x%lx", name,
                  static_cast<unsigned long>(static_cast<const char*>(fault.address) - reinterpret_cast<const char*>(module)));
    } else {
        sprintf_s(where, " at 0x%p", fault.address);
    }
    _snprintf_s(out, capacity, _TRUNCATE, "%s (0x%08lx)%s%s", exception_name(fault.code), static_cast<unsigned long>(fault.code),
                access, where);
}
}
