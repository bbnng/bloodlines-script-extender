// Bridge core over the split link (0.7.2): see split_bridge.h.
#include "split_bridge.h"
#include "blse_api.h"
#include "console.h"
#include "input.h"
#include "plugin_guard.h"
#include "plugin_manager.h"
#include "python_module.h"
#include "split_link.h"
#include <windows.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace blse {
// ================================================================ binary codec
void LinkWriter::u8(std::uint8_t v) {
    if (!ok_) return;
    try { buf_.push_back(static_cast<char>(v)); } catch (...) { ok_ = false; }
}
void LinkWriter::u16(std::uint16_t v) {
    if (!ok_) return;
    try {
        char b[2] = {static_cast<char>(v & 0xFFu), static_cast<char>((v >> 8) & 0xFFu)};
        buf_.append(b, 2);
    } catch (...) { ok_ = false; }
}
void LinkWriter::i16(std::int16_t v) { u16(static_cast<std::uint16_t>(v)); }
void LinkWriter::u32(std::uint32_t v) {
    if (!ok_) return;
    try {
        char b[4] = {
            static_cast<char>(v & 0xFFu),
            static_cast<char>((v >> 8) & 0xFFu),
            static_cast<char>((v >> 16) & 0xFFu),
            static_cast<char>((v >> 24) & 0xFFu),
        };
        buf_.append(b, 4);
    } catch (...) { ok_ = false; }
}
void LinkWriter::i32(std::int32_t v) { u32(static_cast<std::uint32_t>(v)); }
void LinkWriter::f32(float v) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, 4);
    u32(bits);
}
void LinkWriter::str(const std::string& s) {
    if (!ok_) return;
    if (s.size() > 0xFFFFu) { ok_ = false; return; }
    u16(static_cast<std::uint16_t>(s.size()));
    if (!ok_ || s.empty()) return;
    try { buf_.append(s.data(), s.size()); } catch (...) { ok_ = false; }
}
void LinkWriter::str(const char* s) {
    if (!s) { u16(0); return; }
    const std::size_t n = std::strlen(s);
    if (n > 0xFFFFu) { ok_ = false; return; }
    u16(static_cast<std::uint16_t>(n));
    if (!ok_ || !n) return;
    try { buf_.append(s, n); } catch (...) { ok_ = false; }
}
void LinkWriter::vec3(const float* v) {
    if (!v) { f32(0.0f); f32(0.0f); f32(0.0f); return; }
    f32(v[0]);
    f32(v[1]);
    f32(v[2]);
}

LinkReader::LinkReader(const void* data, std::size_t size, std::uint8_t expected_version)
    : data_(static_cast<const unsigned char*>(data)), size_(size), pos_(0), ok_(false) {
    if (!data_ || size_ < 1) return;
    ok_ = true;
    const std::uint8_t ver = u8();
    if (!ok_ || ver != expected_version) ok_ = false;
}
bool LinkReader::take(void* dst, std::size_t n) {
    if (!ok_ || n > size_ - pos_) { ok_ = false; return false; }
    if (n) std::memcpy(dst, data_ + pos_, n);
    pos_ += n;
    return true;
}
std::uint8_t LinkReader::u8() {
    std::uint8_t v = 0;
    return take(&v, 1) ? v : 0;
}
std::uint16_t LinkReader::u16() {
    unsigned char b[2] = {};
    if (!take(b, 2)) return 0;
    return static_cast<std::uint16_t>(b[0] | (static_cast<unsigned>(b[1]) << 8));
}
std::int16_t LinkReader::i16() { return static_cast<std::int16_t>(u16()); }
std::uint32_t LinkReader::u32() {
    unsigned char b[4] = {};
    if (!take(b, 4)) return 0;
    return static_cast<std::uint32_t>(b[0]) | (static_cast<std::uint32_t>(b[1]) << 8) |
           (static_cast<std::uint32_t>(b[2]) << 16) | (static_cast<std::uint32_t>(b[3]) << 24);
}
std::int32_t LinkReader::i32() { return static_cast<std::int32_t>(u32()); }
float LinkReader::f32() {
    const std::uint32_t bits = u32();
    float v = 0.0f;
    std::memcpy(&v, &bits, 4);
    return ok_ ? v : 0.0f;
}
std::string LinkReader::str() {
    const std::uint16_t n = u16();
    if (!ok_ || !n) return std::string();
    if (n > size_ - pos_) { ok_ = false; return std::string(); }
    std::string s;
    try { s.assign(reinterpret_cast<const char*>(data_ + pos_), n); } catch (...) { ok_ = false; return std::string(); }
    pos_ += n;
    return s;
}
void LinkReader::vec3(float (&out)[3]) {
    out[0] = f32();
    out[1] = f32();
    out[2] = f32();
    if (!ok_) out[0] = out[1] = out[2] = 0.0f;
}

