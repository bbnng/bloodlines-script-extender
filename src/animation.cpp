#include "animation.h"
#include "blse_api.h"
#include "entity_outputs.h"
#include "game_entities.h"
#include "game_events.h"
#include "gameplay_events.h"
#include "inline_hook.h"
#include "menus.h"
#include "models.h"
#include "module_check.h"
#include "npc_ai.h"
#include "patch_registry.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
namespace blse {
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uint32_t rva_lookup = 0x8f7b0, rva_name = 0x8fe80, rva_activity = 0x90020, rva_flags = 0x90ef0,
                        rva_duration = 0x91080, rva_reset_sequence = 0x260a50, rva_reset_info = 0x90950,
                        rva_finished_thunk = 0x12bf2, rva_finished = 0x91c80, rva_maintain = 0x2727d0, rva_resolve = 0x272130,
                        rva_act_index = 0x412520, rva_act_name = 0x412550, rva_model_ptr = 0x952d0;
// push ebx; push ebp; mov ebp,ecx; push esi; test ebp,ebp; push edi; jz; mov ecx,[ebp+26Ch]
const unsigned char lookup_code[14] = {0x53, 0x55, 0x8B, 0xE9, 0x56, 0x85, 0xED, 0x57, 0x74, 0x11, 0x8B, 0x8D, 0x6C, 0x02};
// test ecx,ecx; jz; mov edx,[ecx+26Ch]; test edx,edx (GetSequenceName; GetSequenceCycleRate starts alike)
const unsigned char name_code[12] = {0x85, 0xC9, 0x74, 0x11, 0x8B, 0x91, 0x6C, 0x02, 0x00, 0x00, 0x85, 0xD2};
// push ecx; push ebx; push ebp; push esi; push edi; mov edi,ecx; test edi,edi; mov [esp+10h],edi
const unsigned char activity_code[13] = {0x51, 0x53, 0x55, 0x56, 0x57, 0x8B, 0xF9, 0x85, 0xFF, 0x89, 0x7C, 0x24, 0x10};
// push ebx; mov ebx,ecx; push ebp; push esi; test ebx,ebx; push edi; jz; mov ecx,[ebx+26Ch]
const unsigned char flags_code[14] = {0x53, 0x8B, 0xD9, 0x55, 0x56, 0x85, 0xDB, 0x57, 0x74, 0x11, 0x8B, 0x8B, 0x6C, 0x02};
// push ebx; push ebp; push esi; mov esi,ecx; test esi,esi; push edi; jz; mov ecx,[esi+26Ch]
const unsigned char duration_code[14] = {0x53, 0x55, 0x56, 0x8B, 0xF1, 0x85, 0xF6, 0x57, 0x74, 0x11, 0x8B, 0x8E, 0x6C, 0x02};
// push ebx; push ebp; mov ebx,[esp+0Ch]; push esi; mov esi,ecx; push edi; mov eax,[esi+224h]
const unsigned char reset_sequence_code[16] = {0x53, 0x55, 0x8B, 0x5C, 0x24, 0x0C, 0x56, 0x8B, 0xF1, 0x57, 0x8B, 0x86, 0x24, 0x02, 0x00, 0x00};
// push ebx; push esi; mov esi,ecx; xor ebx,ebx | cmp esi,ebx; jz (6 bytes taken by the hook)
const unsigned char reset_info_code[10] = {0x53, 0x56, 0x8B, 0xF1, 0x33, 0xDB, 0x3B, 0xF3, 0x74, 0x11};
// test ecx,ecx; jz; mov ecx,[ecx+26Ch] (OnSequenceFinished: only a scope trace in this game)
const unsigned char finished_code[10] = {0x85, 0xC9, 0x74, 0x11, 0x8B, 0x89, 0x6C, 0x02, 0x00, 0x00};
// push esi; mov esi,ecx; test esi,esi | jz; mov ecx,[esi+26Ch] (5 bytes taken)
const unsigned char maintain_code[13] = {0x56, 0x8B, 0xF1, 0x85, 0xF6, 0x74, 0x11, 0x8B, 0x8E, 0x6C, 0x02, 0x00, 0x00};
// push ebx; mov ebx,[esp+0Ch] | push ebp; mov ebp,[esp+14h]; push esi; push edi; mov esi,ecx (5 bytes taken)
const unsigned char resolve_code[14] = {0x53, 0x8B, 0x5C, 0x24, 0x0C, 0x55, 0x8B, 0x6C, 0x24, 0x14, 0x56, 0x57, 0x8B, 0xF1};
// mov eax,[esp+4]; push eax; call (relative, same module)
const unsigned char act_index_code[10] = {0x8B, 0x44, 0x24, 0x04, 0x50, 0xE8, 0xF6, 0xFE, 0xFF, 0xFF};
const unsigned char act_name_code[10] = {0x8B, 0x44, 0x24, 0x04, 0x50, 0xE8, 0x16, 0xFF, 0xFF, 0xFF};

constexpr std::size_t classname_offset = 0x11c, name_offset = 0x26c, anim_time = 0x174, last_sequence = 0x650,
                      finished_flag = 0x65c, loops_flag = 0x65d, sequence_offset = 0x6f0, rate_offset = 0x6f4, cycle_offset = 0x6f8,
                      activity_offset = 0xfec, ideal_activity_offset = 0xff0, npc_state_offset = 0x5cc0, npc_schedule_offset = 0x5c38,
                      schedule_name = 0x40, npc_task_index = 0x5c40;
constexpr int max_sequences = 4096, max_activity = 8192;
constexpr int state_dead = 7, state_script = 4, state_dialog = 12;
constexpr DWORD still_wait_ms = 1500; // a 'still' play starts at the latest after this
// a 'still' play started together with the waiting schedule keeps its sequence this long
// against the game's own changes while the schedule's first tasks run (stop moving, ACT_IDLE).
constexpr DWORD still_settle_ms = 1500;

MessageBus* bus = nullptr;
DWORD main_thread = 0;
void (*log_fn)(const char*) = nullptr;
bool available = false;
unsigned char* base = nullptr;
HMODULE module = nullptr;

typedef int(__fastcall* LookupFn)(const void*, void*, const char*);
typedef const char*(__fastcall* NameFn)(const void*, void*, int);
typedef int(__fastcall* IntOfSeqFn)(const void*, void*, int);
typedef float(__fastcall* FloatOfSeqFn)(const void*, void*, int);
typedef void(__fastcall* ResetSequenceFn)(void*, void*, int);
typedef void(__fastcall* ThisFn)(void*, void*);
typedef void(__fastcall* ResolveFn)(void*, void*, int, int*, int*, int);
typedef int(__cdecl* ActIndexFn)(const char*);
typedef const char*(__cdecl* ActNameFn)(int);
typedef const void*(__fastcall* ModelPtrFn)(const void*, void*, int);

bool code_is(const void* code, const unsigned char* expected, std::size_t n) {
    __try { return std::memcmp(code, expected, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
template <class T> T at(std::uint32_t rva) { return reinterpret_cast<T>(base + rva); }
int read_int(const void* e, std::size_t o) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(e) + o); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
float read_float(const void* e, std::size_t o) {
    __try { return *reinterpret_cast<const float*>(static_cast<const unsigned char*>(e) + o); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
unsigned char read_byte(const void* e, std::size_t o) {
    __try { return *(static_cast<const unsigned char*>(e) + o); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
const void* read_pointer(const void* e, std::size_t o) {
    __try { return *reinterpret_cast<const void* const*>(static_cast<const unsigned char*>(e) + o); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void write_float(void* e, std::size_t o, float v) {
    __try { *reinterpret_cast<float*>(static_cast<unsigned char*>(e) + o) = v; }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void write_byte(void* e, std::size_t o, unsigned char v) {
    __try { *(static_cast<unsigned char*>(e) + o) = v; }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// Copies a C string the game returned (up to 127 characters); "" if unreadable.
void copy_text(const char* p, char (&out)[128]) {
    out[0] = 0;
    __try {
        std::size_t i = 0;
        if (p) for (; i < sizeof(out) - 1 && p[i]; ++i) out[i] = p[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
}

bool ready() { return available && GetCurrentThreadId() == main_thread && level_running(); }
bool is_animating(const void* e) { return e && rtti_derives_from(e, ".?AVCBaseAnimating@@"); }
bool is_npc(const void* e) { return e && rtti_derives_from(e, ".?AVCAI_BaseNPC@@"); }
bool is_combat_character(const void* e) { return e && rtti_derives_from(e, ".?AVCBaseCombatCharacter@@"); }
const void* animating_of(std::uint32_t ref) {
    const void* e = entity_from_ref(ref);
    return is_animating(e) ? e : nullptr;
}

// --- the game's functions (faults contained) ---
const void* call_model_ptr(const void* e, int which) {
    __try { return at<ModelPtrFn>(rva_model_ptr)(e, nullptr, which); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
int call_lookup(const void* e, const char* name) {
    __try { return at<LookupFn>(rva_lookup)(e, nullptr, name); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
void call_name(const void* e, int seq, char (&out)[128]) {
    const char* p = nullptr;
    __try { p = at<NameFn>(rva_name)(e, nullptr, seq); }
    __except (EXCEPTION_EXECUTE_HANDLER) { p = nullptr; }
    copy_text(p, out);
}
int call_int(std::uint32_t rva, const void* e, int seq, int fallback) {
    __try { return at<IntOfSeqFn>(rva)(e, nullptr, seq); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return fallback; }
}
float call_duration(const void* e, int seq) {
    __try { return at<FloatOfSeqFn>(rva_duration)(e, nullptr, seq); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool call_reset_sequence(void* e, int seq) {
    __try { at<ResetSequenceFn>(rva_reset_sequence)(e, nullptr, seq); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int call_act_index(const char* name) {
    __try { return at<ActIndexFn>(rva_act_index)(name); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
void call_act_name(int activity, char (&out)[128]) {
    const char* p = nullptr;
    __try { p = at<ActNameFn>(rva_act_name)(activity); }
    __except (EXCEPTION_EXECUTE_HANDLER) { p = nullptr; }
    copy_text(p, out);
}
int count_of(const void* hdr) {
    int n = -1;
    __try { n = header_sequence_count(hdr); }
    __except (EXCEPTION_EXECUTE_HANDLER) { n = -1; }
    return n;
}
// The number of sequences the game numbers for this entity: its model, then extra models 0 and 1.
int sequence_count(const void* e) {
    int total = 0;
    for (int which = -1; which < 2; ++which) {
        const void* hdr = call_model_ptr(e, which);
        if (!hdr) continue;
        const int n = count_of(hdr);
        if (n < 0) return total;
        total += n;
        if (total > max_sequences) return max_sequences;
    }
    return total;
}
void sequence_name(const void* e, int seq, char (&out)[128]) {
    call_name(e, seq, out);
    if (!std::strcmp(out, "sequence not found") || !std::strcmp(out, "Unknown")) out[0] = 0;
}

// --- events ---
bool wanted(const char* topic) { return bus && bus->subscriber_count(topic); }
void add(std::string& s, const char* field, bool last = false) {
    s += field ? field : "";
    if (!last) s.push_back('\0');
}
void add_number(std::string& s, long v, bool last = false) {
    char n[16];
    sprintf_s(n, "%ld", v);
    add(s, n, last);
}
void add_entity(std::string& s, const void* e) {
    char text[128];
    add_number(s, static_cast<long>(entity_handle(e)));
    read_entity_string(e, classname_offset, text);
    add(s, text);
    read_entity_string(e, name_offset, text);
    add(s, text);
}
void add_sequence(std::string& s, const void* e, int seq) {
    char text[128];
    add_number(s, seq);
    sequence_name(e, seq, text);
    add(s, text);
    call_act_name(call_int(rva_activity, e, seq, -1), text);
    add(s, text);
}
void publish(const char* topic, const std::string& payload) {
    try {
        InternalsScope internals; // inside the game's think: Python gets it at the next safe point
        bus->publish(topic, payload.data(), payload.size());
    } catch (...) {}
}

// --- plays held against the AI ---
// settle_until: 0, or (a 'still' play started with its waiting schedule) the time until which a
// sequence the game sets itself is replaced by the mod's again instead of ending the hold.
struct Hold { std::uint32_t handle; int sequence; float rate; bool loop, still; DWORD settle_until; };
std::vector<Hold> holds;
struct Pending { std::uint32_t handle; int sequence; float rate; unsigned flags; DWORD since; };
std::vector<Pending> pending;
bool starting = false; // BLSE itself is setting a sequence (its own ResetSequence call)
bool reapplying = false; // BLSE puts a settling hold's sequence back (no events for that blip)

Hold* hold_of(std::uint32_t handle) {
    for (auto& h : holds)
        if (h.handle == handle) return &h;
    return nullptr;
}
bool in_wait_schedule(const void* npc) {
    const void* schedule = read_pointer(npc, npc_schedule_offset);
    if (!schedule) return false;
    char name[128];
    copy_text(static_cast<const char*>(read_pointer(schedule, schedule_name)), name);
    return std::strstr(name, "WAIT_FOR_SCRIPT") != nullptr;
}
std::vector<std::uint32_t> waits_to_end; // 'still' NPCs whose waiting schedule ends at the next frame
// Ends a hold. The NPC's next think gives it its own animation again (MaintainActivity); a 'still'
// NPC's waiting schedule is ended with the game's own interrupt (ChangeSchedule "-") at the next
// frame (a hold also ends from inside the game's think, where no input should be sent).
void release(std::uint32_t handle) {
    bool still = false;
    for (std::size_t k = 0; k < holds.size(); ++k) {
        if (holds[k].handle != handle) continue;
        still = holds[k].still;
        holds.erase(holds.begin() + static_cast<std::ptrdiff_t>(k));
        break;
    }
    if (still) {
        try { waits_to_end.push_back(handle); } catch (...) {}
    }
}
void end_waits() {
    if (waits_to_end.empty()) return;
    std::vector<std::uint32_t> list;
    list.swap(waits_to_end);
    for (std::uint32_t handle : list) {
        const void* npc = entity_from_handle(handle);
        if (npc && is_npc(npc) && !hold_of(handle) && in_wait_schedule(npc)) fire_input(handle, "ChangeSchedule", "-", no_entity);
    }
}

// The game set another sequence on a 'still' NPC whose waiting schedule is still starting: the
// mod's comes back (same cycle, rate and looping), so the NPC never shows the game's one.
bool settling(const Hold& h, const void* npc) {
    if (!h.settle_until || static_cast<int>(GetTickCount() - h.settle_until) >= 0) return false;
    const int s = read_int(npc, npc_state_offset);
    return s != state_dead && s != state_script && s != state_dialog && in_wait_schedule(npc);
}
bool reapply(void* npc, const Hold& h, float cycle) {
    const Hold copy = h; // the call below re-enters the start hook
    reapplying = starting = true;
    const bool ok = call_reset_sequence(npc, copy.sequence);
    reapplying = starting = false;
    if (!ok) return false;
    write_float(npc, cycle_offset, cycle);
    write_float(npc, rate_offset, copy.rate);
    write_byte(npc, loops_flag, copy.loop ? 1 : 0);
    return true;
}

InlineHook reset_info_hook, maintain_hook, resolve_hook;
void* finished_original = nullptr; // OnSequenceFinished (the thunk's old target)
bool finished_patched = false;

void __fastcall hook_reset_info(void* self, void* edx) {
    const auto original = reinterpret_cast<ThisFn>(reset_info_hook.original());
    const bool events = wanted(BLSE_MSG_ANIM_STARTED) || wanted(BLSE_MSG_ANIM_ENDED);
    if (reapplying || (!events && holds.empty())) return original(self, edx);
    const int previous = read_int(self, last_sequence);
    const float cycle_before = read_float(self, cycle_offset);
    // A looping sequence's finished flag only marks a wrap (cleared again the same frame): it never ends.
    const bool was_finished = read_byte(self, finished_flag) != 0 && !read_byte(self, loops_flag);
    const bool animated = read_float(self, anim_time) != 0.0f; // 0 until its first frame
    original(self, edx);
    const int now = read_int(self, sequence_offset);
    try {
        const std::uint32_t handle = entity_handle(self);
        if (!starting) {
            const Hold* h = hold_of(handle);
            if (h && h->sequence != now) {
                if (settling(*h, self) && reapply(self, *h, cycle_before)) return; // the game's sequence never shows
                release(handle); // the game changed it itself
            }
        }
        if (animated && previous >= 0 && !was_finished && wanted(BLSE_MSG_ANIM_ENDED)) {
            std::string payload;
            add_entity(payload, self);
            add_sequence(payload, self, previous);
            add(payload, "interrupted", true);
            publish(BLSE_MSG_ANIM_ENDED, payload);
        }
        if (wanted(BLSE_MSG_ANIM_STARTED)) {
            std::string payload;
            add_entity(payload, self);
            add_sequence(payload, self, now);
            char text[128] = "";
            if (previous >= 0 && animated) sequence_name(self, previous, text);
            add(payload, text, true);
            publish(BLSE_MSG_ANIM_STARTED, payload);
        }
    } catch (...) {}
}

void __fastcall hook_finished(void* self, void* edx) {
    reinterpret_cast<ThisFn>(finished_original)(self, edx);
    if (!wanted(BLSE_MSG_ANIM_ENDED)) return;
    // The game calls this at every wrap of a looping sequence too (StudioFrameAdvance rva 0x8f120 sets
    // the finished flag when the cycle passes 1; HandleAnimEvents rva 0x91880 clears it again): a loop
    // does not end there, it ends when another sequence replaces it ("interrupted").
    if (read_byte(self, loops_flag)) return;
    try {
        std::string payload;
        add_entity(payload, self);
        add_sequence(payload, self, read_int(self, sequence_offset));
        add(payload, "finished", true);
        publish(BLSE_MSG_ANIM_ENDED, payload);
    } catch (...) {}
}

void __fastcall hook_maintain(void* self, void* edx) {
    const auto original = reinterpret_cast<ThisFn>(maintain_hook.original());
    if (holds.empty()) return original(self, edx);
    const std::uint32_t handle = entity_handle(self);
    Hold* h = hold_of(handle);
    if (!h) return original(self, edx);
    const int s = read_int(self, npc_state_offset);
    // (Without the start hook a sequence the game set while a 'still' play settles is seen here.)
    if (read_int(self, sequence_offset) != h->sequence && settling(*h, self)) reapply(self, *h, 0.0f);
    const bool gone = s == state_dead || s == state_script || s == state_dialog || read_int(self, sequence_offset) != h->sequence;
    const bool done = !h->loop && read_byte(self, finished_flag) != 0;
    if (gone || done) {
        try { release(handle); } catch (...) {}
        return original(self, edx);
    }
    // Kept: its rate and looping as the mod asked (the game resets both with every sequence).
    write_float(self, rate_offset, h->rate);
    write_byte(self, loops_flag, h->loop ? 1 : 0);
}

// --- rules and filters ---
std::vector<AnimationRule> rules;
struct Filter { Owner owner; AnimationFilter fn; void* user; };
std::vector<Filter> filters;

int choose(void* self, const AnimationRule& r) {
    if (r.sequences.empty()) return -1;
    const std::string& pick = r.sequences[r.sequences.size() == 1 ? 0 : static_cast<std::size_t>(std::rand()) % r.sequences.size()];
    return call_lookup(self, pick.c_str());
}
void model_name(const void* e, char (&out)[128]) {
    out[0] = 0;
    const void* hdr = call_model_ptr(e, -1);
    if (hdr) copy_text(static_cast<const char*>(hdr) + 0xc, out);
}

void __fastcall hook_resolve(void* self, void* edx, int activity, int* sequence, int* translated, int weapon) {
    reinterpret_cast<ResolveFn>(resolve_hook.original())(self, edx, activity, sequence, translated, weapon);
    const bool tell = wanted(BLSE_MSG_ANIM_CHOSEN);
    if (rules.empty() && filters.empty() && !tell) return;
    try {
        const int game_choice = read_int(sequence, 0);
        const int translated_now = read_int(translated, 0);
        int chosen = game_choice;
        const std::uint32_t handle = entity_handle(self);
        bool any = false;
        for (const auto& r : rules) any = any || r.activity == activity || r.activity == translated_now;
        if (any) {
            char cls[128], name[128], model[128];
            read_entity_string(self, classname_offset, cls);
            read_entity_string(self, name_offset, name);
            model_name(self, model);
            if (const AnimationRule* r = match_animation_rule(rules, activity, translated_now, handle, cls, name, model)) {
                const int s = choose(self, *r);
                if (s >= 0) chosen = s;
            }
        }
        if (!filters.empty()) {
            const std::vector<Filter> copy = filters; // a filter may add or remove filters
            const int count = sequence_count(self);
            for (const auto& f : copy) {
                const int s = f.fn(f.user, handle, activity, translated_now, chosen);
                if (s >= 0 && s < count) chosen = s;
            }
        }
        if (chosen != game_choice) *sequence = chosen;
        if (tell) {
            std::string payload;
            char text[128];
            add_entity(payload, self);
            call_act_name(activity, text);
            add(payload, text);
            call_act_name(translated_now, text);
            add(payload, text);
            sequence_name(self, chosen, text);
            add(payload, text);
            add(payload, chosen != game_choice ? "1" : "0", true);
            publish(BLSE_MSG_ANIM_CHOSEN, payload);
        }
    } catch (...) {}
}

// --- installing on first use ---
bool hook(InlineHook& h, std::uint32_t rva, const unsigned char* code, std::size_t size, void* detour, const char* label) {
    const HookResult r = h.install(base + rva, code, size, detour, internal_owner, label);
    if (r == HookResult::installed || r == HookResult::already_installed) return true;
    if (log_fn) {
        char line[200];
        sprintf_s(line, "animation: %s is not available (%s)", label, describe(r));
        log_fn(line);
    }
    return false;
}
bool events_installed = false, events_failed = false, reset_info_installed = false;
bool install_reset_info() {
    if (!reset_info_installed)
        reset_info_installed = hook(reset_info_hook, rva_reset_info, reset_info_code, 6, reinterpret_cast<void*>(&hook_reset_info), "BLSE: animation starts");
    return reset_info_installed;
}
void install_events() {
    if (events_installed || events_failed) return;
    events_failed = true;
    if (!install_reset_info()) return;
    // OnSequenceFinished starts with a short jump: its jump thunk (only StudioFrameAdvance and
    // DispatchAnimEvents call through it) is pointed at BLSE instead.
    unsigned char* thunk = base + rva_finished_thunk;
    unsigned char code[5];
    std::memcpy(code, thunk, 5);
    std::int32_t rel = 0;
    std::memcpy(&rel, code + 1, 4);
    if (code[0] == 0xE9 && thunk + 5 + rel == reinterpret_cast<unsigned char*>(&hook_finished)) {
        finished_original = base + rva_finished; // still patched (vampire.dll was not reloaded)
        finished_patched = true;
    } else if (code[0] != 0xE9 || thunk + 5 + rel != base + rva_finished || patch_registry().overlapping(reinterpret_cast<std::uintptr_t>(thunk), 5)) {
        if (log_fn) log_fn("animation: the end of a sequence is not reported (the game's code differs or is patched)");
    } else {
        finished_original = base + rva_finished;
        unsigned char patch[5] = {0xE9};
        const std::int32_t to = static_cast<std::int32_t>(reinterpret_cast<unsigned char*>(&hook_finished) - (thunk + 5));
        std::memcpy(patch + 1, &to, 4);
        if (write_protected(thunk, patch, 5)) {
            claim_internal_patch(thunk, 5, PatchKind::call, "animation ends");
            finished_patched = true;
        }
    }
    events_installed = true;
    events_failed = false;
}
bool maintain_installed = false;
bool install_maintain() {
    if (!maintain_installed) {
        maintain_installed = hook(maintain_hook, rva_maintain, maintain_code, 5, reinterpret_cast<void*>(&hook_maintain), "BLSE: held animations");
        if (maintain_installed) install_reset_info(); // holds see the game's own sequence changes at once (optional)
    }
    return maintain_installed;
}
bool resolve_installed = false;
bool install_resolve() {
    if (!resolve_installed)
        resolve_installed = hook(resolve_hook, rva_resolve, resolve_code, 5, reinterpret_cast<void*>(&hook_resolve), "BLSE: animation rules");
    return resolve_installed;
}

// a save made with a mod's animations and loaded without them may hold sequence numbers past
// the end of a model's sequences (the game's pSeqdesc then returns null). Such entities get
// sequence 0 (an NPC's next activity change picks its own). Entities borrowing a scene's extra
// animation models (+0x5bc/+0x5c0) are left alone: the scene may not be back yet.
constexpr std::size_t extra_models_offset = 0x5bc;
void write_int(void* e, std::size_t o, int v) {
    __try { *reinterpret_cast<int*>(static_cast<unsigned char*>(e) + o) = v; }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}
int fix_sequences_after_load() {
    int fixed = 0;
    for (int index = 1; index < max_entities; ++index) {
        void* e = const_cast<void*>(entity_by_index(index));
        if (!is_animating(e) || read_pointer(e, extra_models_offset) || read_pointer(e, extra_models_offset + 4)) continue;
        const void* hdr = call_model_ptr(e, -1);
        if (!hdr) continue;
        const int count = count_of(hdr), seq = read_int(e, sequence_offset);
        if (!sequence_out_of_range(seq, count)) continue;
        write_int(e, sequence_offset, 0);
        write_float(e, cycle_offset, 0.0f);
        if (log_fn && fixed < 20) {
            char line[200];
            sprintf_s(line, "animation: %.60s %.60s had sequence %d of %d after the load (a mod's animation file is missing?): set to 0",
                      entity_classname(e).c_str(), entity_name(e).c_str(), seq, count);
            log_fn(line);
        }
        ++fixed;
    }
    return fixed;
}

void on_level(const char*, const void* payload, std::size_t size, void*) {
    // Payload: map NUL old level NUL landmark NUL "1" when loaded from a save.
    if (available && size && static_cast<const char*>(payload)[size - 1] == '1' && GetCurrentThreadId() == main_thread) {
        try {
            const int fixed = fix_sequences_after_load();
            if (fixed && log_fn) {
                char line[120];
                sprintf_s(line, "animation: %d entit%s with a sequence past its model's end reset after the load", fixed, fixed == 1 ? "y" : "ies");
                log_fn(line);
            }
        } catch (...) {}
    }
    holds.clear();
    pending.clear();
    waits_to_end.clear();
    // One entity's rules end with the level (its handle means nothing on the next one).
    for (std::size_t k = 0; k < rules.size();) {
        if (!rules[k].who.empty() && rules[k].who[0] == '#') rules.erase(rules.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
}

bool start_now(void* e, int seq, float rate, unsigned flags) {
    const std::uint32_t handle = entity_handle(e);
    const bool npc = is_npc(e);
    if (npc) {
        if (!install_maintain()) return false;
        release(handle); // an earlier play of a mod ends (its 'still' schedule too)
    }
    starting = true;
    const bool ok = call_reset_sequence(e, seq);
    starting = false;
    if (!ok) return false;
    write_float(e, cycle_offset, 0.0f);
    write_float(e, rate_offset, rate);
    write_byte(e, loops_flag, (flags & anim_loop) ? 1 : 0);
    if (npc) {
        try { holds.push_back(Hold{handle, seq, rate, (flags & anim_loop) != 0, (flags & anim_still) != 0, 0}); }
        catch (...) { return false; }
    }
    return true;
}

void pending_tick() {
    if (pending.empty()) return;
    const DWORD now = GetTickCount();
    for (std::size_t k = 0; k < pending.size();) {
        const Pending p = pending[k];
        void* npc = const_cast<void*>(entity_from_handle(p.handle));
        if (!npc || read_int(npc, npc_state_offset) == state_dead) { pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(k)); continue; }
        // Standing: the schedule's third task (TASK_WAIT_INDEFINITE) runs.
        const bool standing = in_wait_schedule(npc) && read_int(npc, npc_task_index) >= 2;
        if (!standing && now - p.since < still_wait_ms) { ++k; continue; }
        pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(k));
        if (start_now(npc, p.sequence, p.rate, p.flags)) {
            if (Hold* h = hold_of(p.handle)) h->still = in_wait_schedule(npc);
        }
    }
}
}

// ---------------------------------------------------------------- pure parts
unsigned parse_animation_options(const char* text, bool& ok) {
    ok = true;
    unsigned bits = 0;
    if (!text) return 0;
    std::string word;
    for (const char* p = text;; ++p) {
        const char c = *p;
        if (c && c != ' ' && c != ',' && c != '\t') { word.push_back(c); continue; }
        if (!word.empty()) {
            if (_stricmp(word.c_str(), "loop") == 0) bits |= anim_loop;
            else if (_stricmp(word.c_str(), "still") == 0) bits |= anim_still;
            else if (_stricmp(word.c_str(), "once") == 0) bits &= ~anim_loop;
            else ok = false;
            word.clear();
        }
        if (!c) break;
    }
    return bits;
}

std::vector<std::string> split_sequences(const char* text) {
    std::vector<std::string> out;
    if (!text) return out;
    std::string word;
    for (const char* p = text;; ++p) {
        const char c = *p;
        if (c && c != ' ' && c != ',' && c != '\t' && c != ';') { word.push_back(c); continue; }
        if (!word.empty()) { out.push_back(word); word.clear(); }
        if (!c) break;
    }
    return out;
}

const AnimationRule* match_animation_rule(const std::vector<AnimationRule>& list, int activity, int translated, std::uint32_t handle,
                                          const char* classname, const char* name, const char* model) {
    for (const auto& r : list) {
        if (r.activity != activity && r.activity != translated) continue;
        const char* who = r.who.c_str();
        if (!std::strcmp(who, "*")) return &r;
        if (who[0] == '#') {
            if (static_cast<std::uint32_t>(std::strtoul(who + 1, nullptr, 10)) == handle) return &r;
            continue;
        }
        if (!_strnicmp(who, "model:", 6)) {
            if (!model || !who[6]) continue;
            std::string m(model), w(who + 6);
            for (auto& c : m) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            for (auto& c : w) c = static_cast<char>(c == '\\' ? '/' : tolower(static_cast<unsigned char>(c)));
            for (auto& c : m) if (c == '\\') c = '/';
            if (m.find(w) != std::string::npos) return &r;
            continue;
        }
        if ((classname && !_stricmp(who, classname)) || (name && *name && !_stricmp(who, name))) return &r;
    }
    return nullptr;
}

bool sequence_out_of_range(int sequence, int count) { return count > 0 && (sequence < 0 || sequence >= count); }

int header_sequence_count(const void* studio_header) {
    if (!studio_header) return -1;
    const auto* h = static_cast<const unsigned char*>(studio_header);
    auto i32 = [h](std::size_t o) { int v; std::memcpy(&v, h + o, 4); return v; };
    const int includes = i32(0x194);
    int n = 0;
    if (includes == 0) n = i32(0x110);
    else {
        if (includes < 0 || includes > 64) return -1;
        const std::size_t last = static_cast<std::size_t>(i32(0x198)) + static_cast<std::size_t>(includes - 1) * 0x74;
        const long long first = i32(last + 8), count = i32(last + 0xc);
        if (first < 0 || count < 0 || first + count > max_sequences) return -1; // not loaded yet (0x7fffffff)
        n = static_cast<int>(first + count);
    }
    return n >= 0 && n <= max_sequences ? n : -1;
}

bool header_sequence(const void* studio_header, int index, std::string& name, std::string& activity_name_out, int& flags) {
    if (!studio_header || index < 0) return false;
    const auto* h = static_cast<const unsigned char*>(studio_header);
    int own = 0, table = 0;
    std::memcpy(&own, h + 0x110, 4);
    std::memcpy(&table, h + 0x114, 4);
    if (index >= own || table <= 0) return false;
    const unsigned char* d = h + table + static_cast<std::size_t>(index) * 0x2fc;
    int name_at = 0, act_at = 0;
    std::memcpy(&name_at, d, 4);
    std::memcpy(&act_at, d + 4, 4);
    std::memcpy(&flags, d + 8, 4);
    name = reinterpret_cast<const char*>(d + name_at);
    activity_name_out = reinterpret_cast<const char*>(d + act_at);
    return true;
}

// ---------------------------------------------------------------- runtime
AnimationResult init_animation(HMODULE vampire, const char* profile, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    log_fn = log;
    available = false;
    if (!profile || std::strcmp(profile, supported_profile)) return {false, "not available for this game build (needs a recognized build profile)"};
    if (!vampire) return {false, "vampire.dll is not loaded"};
    base = reinterpret_cast<unsigned char*>(vampire);
    module = vampire;
    bus = &message_bus;
    // Again after an engine restart (vampire.dll may have been reloaded): hooks go in again on use.
    events_installed = events_failed = maintain_installed = resolve_installed = finished_patched = reset_info_installed = false;
    holds.clear();
    pending.clear();
    waits_to_end.clear();
    main_thread = thread;
    struct Check { std::uint32_t rva; const unsigned char* code; std::size_t size; const char* what; const char* scope; };
    const Check checks[] = {
        {rva_lookup, lookup_code, sizeof(lookup_code), "LookupSequence", "CBaseAnimating::LookupSequence"},
        {rva_name, name_code, sizeof(name_code), "GetSequenceName", "CBaseAnimating::GetSequenceName"},
        {rva_activity, activity_code, sizeof(activity_code), "GetSequenceActivity", "CBaseAnimating::GetSequenceActivity"},
        {rva_flags, flags_code, sizeof(flags_code), "GetSequenceFlags", "CBaseAnimating::GetSequenceFlags"},
        {rva_duration, duration_code, sizeof(duration_code), "SequenceDuration", "CBaseAnimating::SequenceDuration"},
        {rva_reset_sequence, reset_sequence_code, sizeof(reset_sequence_code), "ResetSequence", nullptr},
        {rva_reset_info, reset_info_code, sizeof(reset_info_code), "ResetSequenceInfo", "CBaseAnimating::ResetSequenceInfo "}, // the game's name ends with a space
        {rva_finished, finished_code, sizeof(finished_code), "OnSequenceFinished", "CBaseAnimating::OnSequenceFinished"},
        {rva_maintain, maintain_code, sizeof(maintain_code), "MaintainActivity", nullptr},
        {rva_resolve, resolve_code, sizeof(resolve_code), "ResolveActivityToSequence", nullptr},
        {rva_act_index, act_index_code, sizeof(act_index_code), "ActivityList_IndexForName", nullptr},
        {rva_act_name, act_name_code, sizeof(act_name_code), "ActivityList_NameForIndex", nullptr},
    };
    for (const auto& c : checks) {
        if (!is_module_code(vampire, base + c.rva) || !code_is(base + c.rva, c.code, c.size) ||
            (c.scope && !mentions_string(base + c.rva, 0x60, c.scope, vampire))) {
            static char reason[96];
            sprintf_s(reason, "the game's %s differs from the analyzed build", c.what);
            return {false, reason};
        }
    }
    if (!models_available()) return {false, "model access is unavailable"};
    available = true;
    static bool subscribed = false;
    if (!subscribed) {
        subscribed = true;
        message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_INIT, on_level, nullptr);
    }
    return {true, "sequences, playing, reading, events and rules (hooks installed on first use)"};
}

bool animation_available() { return available; }

void animation_tick() {
    if (!available || GetCurrentThreadId() != main_thread || !level_running()) return;
    if (!events_installed && !events_failed && (wanted(BLSE_MSG_ANIM_STARTED) || wanted(BLSE_MSG_ANIM_ENDED))) install_events();
    if (!resolve_installed && (wanted(BLSE_MSG_ANIM_CHOSEN) || !rules.empty() || !filters.empty())) install_resolve();
    try { pending_tick(); } catch (...) {}
    try { end_waits(); } catch (...) {}
}

void animation_remove_owner(Owner owner) {
    for (std::size_t k = 0; k < rules.size();) {
        if (rules[k].owner == owner) rules.erase(rules.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
    for (std::size_t k = 0; k < filters.size();) {
        if (filters[k].owner == owner) filters.erase(filters.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
}

bool list_sequences(std::uint32_t ref, std::vector<SequenceInfo>& out) {
    out.clear();
    if (!ready()) return false;
    const void* e = animating_of(ref);
    if (!e || !call_model_ptr(e, -1)) return false;
    const int n = sequence_count(e);
    char text[128];
    for (int i = 0; i < n; ++i) {
        SequenceInfo s;
        s.index = i;
        sequence_name(e, i, text);
        s.name = text;
        s.activity = call_int(rva_activity, e, i, -1);
        call_act_name(s.activity, text);
        s.activity_name = text;
        s.flags = call_int(rva_flags, e, i, 0);
        s.duration = call_duration(e, i);
        out.push_back(std::move(s));
    }
    return true;
}

int lookup_sequence(std::uint32_t ref, const char* sequence) {
    if (!ready() || !sequence || !*sequence || std::strlen(sequence) > 127) return -1;
    const void* e = animating_of(ref);
    if (!e || !call_model_ptr(e, -1)) return -1;
    const int n = sequence_count(e);
    char* end = nullptr;
    const long number = std::strtol(sequence, &end, 10);
    if (end && *end == 0) return number >= 0 && number < n ? static_cast<int>(number) : -1;
    const int s = call_lookup(e, sequence);
    return s >= 0 && s < n ? s : -1;
}

bool play_animation(std::uint32_t ref, const char* sequence, float rate, unsigned flags) {
    if (!ready() || !std::isfinite(rate) || rate < 0 || rate > max_anim_rate) return false;
    void* e = const_cast<void*>(animating_of(ref));
    if (!e) return false;
    const int seq = lookup_sequence(ref, sequence);
    if (seq < 0) return false;
    const std::uint32_t handle = entity_handle(e);
    if (is_npc(e)) {
        const int s = read_int(e, npc_state_offset);
        if (s == state_dead || s == state_script || s == state_dialog) return false; // the game's scene or talk goes first
        for (std::size_t k = 0; k < pending.size();) {
            if (pending[k].handle == handle) pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(k));
            else ++k;
        }
        if (flags & anim_still) {
            if (!install_maintain()) return false;
            release(handle);
            // the waiting schedule at once (also when it runs already: an end BLSE asked for
            // earlier is dropped) and the sequence in the same call. Asking for the schedule as
            // ChangeSchedule does let a walking NPC walk on (0.2-1.5 s) and run the schedule's
            // ACT_IDLE before the pose.
            if (force_schedule_now(handle, "SCHED_WAIT_FOR_SCRIPT")) {
                if (!start_now(e, seq, rate, flags)) {
                    fire_input(handle, "ChangeSchedule", "-", no_entity); // the NPC does not wait for nothing
                    return false;
                }
                if (Hold* h = hold_of(handle)) h->settle_until = (GetTickCount() + still_settle_ms) | 1;
                return true;
            }
        }
        if ((flags & anim_still) && !in_wait_schedule(e)) {
            if (start_schedule(handle, "SCHED_WAIT_FOR_SCRIPT")) {
                try { pending.push_back(Pending{handle, seq, rate, flags, GetTickCount()}); return true; }
                catch (...) { return false; }
            }
            if (log_fn) {
                int state = -1, id = -1;
                const char* why = schedule_problem(handle, "SCHED_WAIT_FOR_SCRIPT", state, id);
                char line[256];
                sprintf_s(line, "animation: this NPC cannot be stopped first ('still': %s; AI state %d, schedule number %d);"
                          " the animation plays at once", why ? why : "the game refused its ChangeSchedule input", state, id);
                log_fn(line);
            }
        }
    }
    return start_now(e, seq, rate, flags);
}

bool stop_animation(std::uint32_t ref) {
    if (!ready()) return false;
    const void* e = animating_of(ref);
    if (!e) return false;
    const std::uint32_t handle = entity_handle(e);
    bool found = false;
    for (std::size_t k = 0; k < pending.size();) {
        if (pending[k].handle == handle) { pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(k)); found = true; }
        else ++k;
    }
    if (hold_of(handle)) { release(handle); found = true; }
    else if (found && is_npc(e) && in_wait_schedule(e)) fire_input(handle, "ChangeSchedule", "-", no_entity);
    end_waits();
    return found;
}

bool animation_state(std::uint32_t ref, AnimationState& out) {
    out = AnimationState();
    if (!ready()) return false;
    const void* e = animating_of(ref);
    if (!e || !call_model_ptr(e, -1)) return false;
    char text[128];
    out.sequence = read_int(e, sequence_offset);
    sequence_name(e, out.sequence, text);
    out.name = text;
    out.activity = call_int(rva_activity, e, out.sequence, -1);
    call_act_name(out.activity, text);
    out.activity_name = text;
    if (is_combat_character(e)) {
        out.npc_activity = read_int(e, activity_offset);
        out.ideal_activity = read_int(e, ideal_activity_offset);
    }
    out.cycle = read_float(e, cycle_offset);
    out.rate = read_float(e, rate_offset);
    out.loops = read_byte(e, loops_flag) != 0;
    out.finished = read_byte(e, finished_flag) != 0;
    const std::uint32_t handle = entity_handle(e);
    out.held = hold_of(handle) != nullptr;
    for (const auto& p : pending) out.held = out.held || p.handle == handle;
    return true;
}

int activity_id(const char* name) {
    if (!available || !name || !*name || std::strlen(name) > 127) return -1;
    char* end = nullptr;
    const long number = std::strtol(name, &end, 10);
    if (end && *end == 0) return number >= 0 && number < max_activity ? static_cast<int>(number) : -1;
    char upper[128];
    std::size_t i = 0;
    for (; name[i] && i < sizeof(upper) - 1; ++i) upper[i] = static_cast<char>(toupper(static_cast<unsigned char>(name[i])));
    upper[i] = 0;
    return call_act_index(upper);
}

std::string activity_name(int activity) {
    if (!available || activity < 0 || activity >= max_activity) return std::string();
    char text[128];
    call_act_name(activity, text);
    return text;
}

bool set_animation_rule(Owner owner, const char* who, const char* activity, const char* sequences) {
    if (!available || GetCurrentThreadId() != main_thread || !who || !*who || std::strlen(who) > 200 || !activity) return false;
    const int act = activity_id(activity);
    if (act < 0) return false;
    try {
        std::vector<std::string> list = split_sequences(sequences);
        for (std::size_t k = 0; k < rules.size(); ++k) {
            if (rules[k].activity == act && !_stricmp(rules[k].who.c_str(), who)) {
                rules.erase(rules.begin() + static_cast<std::ptrdiff_t>(k));
                break;
            }
        }
        if (list.empty()) return true;
        if (!install_resolve()) return false;
        AnimationRule r;
        r.owner = owner;
        r.who = who;
        r.activity = act;
        r.sequences.swap(list);
        rules.push_back(std::move(r));
        return true;
    } catch (...) { return false; }
}

std::vector<AnimationRule> animation_rules() { return rules; }

bool add_animation_filter(Owner owner, AnimationFilter filter, void* user) {
    if (!available || GetCurrentThreadId() != main_thread || !filter) return false;
    if (!install_resolve()) return false;
    try { filters.push_back(Filter{owner, filter, user}); return true; }
    catch (...) { return false; }
}
}
