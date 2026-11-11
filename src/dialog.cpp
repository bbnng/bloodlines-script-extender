#include "dialog.h"
#include "blse_api.h"
#include "dialog_content.h"
#include "dialog_control.h"
#include "game_entities.h"
#include "inline_hook.h"
#include "module_check.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
namespace blse {
namespace {
constexpr std::uintptr_t preferred_base = 0x10000000;
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";

// Profile vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd.
constexpr std::size_t rva_pick = 0xe4bd0;      // CDialog::Pick(int choice), thiscall, ret 4
constexpr std::size_t rva_npc_line = 0xe8100;  // CDialog::process_npc_line(char* packet), thiscall, ret 4
// Called by CDialog::fill_packet after process_npc_line (both thiscall):
constexpr std::size_t rva_responses = 0xe82d0; // int get_pc_responses(int* lines): replies whose condition passed (<= 4), ret 4
constexpr std::size_t rva_pc_line = 0xe8520;   // int process_pc_line(int line, int slot, char* packet), ret 0xc; >= 1: shown in `slot`
// sub esp,3Ch / sub esp,38h ; mov eax,[0x109f3680]
const unsigned char responses_prologue[8] = {0x83, 0xEC, 0x3C, 0xA1, 0x80, 0x36, 0x9F, 0x10};
const unsigned char pc_line_prologue[8] = {0x83, 0xEC, 0x38, 0xA1, 0x80, 0x36, 0x9F, 0x10};
// The packet: the NPC's text at +0 (0x800 bytes), reply `slot`'s text at +0x804 + 0x800 * slot.
constexpr std::size_t packet_text_size = 0x800, packet_reply_text = 0x804;
// mov eax,[0x109f3680] ; mov edx,[0x109f3620]
const unsigned char pick_prologue[11] = {0xA1, 0x80, 0x36, 0x9F, 0x10, 0x8B, 0x15, 0x20, 0x36, 0x9F, 0x10};
// sub esp,34h ; mov eax,[0x109f3680]
const unsigned char npc_prologue[8] = {0x83, 0xEC, 0x34, 0xA1, 0x80, 0x36, 0x9F, 0x10};

constexpr std::size_t off_file = 8, off_line = 0x2830, off_replies = 0x2834, off_reply_lines = 0x2838;

InlineHook pick_hook, npc_hook, responses_hook, pc_line_hook;
DialogControl* control = nullptr; // set when all dialogue control hooks are installed
bool reported_all_hidden = false;
// Replacement texts decided in get_pc_responses for the replies about to be shown.
struct PendingText { int line; std::string text; };
PendingText pending[4];
int pending_count = 0;
MessageBus* bus = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
bool reported_failure = false;

typedef std::uint32_t (__fastcall* MethodFn)(void*, void*, int);
typedef int (__fastcall* PcLineFn)(void*, void*, int, int, char*);

void relocate(unsigned char* bytes, std::size_t at, std::uintptr_t delta) {
    std::uint32_t v;
    std::memcpy(&v, bytes + at, 4);
    v += static_cast<std::uint32_t>(delta);
    std::memcpy(bytes + at, &v, 4);
}

// Resolves the NPC's EHANDLE (dialog +0) to its entity, or null.
const void* npc_entity(const void* dialog) {
    std::uint32_t handle = 0xFFFFFFFFu;
    __try { handle = *static_cast<const std::uint32_t*>(dialog); } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
    return entity_from_handle(handle);
}

void append(std::string& p, const std::string& field) { p.append(field).push_back('\0'); }

int read_int(const void* base, std::size_t offset) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(base) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void npc_fields(const void* dialog, std::string& p) {
    const void* npc = npc_entity(dialog);
    append(p, entity_classname(npc));
    append(p, entity_name(npc));
}

void publish(const char* topic, std::string& payload) {
    if (!payload.empty() && payload.back() == '\0') payload.pop_back();
    InternalsScope internals; // Python subscribers run at the next safe point
    bus->publish(topic, payload.data(), payload.size());
}

bool wanted(const char* topic) { return bus && GetCurrentThreadId() == main_thread && bus->subscriber_count(topic); }

void report_exception() {
    if (!reported_failure && log_fn) log_fn("dialog: a subscriber threw a C++ exception (further reports suppressed)");
    reported_failure = true;
}

bool controlled() { return control && control->active() && GetCurrentThreadId() == main_thread; }

// Copies `text` into a game buffer of `capacity` bytes (cut to fit, always terminated).
void write_text(char* buffer, std::size_t capacity, const std::string& text) {
    const std::size_t n = text.size() < capacity - 1 ? text.size() : capacity - 1;
    __try {
        std::memcpy(buffer, text.data(), n);
        buffer[n] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Asks the rules and filters about `line`. False if it is a reply to hide; `text` receives a
// replacement text (empty: unchanged).
bool decide_line(const void* dialog, const std::string& file, int line, bool reply, std::string& text) {
    std::string male, female;
    read_line_text(dialog, line, male, female);
    const void* npc = npc_entity(dialog);
    const std::string npc_class = entity_classname(npc), npc_name = entity_name(npc);
    BLSE_DialogLine d = {sizeof(BLSE_DialogLine), file.c_str(), npc_class.c_str(), npc_name.c_str(), line, reply ? 1 : 0,
                         male.c_str(), female.c_str(), 1, nullptr};
    bool visible = true;
    control->decide(d, visible, text);
    return visible;
}

std::uint32_t __fastcall hook_pick(void* self, void* edx, int choice) {
    const bool watch = wanted(BLSE_MSG_DIALOG_CHOICE) && choice >= 0;
    DialogView view;
    int reply_line = -1;
    std::string male, female;
    const bool ok = watch && read_dialog(self, view) && choice < view.replies && read_reply(self, choice, reply_line);
    if (ok) read_line_text(self, reply_line, male, female);
    const std::uint32_t r = reinterpret_cast<MethodFn>(pick_hook.original())(self, edx, choice);
    if (ok) {
        try {
            const int next = read_int(self, off_line);
            // Payload: file, NPC class, NPC name, choice (1-based), reply line, next line, reply text
            // (male player), reply text (female player).
            std::string p;
            append(p, view.file);
            npc_fields(self, p);
            append(p, std::to_string(choice + 1));
            append(p, std::to_string(reply_line));
            append(p, std::to_string(next));
            append(p, male);
            append(p, female);
            publish(BLSE_MSG_DIALOG_CHOICE, p);
        } catch (...) { report_exception(); }
    }
    return r;
}

std::uint32_t __fastcall hook_npc_line(void* self, void* edx, int arg) {
    if (wanted(BLSE_MSG_DIALOG_LINE)) {
        DialogView view;
        if (read_dialog(self, view)) {
            try {
                std::string male, female;
                read_line_text(self, view.line, male, female);
                // Payload: file, NPC class, NPC name, line number, text (male player), text (female player).
                std::string p;
                append(p, view.file);
                npc_fields(self, p);
                append(p, std::to_string(view.line));
                append(p, male);
                append(p, female);
                publish(BLSE_MSG_DIALOG_LINE, p);
            } catch (...) { report_exception(); }
        }
    }
    const std::uint32_t r = reinterpret_cast<MethodFn>(npc_hook.original())(self, edx, arg);
    if (r && arg && controlled()) {
        DialogView view;
        std::string text;
        try {
            if (read_dialog(self, view) && decide_line(self, view.file, view.line, false, text) && !text.empty())
                write_text(reinterpret_cast<char*>(arg), packet_text_size, text);
        } catch (...) { report_exception(); }
    }
    return r;
}

int __fastcall hook_responses(void* self, void* edx, int* lines) {
    pending_count = 0;
    int count = reinterpret_cast<int (__fastcall*)(void*, void*, int*)>(responses_hook.original())(self, edx, lines);
    if (lines && count >= 0 && count <= 4) count = offer_replies(self, lines, count); // mods' reply links (dialog_content.h)
    if (count <= 0 || count > 4 || !lines || !controlled()) return count;
    DialogView view;
    if (!read_dialog(self, view)) return count;
    int kept[4];
    std::string texts[4], all_texts[4];
    int shown = 0;
    try {
        for (int i = 0; i < count; ++i) {
            std::string text;
            const bool visible = decide_line(self, view.file, lines[i], true, text);
            all_texts[i] = text;
            if (!visible) continue; // hidden
            kept[shown] = lines[i];
            texts[shown] = std::move(text);
            ++shown;
        }
    } catch (...) { report_exception(); return count; }
    if (shown == 0) {
        // Shown after all, with their replacement texts.
        for (int i = 0; i < count; ++i) {
            pending[i].line = lines[i];
            pending[i].text = std::move(all_texts[i]);
        }
        pending_count = count;
        // The game would show "I do not have a valid reply." and leave the player stuck: keep them all.
        if (!reported_all_hidden && log_fn) {
            char line[400];
            sprintf_s(line, "dialog: every reply of line %d in %.260s would be hidden; showing them (logged once)", view.line, view.file.c_str());
            log_fn(line);
        }
        reported_all_hidden = true;
        return count;
    }
    for (int i = 0; i < shown; ++i) {
        lines[i] = kept[i];
        pending[i].line = kept[i];
        pending[i].text = std::move(texts[i]);
    }
    pending_count = shown;
    return shown;
}

int __fastcall hook_pc_line(void* self, void* edx, int line, int slot, char* packet) {
    const int r = reinterpret_cast<PcLineFn>(pc_line_hook.original())(self, edx, line, slot, packet);
    if (r >= 1 && packet && slot >= 0 && slot < 4 && GetCurrentThreadId() == main_thread) {
        for (int i = 0; i < pending_count; ++i) {
            if (pending[i].line != line || pending[i].text.empty()) continue;
            char* shown = packet + packet_reply_text + packet_text_size * slot;
            std::size_t prefix = 0;
            __try { prefix = reply_prefix_length(shown); } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
            if (prefix < packet_text_size - 4) write_text(shown + prefix, packet_text_size - 4 - prefix, pending[i].text);
            break;
        }
    }
    return r;
}
}
bool read_dialog(const void* dialog, DialogView& out) {
    if (!dialog) return false;
    char file[261] = {};
    int line = -1, replies = 0;
    __try {
        const auto* base = static_cast<const unsigned char*>(dialog);
        const char* data = *reinterpret_cast<const char* const*>(base + off_file);
        if (data) for (std::size_t k = 0; k < sizeof(file) - 1 && data[k]; ++k) file[k] = data[k];
        line = *reinterpret_cast<const int*>(base + off_line);
        replies = *reinterpret_cast<const int*>(base + off_replies);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (replies < 0 || replies > 8) replies = 0;
    out.file = file;
    out.line = line;
    out.replies = replies;
    return true;
}

bool read_reply(const void* dialog, int index, int& line) {
    if (!dialog || index < 0 || index >= 8) return false;
    __try {
        line = *reinterpret_cast<const int*>(static_cast<const unsigned char*>(dialog) + off_reply_lines + 4 * index);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

namespace {
bool copy_text(const char* source, char (&out)[1024]) {
    out[0] = 0;
    if (!source) return true;
    __try {
        std::size_t k = 0;
        for (; k < sizeof(out) - 1 && source[k]; ++k) out[k] = source[k];
        out[k] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
        return false;
    }
    return true;
}

// The loaded line entry for `line`: dialog +8 -> file data, +0x104 count, +0x10c entries of 0x34
// bytes (one 4-byte field per .dlg column: number, male text, female text, next, ...).
const unsigned char* find_line(const void* dialog, int line) {
    __try {
        const auto* data = *reinterpret_cast<const unsigned char* const*>(static_cast<const unsigned char*>(dialog) + off_file);
        if (!data) return nullptr;
        const int count = *reinterpret_cast<const int*>(data + 0x104);
        const auto* entries = *reinterpret_cast<const unsigned char* const*>(data + 0x10c);
        if (!entries || count <= 0 || count > 100000) return nullptr;
        for (int i = 0; i < count; ++i)
            if (*reinterpret_cast<const int*>(entries + 0x34 * i) == line) return entries + 0x34 * i;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return nullptr;
}

const char* field_pointer(const unsigned char* entry, int column) {
    __try { return *reinterpret_cast<const char* const*>(entry + 4 * column); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
}

bool read_line_text(const void* dialog, int line, std::string& male, std::string& female) {
    male.clear();
    female.clear();
    if (!dialog || line <= 0) return false;
    const unsigned char* entry = find_line(dialog, line);
    if (!entry) return false;
    char m[1024], f[1024];
    const bool ok = copy_text(field_pointer(entry, 1), m) && copy_text(field_pointer(entry, 2), f);
    male = m;
    female = f;
    return ok;
}
DialogResult install_dialog(HMODULE vampire, const char* profile, MessageBus& message_bus, DialogControl& dialog_control, DWORD thread,
                            void (*log)(const char*)) {
    if (!profile || std::strcmp(profile, supported_profile)) return {false, "not available for this game build (needs a recognized build profile)"};
    if (!vampire) return {false, "vampire.dll is not loaded"};
    auto* base = reinterpret_cast<unsigned char*>(vampire);
    const std::uintptr_t delta = reinterpret_cast<std::uintptr_t>(base) - preferred_base;
    unsigned char pick_expected[11], npc_expected[8];
    std::memcpy(pick_expected, pick_prologue, sizeof(pick_expected));
    relocate(pick_expected, 1, delta);
    relocate(pick_expected, 7, delta);
    std::memcpy(npc_expected, npc_prologue, sizeof(npc_expected));
    relocate(npc_expected, 4, delta);
    if (!is_module_code(vampire, base + rva_pick) || !is_module_code(vampire, base + rva_npc_line)) return {false, "dialog method address is not code"};
    const HookResult a = pick_hook.install(base + rva_pick, pick_expected, sizeof(pick_expected), reinterpret_cast<void*>(hook_pick));
    if (a != HookResult::installed && a != HookResult::already_installed) return {false, describe(a)};
    const HookResult b = npc_hook.install(base + rva_npc_line, npc_expected, sizeof(npc_expected), reinterpret_cast<void*>(hook_npc_line));
    if (b != HookResult::installed && b != HookResult::already_installed) {
        pick_hook.uninstall(); // all or nothing
        return {false, describe(b)};
    }
    bus = &message_bus;
    main_thread = thread;
    log_fn = log;
    // Dialogue control is optional: the events above work without it.
    unsigned char responses_expected[8], pc_line_expected[8];
    std::memcpy(responses_expected, responses_prologue, sizeof(responses_expected));
    relocate(responses_expected, 4, delta);
    std::memcpy(pc_line_expected, pc_line_prologue, sizeof(pc_line_expected));
    relocate(pc_line_expected, 4, delta);
    HookResult c = HookResult::bad_arguments, e = HookResult::bad_arguments;
    if (is_module_code(vampire, base + rva_responses) && is_module_code(vampire, base + rva_pc_line)) {
        c = responses_hook.install(base + rva_responses, responses_expected, sizeof(responses_expected), reinterpret_cast<void*>(hook_responses));
        if (c == HookResult::installed || c == HookResult::already_installed)
            e = pc_line_hook.install(base + rva_pc_line, pc_line_expected, sizeof(pc_line_expected), reinterpret_cast<void*>(hook_pc_line));
    }
    const auto ok = [](HookResult h) { return h == HookResult::installed || h == HookResult::already_installed; };
    if (ok(c) && ok(e)) control = &dialog_control;
    else {
        control = nullptr;
        if (log) {
            char line[200];
            sprintf_s(line, "dialog: reply hiding and text replacement unavailable (%s)", describe(ok(c) ? e : c));
            log(line);
        }
    }
    return {true, "installed"};
}
}