// ================================================================ mirrored scope
namespace {
unsigned mirrored_depth = 0;
DWORD mirrored_thread = 0;

static const bool mirrored_registered =
    register_fault_state([]() -> std::uintptr_t { return mirrored_depth; }, [](std::uintptr_t v) { mirrored_depth = static_cast<unsigned>(v); }) &&
    register_fault_state([]() -> std::uintptr_t { return mirrored_thread; }, [](std::uintptr_t v) { mirrored_thread = static_cast<DWORD>(v); });
}

bool split_mirrored() { return mirrored_depth != 0 && GetCurrentThreadId() == mirrored_thread; }

bool split_mirrored_topic(const char* topic) {
    if (!topic) return false;
    return std::strcmp(topic, BLSE_MSG_POST_LOAD) == 0 ||
           std::strcmp(topic, BLSE_MSG_ENGINE_RESTART) == 0 ||
           std::strcmp(topic, BLSE_MSG_LEVEL_INIT) == 0 ||
           std::strcmp(topic, BLSE_MSG_LEVEL_SHUTDOWN) == 0;
}

MirroredScope::MirroredScope() {
    if (!mirrored_depth++) mirrored_thread = GetCurrentThreadId();
}
MirroredScope::~MirroredScope() {
    if (mirrored_depth) --mirrored_depth;
}

// ================================================================ one-shot dedupe
bool OneShotDedupe::drop(std::uint64_t key, double now, bool from_link) {
    for (std::size_t i = 0; i < capacity; ++i) {
        Entry& e = ring_[i];
        if (!e.used || e.key != key || e.from_link == from_link) continue;
        const double age = now - e.time;
        if (age >= 0.0 && age < window_seconds) {
            e.used = false;
            return true;
        }
    }
    ring_[next_] = {key, now, from_link, true};
    next_ = (next_ + 1) % capacity;
    return false;
}

void OneShotDedupe::clear() {
    for (auto& e : ring_) e = Entry();
    next_ = 0;
}

std::uint64_t fnv1a_begin() { return 14695981039346656037ULL; }
std::uint64_t fnv1a_bytes(std::uint64_t h, const void* data, std::size_t size) {
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        h ^= static_cast<std::uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
    return h;
}
std::uint64_t fnv1a_str(std::uint64_t h, const char* s) {
    const char* text = s ? s : "";
    const std::size_t n = std::strlen(text);
    h = fnv1a_bytes(h, text, n);
    const unsigned char sep = 0xFFu;
    return fnv1a_bytes(h, &sep, 1);
}
std::uint64_t fnv1a_str(std::uint64_t h, const std::string& s) {
    h = fnv1a_bytes(h, s.data(), s.size());
    const unsigned char sep = 0xFFu;
    return fnv1a_bytes(h, &sep, 1);
}
std::uint64_t fnv1a_u32(std::uint64_t h, std::uint32_t v) { return fnv1a_bytes(h, &v, sizeof(v)); }
std::uint64_t fnv1a_i32(std::uint64_t h, std::int32_t v) { return fnv1a_bytes(h, &v, sizeof(v)); }
std::uint64_t fnv1a_f32_100(std::uint64_t h, float v) {
    const std::int64_t q = std::isfinite(v) ? static_cast<std::int64_t>(std::llround(static_cast<double>(v) * 100.0)) : 0;
    return fnv1a_bytes(h, &q, sizeof(q));
}

// ================================================================ remote owners
Owner RemoteOwners::owner_for(const std::string& name, Owner (*lookup)(const char*)) {
    if (name == "python") return python_owner;
    if (lookup && !name.empty()) {
        const Owner local = lookup(name.c_str());
        if (local && local != internal_owner && local != python_owner && local != remote_python_owner) return local;
    }
    for (const auto& entry : synthetic_)
        if (entry.first == name) return entry.second;
    // Reserved synthetic range just below remote_python_owner: remote_python_owner - 1, -2, ...
    const Owner id = remote_python_owner - 1 - static_cast<Owner>(synthetic_.size());
    try { synthetic_.emplace_back(name, id); } catch (...) {}
    return id;
}

