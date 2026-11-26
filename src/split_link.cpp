// The split link between the BLSE copies of Memory Expansion's two processes: see split_link.h.
#include "split_link.h"
#include "split_bridge.h"
#include "blse_api.h"
#include "game_events.h"
#include "message_bus.h"
#include "module_check.h"
#include "patch_registry.h"
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace blse {
namespace {
const std::size_t max_message = 1 << 20;   // topic + payload
const char* const hello_topic = "blse.link.hello";
const char* const level_topic = "blse.link.level";   // the world's level_init payload, for the game's level_init

int role = -1;
unsigned long peer_id = 0;   // the game process's id: the pipes' names
MessageBus* bus = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
volatile LONG linked = 0;

CRITICAL_SECTION cs;
std::vector<std::string> outgoing;                            // framed messages
std::vector<std::pair<std::string, std::string>> incoming;    // topic, payload
HANDLE send_event = nullptr;
volatile LONG reset_writer = 0;   // generation number to reset (screen) or 1 (world)
volatile LONG writer_gen = 0;     // screen writer connection generation
std::uint64_t link_gen = 0;       // connection epoch (incremented on each hello under cs)
std::uint64_t last_link_gen = 0;  // main-thread view of link_gen (detects fast 1->0->1 reconnects)
bool last_linked_seen = false;    // main-thread view of `linked`, for 0->1 / 1->0 events
bool outgoing_full_logged = false;
bool incoming_full_logged = false;
std::string world_level;          // game process: the world's last level_init payload (guarded by cs)

struct ReaderHook { std::string topic; void (*fn)(const void*, std::size_t); };
std::vector<ReaderHook>& reader_hooks() { static std::vector<ReaderHook> v; return v; }

void logf(const char* format, ...) {
    if (!log_fn) return;
    char line[400];
    va_list args;
    va_start(args, format);
    vsprintf_s(line, format, args);
    va_end(args);
    log_fn(line);
}

void pipe_name(char* out, std::size_t n, char direction) {
    sprintf_s(out, n, "\\\\.\\pipe\\blse-link-%lu-%c", peer_id, direction);
}

bool read_all(HANDLE h, void* data, DWORD n) {
    auto* p = static_cast<char*>(data);
    while (n) {
        DWORD got = 0;
        if (!ReadFile(h, p, n, &got, nullptr) || !got) return false;
        p += got;
        n -= got;
    }
    return true;
}
bool write_all(HANDLE h, const void* data, DWORD n) {
    auto* p = static_cast<const char*>(data);
    while (n) {
        DWORD done = 0;
        if (!WriteFile(h, p, n, &done, nullptr) || !done) return false;
        p += done;
        n -= done;
    }
    return true;
}

std::string frame(const char* topic, const void* payload, std::size_t size) {
    const std::size_t topic_size = std::strlen(topic) + 1;
    const std::uint32_t length = static_cast<std::uint32_t>(topic_size + size);
    std::string f(reinterpret_cast<const char*>(&length), 4);
    f.append(topic, topic_size);
    if (size) f.append(static_cast<const char*>(payload), size);
    return f;
}

bool queue_frame(std::string f) {
    bool warn = false;
    EnterCriticalSection(&cs);
    const bool room = outgoing.size() < 10000; // the other side stopped reading: refuse rather than grow
    if (room) outgoing.push_back(std::move(f));
    else if (!outgoing_full_logged) { outgoing_full_logged = true; warn = true; }
    LeaveCriticalSection(&cs);
    if (warn) logf("split link: outgoing queue reached 10000 messages; dropping further messages until the peer catches up");
    SetEvent(send_event);
    return room;
}

// Reads frames until the pipe breaks. Returns when the other side is gone.
void read_frames(HANDLE h) {
    std::string data;
    for (;;) {
        std::uint32_t length = 0;
        if (!read_all(h, &length, 4) || length < 1 || length > max_message) return;
        data.resize(length);
        if (!read_all(h, &data[0], length)) return;
        const std::size_t end = data.find('\0');
        if (end == std::string::npos) return;
        std::string topic = data.substr(0, end), payload = data.substr(end + 1);
        if (topic == hello_topic) {
            bool became = false;
            EnterCriticalSection(&cs);
            if (!linked) {
                ++link_gen;
                InterlockedExchange(&linked, 1);
                became = true;
            }
            LeaveCriticalSection(&cs);
            if (became) logf("split link: connected (%s process)", role == split_world ? "game" : "world");
            continue;
        }
        // update world_level directly on the reader thread so hook_post_entity sees it immediately.
        if (topic == level_topic) {
            EnterCriticalSection(&cs);
            world_level = std::move(payload);
            LeaveCriticalSection(&cs);
            continue;
        }
        // Reader-thread hooks (e.g. item classes): run under cs or their own lock, bypass main-thread queue.
        void (*hook)(const void*, std::size_t) = nullptr;
        EnterCriticalSection(&cs);
        for (const auto& rh : reader_hooks()) if (rh.topic == topic) { hook = rh.fn; break; }
        LeaveCriticalSection(&cs);
        if (hook) {
            try { hook(payload.data(), payload.size()); } catch (...) {}
            continue;
        }
        bool warn = false;
        EnterCriticalSection(&cs);
        if (linked) {
            if (incoming.size() < 10000) incoming.emplace_back(std::move(topic), std::move(payload));
            else if (!incoming_full_logged) { incoming_full_logged = true; warn = true; }
        }
        LeaveCriticalSection(&cs);
        if (warn) logf("split link: incoming queue reached 10000 messages; dropping further messages");
    }
}

void drop_link_state(const char* gone_message) {
    bool was = false;
    EnterCriticalSection(&cs);
    was = InterlockedExchange(&linked, 0) != 0;
    incoming.clear();
    outgoing.clear();
    world_level.clear();
    incoming_full_logged = false;
    outgoing_full_logged = false;
    LeaveCriticalSection(&cs);
    if (was && gone_message) logf("%s", gone_message);
}

// Writes queued frames to h until it fails or a reset for `my_gen` is asked for.
void write_frames(HANDLE h, LONG my_gen) {
    std::vector<std::string> batch;
    for (;;) {
        WaitForSingleObject(send_event, 250);
        if (InterlockedCompareExchange(&reset_writer, 0, my_gen) == my_gen) return;
        EnterCriticalSection(&cs);
        batch.swap(outgoing);
        if (outgoing.empty()) outgoing_full_logged = false;
        LeaveCriticalSection(&cs);
        for (const std::string& f : batch)
            if (!write_all(h, f.data(), static_cast<DWORD>(f.size()))) return;
        batch.clear();
    }
}

// ---- game process: the pipes' server; a world process (re)connects to them ----
DWORD WINAPI screen_reader(void*) {
    char name[96];
    pipe_name(name, sizeof(name), 's');
    for (;;) {
        HANDLE h = CreateNamedPipeA(name, PIPE_ACCESS_INBOUND, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 0, 1 << 16, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) { logf("split link: cannot create %s (error %lu)", name, GetLastError()); return 1; }
        LONG peer_gen = 0;
        if (ConnectNamedPipe(h, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            peer_gen = InterlockedCompareExchange(&writer_gen, 0, 0);
            read_frames(h);
        }
        drop_link_state("split link: the world process is gone");
        if (peer_gen) InterlockedExchange(&reset_writer, peer_gen);
        SetEvent(send_event);
        DisconnectNamedPipe(h);
        CloseHandle(h);
    }
}
DWORD WINAPI screen_writer(void*) {
    char name[96];
    pipe_name(name, sizeof(name), 'w');
    for (;;) {
        const LONG my_gen = InterlockedIncrement(&writer_gen);
        HANDLE h = CreateNamedPipeA(name, PIPE_ACCESS_OUTBOUND, PIPE_TYPE_BYTE | PIPE_WAIT, 1, 1 << 16, 0, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) { logf("split link: cannot create %s (error %lu)", name, GetLastError()); return 1; }
        if (ConnectNamedPipe(h, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            const std::string hello = frame(hello_topic, nullptr, 0);
            if (write_all(h, hello.data(), static_cast<DWORD>(hello.size()))) write_frames(h, my_gen);
        }
        DisconnectNamedPipe(h);
        CloseHandle(h);
    }
}

// ---- world process: connects to the game's pipes ----
HANDLE open_pipe(char direction, DWORD access) {
    char name[96];
    pipe_name(name, sizeof(name), direction);
    for (;;) {
        HANDLE h = CreateFileA(name, access, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
        if (GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeA(name, 1000);
        else Sleep(250);
    }
}
DWORD WINAPI world_writer(void* pipe) {
    HANDLE h = static_cast<HANDLE>(pipe);
    const std::string hello = frame(hello_topic, nullptr, 0);
    if (write_all(h, hello.data(), static_cast<DWORD>(hello.size()))) write_frames(h, 1);
    CloseHandle(h);
    return 0;
}
DWORD WINAPI world_link(void*) {
    for (;;) {
        HANDLE in = open_pipe('w', GENERIC_READ);
        HANDLE out = open_pipe('s', GENERIC_WRITE);
        InterlockedExchange(&reset_writer, 0);
        if (HANDLE t = CreateThread(nullptr, 0, world_writer, out, 0, nullptr)) CloseHandle(t);
        else CloseHandle(out);
        read_frames(in);
        CloseHandle(in);
        drop_link_state("split link: the game process is gone");
        InterlockedExchange(&reset_writer, 1);
        SetEvent(send_event);
        Sleep(500);
    }
}

void on_world_level_init(const char*, const void* payload, std::size_t size, void*) {
    split_send(level_topic, payload, size);
}

// ---- game process: client.dll's level ----
typedef void(__fastcall* PreEntityFn)(void*, void*, const char*);
typedef void(__fastcall* ClientVoidFn)(void*, void*);
const int slot_pre_entity = 2, slot_post_entity = 3, slot_level_shutdown = 4;
PreEntityFn original_pre_entity = nullptr;
ClientVoidFn original_post_entity = nullptr, original_client_shutdown = nullptr;
void* const* hooked_vtable = nullptr;
bool client_level = false;
std::string client_map;

void publish_main(const char* topic, const std::string& payload) {
    if (!bus || GetCurrentThreadId() != main_thread) return;
    try { bus->publish(topic, payload.data(), payload.size()); } catch (...) { logf("split link: a subscriber of %s threw a C++ exception", topic); }
}

void __fastcall hook_pre_entity(void* self, void* edx, const char* map) {
    try { client_map = map ? map : ""; } catch (...) {}
    original_pre_entity(self, edx, map);
}
void __fastcall hook_post_entity(void* self, void* edx) {
    original_post_entity(self, edx);
    if (client_level || !linked || GetCurrentThreadId() != main_thread) return;
    try {
        // The world's own level_init (map, old level, landmark, from a save), if it is this level.
        std::string level_copy;
        EnterCriticalSection(&cs);
        level_copy = world_level;
        LeaveCriticalSection(&cs);
        std::string payload;
        const std::size_t end = level_copy.find('\0');
        if (end != std::string::npos && !_stricmp(level_copy.substr(0, end).c_str(), client_map.c_str())) payload = level_copy;
        else {
            payload = client_map;
            payload.append(1, '\0').append(1, '\0').append(1, '\0').append("0");
        }
        client_level = true;
        set_client_level_running(true);
        logf("split link: the game shows %s", client_map.c_str());
        publish_main(BLSE_MSG_LEVEL_INIT, payload);
        split_bridge_notify_shown(client_map);
    } catch (...) {}
}
void __fastcall hook_client_shutdown(void* self, void* edx) {
    if (client_level && GetCurrentThreadId() == main_thread) {
        publish_main(BLSE_MSG_LEVEL_SHUTDOWN, std::string()); // client entities still exist here
        client_level = false;
        set_client_level_running(false);
    }
    original_client_shutdown(self, edx);
}

bool swap_pointer(void** slot, void* replacement, void** original) {
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    *original = InterlockedExchangePointer(slot, replacement);
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), old, &ignored);
    claim_internal_patch(slot, sizeof(void*), PatchKind::pointer, "split link: client level", *original);
    return true;
}
}

int split_role() {
    if (role >= 0) return role;
    role = split_none;
    const char* cl = GetCommandLineA();
    // Memory Expansion says which process this is (its .vtm is loaded before BLSE's game hooks)
    if (HMODULE memx = GetModuleHandleW(L"memory_expansion.vtm")) {
        if (auto fn = reinterpret_cast<int(__cdecl*)()>(GetProcAddress(memx, "memx_split_role"))) {
            const int r = fn();
            if (r == 1) role = split_world;
            else if (r == 2) role = split_screen;
        }
    } else if (std::strstr(cl, "-memx_server")) role = split_world;
    if (role == split_world) {
        const char* p = std::strstr(cl, "-memx_pipe ");
        peer_id = p ? std::strtoul(p + 11, nullptr, 10) : 0;
        if (!peer_id) role = split_none;   // no game process to talk to
    } else if (role == split_screen) peer_id = GetCurrentProcessId();
    return role;
}

bool split_linked() { return linked != 0; }

void split_link_start(MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    static bool started = false;
    if (started || split_role() == split_none) return;
    started = true;
    bus = &message_bus;
    main_thread = thread;
    log_fn = log;
    InitializeCriticalSection(&cs);
    send_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    split_bridge_init(message_bus, log);
    if (role == split_screen) {
        for (LPTHREAD_START_ROUTINE fn : {screen_reader, screen_writer})
            if (HANDLE t = CreateThread(nullptr, 0, fn, nullptr, 0, nullptr)) CloseHandle(t);
        logf("split link: game process of Memory Expansion's process split; waiting for the world process");
    } else {
        if (HANDLE t = CreateThread(nullptr, 0, world_link, nullptr, 0, nullptr)) CloseHandle(t);
        bus->subscribe(internal_owner, BLSE_MSG_LEVEL_INIT, on_world_level_init, nullptr);
        logf("split link: world process of Memory Expansion's process split (game process %lu)", peer_id);
    }
}

bool split_send(const char* topic, const void* payload, std::size_t size) {
    if (!send_event || !linked || !topic || !valid_topic(topic) || (size && !payload) || std::strlen(topic) + 1 + size > max_message) return false;
    try { return queue_frame(frame(topic, payload, size)); } catch (...) { return false; }
}

SplitLinkPollAction split_link_poll_step(bool& last_linked, std::uint64_t& last_gen, bool now_linked, std::uint64_t now_gen) {
    SplitLinkPollAction a;
    if (now_linked) {
        if (!last_linked) {
            last_linked = true;
            last_gen = now_gen;
            a.fire_up = true;
        } else if (now_gen != last_gen) {
            last_gen = now_gen;
            a.fire_down = true;
            a.fire_up = true;
        }
        a.take_incoming = true;
    } else if (last_linked) {
        last_linked = false;
        a.fire_down = true;
    }
    return a;
}

void split_link_poll() {
    if (!send_event || !bus || GetCurrentThreadId() != main_thread) return;
    std::vector<std::pair<std::string, std::string>> got;
    SplitLinkPollAction action;
    EnterCriticalSection(&cs);
    const bool now_linked = linked != 0;
    const std::uint64_t now_gen = link_gen;
    action = split_link_poll_step(last_linked_seen, last_link_gen, now_linked, now_gen);
    if (action.take_incoming) {
        got.swap(incoming);
        if (incoming.empty()) incoming_full_logged = false;
    }
    LeaveCriticalSection(&cs);
    if (action.fire_down) split_bridge_link_changed(false);
    if (action.fire_up) split_bridge_link_changed(true);
    for (const auto& m : got) {
        if (std::strncmp(m.first.c_str(), "blse.link.", 10) == 0) {
            split_bridge_dispatch(m.first.c_str(), m.second);
            continue;
        }
        if (reserved_topic(m.first.c_str())) continue;   // only BLSE's own, above
        publish_main(m.first.c_str(), m.second);
    }
}

const char* split_install_client_level(HMODULE client) {
    if (split_role() != split_screen) return nullptr;
    if (!client) return "client.dll is not loaded";
    auto create = reinterpret_cast<void*(__cdecl*)(const char*, int*)>(GetProcAddress(client, "CreateInterface"));
    int code = 0;
    void* object = create ? create("VClient008", &code) : nullptr;
    if (!object || !module_contains(client, object)) return "client.dll's VClient008 interface not found";
    void** vtable = *static_cast<void***>(object);
    if (!module_contains(client, vtable) || !module_contains(client, vtable + slot_level_shutdown)) return "client.dll's VClient008 table looks wrong";
    if (vtable[slot_post_entity] == reinterpret_cast<void*>(hook_post_entity)) return nullptr;   // already
    // Another mod may have hooked a slot already (a loader plugin): chained, like the server's game events.
    for (int i : {slot_pre_entity, slot_post_entity, slot_level_shutdown})
        if (!is_code(vtable[i])) return "client.dll's level methods are not code in any loaded module";
    for (int i : {slot_pre_entity, slot_post_entity, slot_level_shutdown}) {
        const HMODULE owner = module_of(vtable[i]);
        if (owner != client) {
            wchar_t name[MAX_PATH] = L"?";
            GetModuleFileNameW(owner, name, MAX_PATH);
            logf("split link: client.dll's level method %d is already hooked by %ls; chaining", i, name);
        }
    }
    void* a = nullptr;
    void* b = nullptr;
    void* c = nullptr;
    original_pre_entity = reinterpret_cast<PreEntityFn>(vtable[slot_pre_entity]);
    original_post_entity = reinterpret_cast<ClientVoidFn>(vtable[slot_post_entity]);
    original_client_shutdown = reinterpret_cast<ClientVoidFn>(vtable[slot_level_shutdown]);
    if (!swap_pointer(&vtable[slot_pre_entity], reinterpret_cast<void*>(hook_pre_entity), &a) ||
        !swap_pointer(&vtable[slot_post_entity], reinterpret_cast<void*>(hook_post_entity), &b) ||
        !swap_pointer(&vtable[slot_level_shutdown], reinterpret_cast<void*>(hook_client_shutdown), &c))
        return "could not write client.dll's VClient008 table";
    hooked_vtable = vtable;
    client_level = false;
    set_client_level_running(false);
    return nullptr;
}

bool split_client_level() { return client_level && linked; }
bool split_client_level_shown() { return client_level; }

void split_link_set_reader_hook(const char* topic, void (*fn)(const void* payload, std::size_t size)) {
    if (!topic || !*topic || !fn) return;
    if (send_event) EnterCriticalSection(&cs);
    auto& hooks = reader_hooks();
    bool updated = false;
    for (auto& rh : hooks) {
        if (rh.topic == topic) { rh.fn = fn; updated = true; break; }
    }
    if (!updated) {
        try { hooks.push_back({topic, fn}); } catch (...) {}
    }
    if (send_event) LeaveCriticalSection(&cs);
}

namespace {
bool level_wanted = false;
unsigned level_tries = 0;
}
void split_client_level_wanted() {
    if (split_role() != split_screen) return;
    level_wanted = true;
    level_tries = 0;
    split_client_level_tick();
}
void split_client_level_tick() {
    if (!level_wanted || (level_tries++ % 20) != 0) return;
    const char* why = split_install_client_level(GetModuleHandleW(L"client.dll"));
    if (!why) {
        level_wanted = false;
        logf("split link: levels of the world process followed (client.dll)");
    } else if (level_tries == 1 || level_tries % (20 * 100) == 1) {
        logf("split link: client.dll's level not followed yet: %s", why);   // tried again
    }
    if (level_wanted && level_tries > 20 * 600) {
        level_wanted = false;
        logf("split link: levels of the world process unavailable: %s", why);
    }
}

namespace {
std::vector<std::string>& refusal_logs() {
    static std::vector<std::string> seen;
    return seen;
}
void log_refusal_once(const char* feature, const char* explanation) {
    if (!feature || !*feature || !explanation || !*explanation) return;
    auto& seen = refusal_logs();
    for (const auto& s : seen) if (s == feature) return;
    try { seen.push_back(feature); } catch (...) {}
    logf("%s: %s", feature, explanation);
}
}

bool split_refuse_window_feature(const char* feature, const char* explanation) {
    if (split_role() != split_world) return false;
    log_refusal_once(feature, explanation);
    return true;
}

bool split_refuse_world_feature(const char* feature, const char* explanation) {
    if (split_role() != split_screen || !split_linked()) return false;
    log_refusal_once(feature, explanation);
    return true;
}

#ifdef BLSE_OFFLINE_TESTS
void split_set_role_for_tests(int new_role, bool new_linked) {
    role = new_role;
    InterlockedExchange(&linked, new_linked ? 1 : 0);
    refusal_logs().clear();
}
#endif
}