std::string RemoteOwners::name_of(Owner owner, const char* (*name_lookup)(Owner)) {
    if (owner == python_owner || owner == remote_python_owner) return "python";
    if (name_lookup) {
        if (const char* n = name_lookup(owner))
            if (*n) return n;
    }
    return std::string();
}

void RemoteOwners::clear() { synthetic_.clear(); }

RemoteOwners& split_remote_owners() {
    static RemoteOwners owners;
    return owners;
}

Owner split_resolve_owner(const std::string& name) {
    return split_remote_owners().owner_for(name, PluginManager::owner_of);
}

std::string split_owner_name(Owner owner) {
    return RemoteOwners::name_of(owner, PluginManager::plugin_name);
}

// ================================================================ bridge wiring
namespace {
struct HandlerEntry { std::string name; LinkHandler fn; };
std::vector<HandlerEntry>& handlers() { static std::vector<HandlerEntry> v; return v; }
std::vector<void (*)()>& up_hooks() { static std::vector<void (*)()> v; return v; }
std::vector<void (*)()>& down_hooks() { static std::vector<void (*)()> v; return v; }
std::vector<void (*)()>& snapshot_providers() { static std::vector<void (*)()> v; return v; }
std::vector<void (*)()>& drop_hooks() { static std::vector<void (*)()> v; return v; }
std::vector<std::string>& bad_topics_logged() { static std::vector<std::string> v; return v; }

MessageBus* bridge_bus = nullptr;
ConsoleRegistry* bridge_console = nullptr;
void (*bridge_log)(const char*) = nullptr;
bool bridge_initialized = false;

// 0.8: forwardable window events (never mouse_move).
const char* const forwardable_topics[] = {
    BLSE_MSG_KEY_DOWN,        BLSE_MSG_KEY_UP,          BLSE_MSG_CONTROL_DOWN,   BLSE_MSG_CONTROL_UP,
    BLSE_MSG_KEY_SIMULATED,   BLSE_MSG_HUD_CLICK,       BLSE_MSG_HUD_HOVER,      BLSE_MSG_HUD_TEXT_CHANGED,
    BLSE_MSG_HUD_TEXT_SUBMIT, BLSE_MSG_HUD_TEXT_CANCEL, BLSE_MSG_MENU_OPENED,    BLSE_MSG_MENU_CLOSED,
    BLSE_MSG_MENU_BUTTON,     BLSE_MSG_MENU_HOVER,      BLSE_MSG_MENU_CHANGED,   BLSE_MSG_MENU_BLOCKED,
    BLSE_MSG_WINDOW_CLOSED,   BLSE_MSG_UI_FRAME,
};
ULONGLONG last_ui_frame_sent_ms = 0;

std::uint64_t last_interest_rev = ~static_cast<std::uint64_t>(0);
std::vector<std::string>& last_interest_sent() { static std::vector<std::string> v; return v; }
std::vector<std::string>& wanted_topics() { static std::vector<std::string> v; return v; }
bool world_key_mirror_wanted = false;
bool world_key_mirror_sent = false;
bool screen_key_mirror_wanted = false;

bool in_list(const std::vector<std::string>& list, const char* topic) {
    if (!topic) return false;
    for (const auto& s : list) if (s == topic) return true;
    return false;
}

void send_interest(const std::vector<std::string>& list) {
    LinkWriter w;
    w.u16(static_cast<std::uint16_t>(list.size()));
    for (const auto& t : list) w.str(t);
    split_bridge_send("interest", w);
}

void on_window_publish_tap(const char* topic, const void* payload, std::size_t size) {
    if (split_role() != split_screen || !split_linked() || !topic) return;
    const auto& wanted = wanted_topics();
    if (wanted.empty() && !screen_key_mirror_wanted) return;
    bool pub = in_list(wanted, topic);
    const bool is_key = std::strcmp(topic, BLSE_MSG_KEY_DOWN) == 0 || std::strcmp(topic, BLSE_MSG_KEY_UP) == 0 ||
                        std::strcmp(topic, BLSE_MSG_CONTROL_DOWN) == 0 || std::strcmp(topic, BLSE_MSG_CONTROL_UP) == 0;
    if (!pub && !is_key) return;
    if (pub && std::strcmp(topic, BLSE_MSG_UI_FRAME) == 0) {
        const ULONGLONG now = GetTickCount64();
        if (last_ui_frame_sent_ms && now - last_ui_frame_sent_ms < 16) return;
        last_ui_frame_sent_ms = now;
    }
    LinkWriter w;
    w.str(topic);
    w.str(payload && size ? std::string(static_cast<const char*>(payload), size) : std::string());
    w.u8(pub ? 1u : 0u);
    split_bridge_send("event", w);
}

void on_key_watch(LinkReader& r) {
    if (split_role() != split_screen || !r.at_end()) return;
    screen_key_mirror_wanted = true;
    for (int k : input_held_keys()) {
        const std::string p = key_payload(k, "game");
        LinkWriter w;
        w.str(BLSE_MSG_KEY_DOWN);
        w.str(p);
        w.u8(0u);
        split_bridge_send("event", w);
    }
    for (const auto& c : input_active_controls()) {
        const char* kname = key_name(c.first);
        if (!kname) continue;
        std::string p = c.second;
        p.push_back('\0');
        p.append(kname);
        LinkWriter w;
        w.str(BLSE_MSG_CONTROL_DOWN);
        w.str(p);
        w.u8(0u);
        split_bridge_send("event", w);
    }
}

void on_interest(LinkReader& r) {
    if (split_role() != split_screen) return;
    const std::uint16_t n = r.u16();
    std::vector<std::string> next;
    if (n <= 64) next.reserve(n);
    for (std::uint16_t i = 0; i < n && r.ok(); ++i) {
        std::string t = r.str();
        if (split_forwardable_topic(t.c_str())) next.push_back(std::move(t));
    }
    if (!r.at_end()) return;
    wanted_topics() = std::move(next);
}

void on_event(LinkReader& r) {
    if (split_role() != split_world) return;
    const std::string topic = r.str();
    const std::string payload = r.str();
    const bool pub = r.u8() != 0;
    if (!r.at_end() || !split_forwardable_topic(topic.c_str())) return;
    if (topic == BLSE_MSG_KEY_DOWN || topic == BLSE_MSG_KEY_UP) {
        const std::size_t nul = payload.find('\0');
        const std::string name = nul == std::string::npos ? payload : payload.substr(0, nul);
        const int key = key_from_name(name.c_str());
        if (key >= 0) input_set_mirrored_key(key, topic == BLSE_MSG_KEY_DOWN);
    } else if (topic == BLSE_MSG_CONTROL_DOWN || topic == BLSE_MSG_CONTROL_UP) {
        const std::size_t nul = payload.find('\0');
        if (nul != std::string::npos) {
            const std::string cmd = payload.substr(0, nul);
            const std::string name = payload.substr(nul + 1);
            const int key = key_from_name(name.c_str());
            if (key >= 0) input_set_mirrored_control(key, topic == BLSE_MSG_CONTROL_DOWN ? cmd.c_str() : "");
        }
    }
    if (pub && bridge_bus) {
        MirroredScope mirrored;
        try { bridge_bus->publish(topic.c_str(), payload.data(), payload.size()); } catch (...) {}
    }
}

void on_cmd(LinkReader& r) {
    if (split_role() != split_world || !bridge_console) return;
    const std::string name = r.str();
    const std::string args = r.str();
    if (!r.at_end() || name.empty()) return;
    std::string captured;
    bridge_console->run(name.c_str(), args.c_str(), &captured);
    if (!captured.empty()) {
        for (const std::string& chunk : split_chunk_world_output(captured)) {
            LinkWriter w;
            w.str(chunk);
            split_bridge_send("print", w);
        }
    }
}

void on_print(LinkReader& r) {
    if (split_role() != split_screen || !bridge_console) return;
    const std::string text = r.str();
    if (!r.at_end() || text.empty()) return;
    const std::string prefixed = split_prefix_world_lines(text);
    bridge_console->print(prefixed.c_str());
}

#ifdef BLSE_OFFLINE_TESTS
LinkTestSender test_sender = nullptr;
#endif

void log_bad_once(const char* topic) {
    if (!bridge_log || !topic) return;
    auto& logged = bad_topics_logged();
    for (const auto& s : logged) if (s == topic) return;
    try { logged.push_back(topic); } catch (...) {}
    char line[220];
    sprintf_s(line, "split bridge: ignored malformed message on '%.128s' (further reports suppressed)", topic);
    bridge_log(line);
}

void run_drop_hooks() {
    for (auto fn : drop_hooks()) {
        if (!fn) continue;
        try { fn(); } catch (...) {}
    }
}

void run_snapshot_providers() {
    for (auto fn : snapshot_providers()) {
        if (!fn) continue;
        try { fn(); } catch (...) {}
    }
}

void on_shown(LinkReader& r) {
    const std::string map = r.str();
    if (!r.ok()) return;
    (void)map;
    if (split_role() != split_world) return;
    LinkWriter begin;
    split_bridge_send("snapshot_begin", begin);
    run_snapshot_providers();
    LinkWriter end;
    split_bridge_send("snapshot_end", end);
}

void on_snapshot_begin(LinkReader&) {
    if (split_role() == split_screen) run_drop_hooks();
}

void on_snapshot_end(LinkReader&) {}
}

void split_bridge_on(const char* name, LinkHandler handler) {
    if (!name || !*name || !handler) return;
    auto& list = handlers();
    for (auto& h : list) {
        if (h.name == name) { h.fn = handler; return; }
    }
    try { list.push_back({name, handler}); } catch (...) {}
}

bool split_bridge_send_raw(const char* name, const std::string& payload) {
    if (!name || !*name) return false;
#ifdef BLSE_OFFLINE_TESTS
    if (test_sender) {
        if (split_role() == split_none || !split_linked()) return false;
        test_sender(name, payload);
        return true;
    }
#endif
    if (split_role() == split_none || !split_linked()) return false;
    std::string topic = "blse.link.";
    topic += name;
    return split_send(topic.c_str(), payload.data(), payload.size());
}

bool split_bridge_send(const char* name, const LinkWriter& writer) {
    if (!writer.ok()) return false;
    return split_bridge_send_raw(name, writer.data());
}

void split_bridge_on_link(void (*up)(), void (*down)()) {
    try {
        if (up) up_hooks().push_back(up);
        if (down) down_hooks().push_back(down);
    } catch (...) {}
}

void split_bridge_snapshot(void (*provider)()) {
    if (!provider) return;
    try { snapshot_providers().push_back(provider); } catch (...) {}
}

void split_bridge_on_drop(void (*drop)()) {
    if (!drop) return;
    try { drop_hooks().push_back(drop); } catch (...) {}
}

void split_bridge_init(MessageBus& bus, void (*log)(const char*)) {
    bridge_bus = &bus;
    bridge_log = log;
    if (split_role() == split_screen) bus.set_publish_tap(on_window_publish_tap);
    if (bridge_initialized) return;
    bridge_initialized = true;
    split_bridge_on("shown", on_shown);
    split_bridge_on("snapshot_begin", on_snapshot_begin);
    split_bridge_on("snapshot_end", on_snapshot_end);
    split_bridge_on("interest", on_interest);
    split_bridge_on("key_watch", on_key_watch);
    split_bridge_on("event", on_event);
    split_bridge_on("cmd", on_cmd);
    split_bridge_on("print", on_print);
}

void split_bridge_set_console(ConsoleRegistry* console) { bridge_console = console; }

bool split_forwardable_topic(const char* topic) {
    if (!topic) return false;
    for (const char* t : forwardable_topics)
        if (std::strcmp(t, topic) == 0) return true;
    return false;
}

std::vector<std::string> split_compute_interest(const MessageBus& bus) {
    std::vector<std::string> out;
    for (const char* t : forwardable_topics)
        if (bus.external_subscriber_count(t) > 0) out.emplace_back(t);
    return out;
}

bool split_wanted(const char* topic) {
    if (split_role() != split_screen || !split_linked() || !topic) return false;
    return in_list(wanted_topics(), topic);
}

void split_bridge_sync_interest() {
    if (split_role() != split_world || !bridge_bus || !split_linked()) return;
    const std::uint64_t rev = bridge_bus->revision();
    if (rev == last_interest_rev) return;
    last_interest_rev = rev;
    auto next = split_compute_interest(*bridge_bus);
    if (next == last_interest_sent()) return;
    last_interest_sent() = next;
    send_interest(next);
}

void split_bridge_request_key_mirror() {
    if (split_role() != split_world) return;
    world_key_mirror_wanted = true;
    if (!world_key_mirror_sent && split_linked()) {
        LinkWriter w;
        if (split_bridge_send("key_watch", w)) world_key_mirror_sent = true;
    }
}

void split_bridge_engine_restart() {
    world_key_mirror_wanted = false;
    world_key_mirror_sent = false;
    screen_key_mirror_wanted = false;
}

std::vector<std::string> split_chunk_world_output(const std::string& text, std::size_t max_bytes) {
    std::vector<std::string> chunks;
    if (text.empty()) return chunks;
    const std::size_t cap = max_bytes == 0 ? 1 : (max_bytes > 0xFFFFu ? 0xFFFFu : max_bytes);
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t len = text.size() - pos;
        if (len > cap) {
            len = cap;
            const std::size_t nl = text.rfind('\n', pos + cap - 1);
            if (nl != std::string::npos && nl >= pos) len = nl - pos + 1;
        }
        chunks.emplace_back(text, pos, len);
        pos += len;
    }
    return chunks;
}

std::string split_prefix_world_lines(const std::string& text) {
    std::string out;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t nl = text.find('\n', pos);
        const bool has_nl = nl != std::string::npos;
        const std::size_t end = has_nl ? nl : text.size();
        out += "[world] ";
        out.append(text, pos, end - pos);
        if (has_nl) out.push_back('\n');
        pos = has_nl ? nl + 1 : text.size();
    }
    return out;
}

void split_bridge_dispatch(const char* topic, const std::string& payload) {
    if (!topic || std::strncmp(topic, "blse.link.", 10) != 0) return;
    const char* name = topic + 10;
    LinkHandler fn = nullptr;
    for (const auto& h : handlers()) {
        if (h.name == name) { fn = h.fn; break; }
    }
    if (!fn) return; // unknown internal name: ignored
    LinkReader r(payload.data(), payload.size());
    if (!r.ok()) { log_bad_once(topic); return; }
    try { fn(r); } catch (...) { log_bad_once(topic); return; }
    if (!r.ok()) log_bad_once(topic);
}

void split_bridge_link_changed(bool now_linked) {
    if (now_linked) {
        if (split_role() == split_world && bridge_bus) {
            last_interest_rev = bridge_bus->revision();
            auto next = split_compute_interest(*bridge_bus);
            last_interest_sent() = next;
            if (!next.empty()) send_interest(next);
        }
        if (split_role() == split_world && world_key_mirror_wanted) {
            LinkWriter w;
            world_key_mirror_sent = split_bridge_send("key_watch", w);
        }
        for (auto fn : up_hooks()) {
            if (!fn) continue;
            try { fn(); } catch (...) {}
        }
    } else {
        if (split_role() == split_screen) {
            wanted_topics().clear();
            screen_key_mirror_wanted = false;
            last_ui_frame_sent_ms = 0;
        }
        if (split_role() == split_world) {
            last_interest_rev = ~static_cast<std::uint64_t>(0);
            last_interest_sent().clear();
            world_key_mirror_sent = false;
            input_clear_mirrored_keys();
        }
        for (auto fn : down_hooks()) {
            if (!fn) continue;
            try { fn(); } catch (...) {}
        }
        if (split_role() == split_screen) run_drop_hooks();
    }
    if (bridge_bus) {
        const char flag = now_linked ? '1' : '0';
        try { bridge_bus->publish(BLSE_MSG_SPLIT_LINK, &flag, 1); } catch (...) {}
    }
}

void split_bridge_notify_shown(const std::string& map) {
    if (split_role() != split_screen || !split_linked()) return;
    LinkWriter w;
    w.str(map);
    split_bridge_send("shown", w);
}

#ifdef BLSE_OFFLINE_TESTS
void split_bridge_set_test_sender(LinkTestSender fn) { test_sender = fn; }
void split_bridge_run_snapshot_for_tests() { run_snapshot_providers(); }
void split_bridge_run_drop_for_tests() { run_drop_hooks(); }
void split_bridge_set_wanted_for_tests(const std::vector<std::string>& topics) { wanted_topics() = topics; }
void split_bridge_tap_for_tests(const char* topic, const void* payload, std::size_t size) { on_window_publish_tap(topic, payload, size); }
void split_bridge_clear_bus_for_tests() { bridge_bus = nullptr; }
void split_bridge_reset_key_mirror_for_tests() {
    world_key_mirror_wanted = false;
    world_key_mirror_sent = false;
    screen_key_mirror_wanted = false;
}
#endif
}
