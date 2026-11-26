#include "animation.h"
#include "anim_events.h"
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
// the player's active weapon (EHANDLE) and its two view models (EHANDLE[2]: the weapon's, the
// clan hands'), as SendWeaponAnim 0x253390 and GetViewModel 0x15d680 read them.
constexpr std::size_t active_weapon_offset = 0x1c64, view_models_offset = 0x2308;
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

bool ready() { return available && GetCurrentThreadId() == main_thread && world_level_running(); }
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
// fn: add_animation_filter's (kind pick_activity only); fnx: add_animation_filter_ex's (kinds: bits).
struct Filter { Owner owner; AnimationFilter fn; AnimationFilterEx fnx; void* user; unsigned kinds; };
std::vector<Filter> filters;
// Rules and filters made before init_animation ran for this engine start: scripts and plugins run
// when the loader reports vampire.dll, before the DLL's own setup and before init_animation (also
// again after an engine restart). Kept here, in order, and applied by init_animation (dropped with
// a log line if animation is unavailable on this build).
struct EarlyRule { Owner owner; std::string who, activity, sequences; };
std::vector<EarlyRule> early_rules;
std::vector<Filter> early_filters;
bool init_pending = true; // init_animation has not run yet for this engine start
bool activities_known();  // the game's activity names are registered (below)
void apply_kept_rules();

// `keep`: a sequence playing now that stays when the rule lists it (the player's setter asks again
// many times while the same activity plays: a new random pick each time would make it flicker).
int choose(void* self, const AnimationRule& r, int keep = -1) {
    if (r.sequences.empty()) return -1;
    if (keep >= 0 && r.sequences.size() > 1)
        for (const auto& s : r.sequences)
            if (call_lookup(self, s.c_str()) == keep) return keep;
    const std::string& pick = r.sequences[r.sequences.size() == 1 ? 0 : static_cast<std::size_t>(std::rand()) % r.sequences.size()];
    return call_lookup(self, pick.c_str());
}
void model_name(const void* e, char (&out)[128]) {
    out[0] = 0;
    const void* hdr = call_model_ptr(e, -1);
    if (hdr) copy_text(static_cast<const char*>(hdr) + 0xc, out);
}

bool is_player(const void* e) { return e && rtti_derives_from(e, ".?AVCBasePlayer@@"); }
bool filters_for(int kind) {
    for (const auto& f : filters)
        if (f.kinds & (1u << kind)) return true;
    return false;
}
// owners that asked for first-person picks (report_viewmodel_picks).
std::vector<Owner> viewmodel_requests;
bool viewmodel_rules() {
    for (const auto& r : rules)
        if (viewmodel_who_channel(r.who) >= 0) return true;
    return false;
}
// Someone uses the first-person kind: a first-person rule, a filter with its bit or a request.
// Its hook is installed, and its picks are reported as blse.anim_chosen, only then: a mod that only
// listens to blse.anim_chosen (made before 0.7) never gets first-person events by itself.
bool viewmodel_wanted() { return !viewmodel_requests.empty() || viewmodel_rules() || filters_for(pick_viewmodel); }
// the first-person channel of a pick and the weapon's rule position (for pairing the hands).
struct ViewPick {
    int channel;              // 0 the weapon, 1 the hands
    int pair_count, pair_index; // the weapon's rule pick (hands: pair with it), or 0 / -1
    int used_count, used_index; // out: this pick's rule list length and position, or 0 / -1
    const char* weapon_class;   // hands: the weapon they hold (its classname and model), or null
    const char* weapon_model;
};

// The rules, the filters of this kind and blse.anim_chosen for a sequence the game picked
// (`game_choice`, -1 none) for `activity` (`translated`: after the game's translation). Returns the
// sequence to use. Runs inside the game's code: faults and exceptions keep the game's choice.
// `vm`: a first-person pick (pick_viewmodel), whose rules are only the first-person forms.
int pick_sequence(void* self, int kind, int activity, int translated, int game_choice, ViewPick* vm = nullptr) {
    const bool first_person = kind == pick_viewmodel;
    if (first_person && !vm) return game_choice;
    const bool tell = wanted(BLSE_MSG_ANIM_CHOSEN) && (!first_person || viewmodel_wanted());
    if (rules.empty() && filters.empty() && !tell) return game_choice;
    int chosen = game_choice;
    try {
        const std::uint32_t handle = entity_handle(self);
        int count = -2; // the entity's sequences, counted on first use
        auto limit = [&]() {
            if (count == -2) count = sequence_count(self);
            return count;
        };
        bool any = false;
        for (const auto& r : rules) any = any || r.activity == activity || r.activity == translated;
        if (any) {
            char cls[128], name[128], model[128];
            read_entity_string(self, classname_offset, cls);
            read_entity_string(self, name_offset, name);
            model_name(self, model);
            if (first_person) {
                if (const AnimationRule* r = match_viewmodel_rule(rules, vm->channel, activity, translated, cls, model, vm->weapon_class,
                                                                       vm->weapon_model)) {
                    const int n = static_cast<int>(r->sequences.size());
                    int index = viewmodel_paired_index(vm->pair_count, vm->pair_index, n);
                    if (index < 0) index = n == 1 ? 0 : std::rand() % n;
                    const int s = call_lookup(self, r->sequences[static_cast<std::size_t>(index)].c_str());
                    if (s >= 0 && viewmodel_accept_choice(s, -1, limit()) == s) {
                        chosen = s;
                        vm->used_count = n;
                        vm->used_index = index;
                    }
                }
            } else if (const AnimationRule* r = match_animation_rule(rules, activity, translated, handle, cls, name, model, is_player(self))) {
                const int s = choose(self, *r, kind == pick_player ? read_int(self, sequence_offset) : -1);
                if (s >= 0) chosen = s;
            }
        }
        if (filters_for(kind)) {
            const std::vector<Filter> copy = filters; // a filter may add or remove filters
            for (const auto& f : copy) {
                if (!(f.kinds & (1u << kind))) continue;
                const int s = f.fnx ? f.fnx(f.user, handle, activity, translated, chosen, kind) : f.fn(f.user, handle, activity, translated, chosen);
                chosen = first_person ? viewmodel_accept_choice(s, chosen, limit()) : accept_filter_choice(s, chosen, limit());
            }
        }
        if (first_person && chosen < 0) return game_choice; // nothing is sent: nothing to report
        // The player's setter asks for the same choice many times in a row (in-game test: 38 equal
        // lines in 10 ms when starting to walk): reported only when it changes.
        static int last_player[4] = {-1, -1, -1, -1};
        bool repeat = false;
        if (tell && kind == pick_player) {
            const int now[4] = {activity, translated, chosen, chosen != game_choice ? 1 : 0};
            repeat = std::memcmp(now, last_player, sizeof(now)) == 0;
            std::memcpy(last_player, now, sizeof(now));
        }
        if (tell && !repeat) {
            std::string payload;
            char text[128];
            add_entity(payload, self);
            call_act_name(activity, text);
            add(payload, text);
            call_act_name(translated, text);
            add(payload, text);
            sequence_name(self, chosen, text);
            add(payload, text);
            add(payload, chosen != game_choice ? "1" : "0", true);
            publish(BLSE_MSG_ANIM_CHOSEN, payload);
        }
    } catch (...) { return game_choice; }
    return chosen;
}

void __fastcall hook_resolve(void* self, void* edx, int activity, int* sequence, int* translated, int weapon) {
    reinterpret_cast<ResolveFn>(resolve_hook.original())(self, edx, activity, sequence, translated, weapon);
    const bool tell = wanted(BLSE_MSG_ANIM_CHOSEN);
    if (rules.empty() && filters.empty() && !tell) return;
    const int game_choice = read_int(sequence, 0);
    const int chosen = pick_sequence(self, pick_activity, activity, read_int(translated, 0), game_choice);
    if (chosen != game_choice) {
        __try { *sequence = chosen; }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

// --- the other choice points ---
// Called game functions (via their jump thunks, as the patched calls did): thiscall, ret 8 / ret 0.
typedef int(__fastcall* SelectFn)(void*, void*, int, int);       // SelectWeightedSequence / SelectHeaviestSequence(activity, current)
typedef int(__fastcall* LinkFn)(void*);                         // the knockback flight's next sequence (none: -1)
typedef bool(__fastcall* MeleeFn)(void*, void*, void*, void*, int, int*);
void* gesture_select = nullptr;  // SelectWeightedSequence, from AddGesture
void* player_weighted = nullptr; // SelectWeightedSequence, from the player's animation setter
void* player_heaviest = nullptr; // SelectHeaviestSequence, from the player's animation setter
void* player_layer = nullptr;    // SelectWeightedSequence, from the player's weapon layer
constexpr int link_sites = 5;
void* link_original[link_sites] = {};
InlineHook melee_hook;

int __fastcall hook_gesture_select(void* self, void* edx, int activity, int current) {
    const int game = reinterpret_cast<SelectFn>(gesture_select)(self, edx, activity, current);
    if (rules.empty() && filters.empty() && !wanted(BLSE_MSG_ANIM_CHOSEN)) return game;
    return pick_sequence(self, pick_gesture, activity, activity, game);
}
// The player: the activity the game asked for is the ideal one it just stored (+0xff0); the
// argument is the one it translated it to (by weapon, crouching, ...).
int __fastcall hook_player_weighted(void* self, void* edx, int activity, int current) {
    const int game = reinterpret_cast<SelectFn>(player_weighted)(self, edx, activity, current);
    if (rules.empty() && filters.empty() && !wanted(BLSE_MSG_ANIM_CHOSEN)) return game;
    return pick_sequence(self, pick_player, read_int(self, ideal_activity_offset), activity, game);
}
int __fastcall hook_player_heaviest(void* self, void* edx, int activity, int current) {
    const int game = reinterpret_cast<SelectFn>(player_heaviest)(self, edx, activity, current);
    if (rules.empty() && filters.empty() && !wanted(BLSE_MSG_ANIM_CHOSEN)) return game;
    return pick_sequence(self, pick_player, read_int(self, ideal_activity_offset), activity, game);
}
int __fastcall hook_player_layer(void* self, void* edx, int activity, int current) {
    const int game = reinterpret_cast<SelectFn>(player_layer)(self, edx, activity, current);
    if (rules.empty() && filters.empty() && !wanted(BLSE_MSG_ANIM_CHOSEN)) return game;
    return pick_sequence(self, pick_player, activity, activity, game);
}
// SendWeaponAnim (0x253390) picks the weapon's sequence (on the weapon, whose model is its v_
// model), then the hands' with SelectSameSequence, which reuses the weapon pick's random roll. The
// game's selectors run first, so its roll and random numbers stay as they were. Within one call the
// weapon's pick always comes first and the call for the active weapon follows only after both
// (main thread): the weapon's detour leaves its activity and rule position here for the hands'.
void* vm_weapon_select = nullptr; // SelectWeightedSequence's thunk
void* vm_hands_select = nullptr;  // SelectSameSequence's thunk
struct ViewContext { bool valid, unseen; int activity, count, index; char weapon_class[128], weapon_model[128]; };
ViewContext vm_context = {false, false, -1, 0, -1, "", ""};
// after both picks SendWeaponAnim checks that the weapon is its owner's active weapon
// (0x2536e7-0x25371a). If another weapon is active, the pair is never sent: the game calls the
// active weapon's SendWeaponAnim with the same activity (0x253790), which picks again. The owner is
// found as the game does (0x253397): the EHANDLE at +0x88c (0x2521f0), its entity's +0x9c, that
// one's +0xa8. No owner, no active weapon, or this one active: the pair is sent (true).
bool vm_pick_is_sent(const void* weapon) {
    const void* holder = entity_from_handle(static_cast<std::uint32_t>(read_int(weapon, 0x88c)));
    const void* link = holder ? read_pointer(holder, 0x9c) : nullptr;
    const void* owner = link ? read_pointer(link, 0xa8) : nullptr;
    if (!owner) return true;
    const void* active = entity_from_handle(static_cast<std::uint32_t>(read_int(owner, active_weapon_offset)));
    return !active || active == weapon;
}
int __fastcall hook_vm_weapon(void* self, void* edx, int activity, int current) {
    const int game = reinterpret_cast<SelectFn>(vm_weapon_select)(self, edx, activity, current);
    vm_context = ViewContext{true, false, activity, 0, -1, "", ""};
    if (rules.empty() && filters.empty() && !wanted(BLSE_MSG_ANIM_CHOSEN)) return game;
    if (!vm_pick_is_sent(self)) { // never shown: no rules, filters or events (the active weapon's call follows)
        vm_context.unseen = true;
        return game;
    }
    // for 'hands:<text>' rules that name the weapon the hands hold
    read_entity_string(self, classname_offset, vm_context.weapon_class);
    model_name(self, vm_context.weapon_model);
    ViewPick p = {0, 0, -1, 0, -1, nullptr, nullptr};
    const int chosen = pick_sequence(self, pick_viewmodel, activity, activity, game, &p);
    vm_context.count = p.used_count;
    vm_context.index = p.used_index;
    return chosen;
}
// The hands: `activity` is the hands activity (the weapon's +0x5a4 for the weapon's activity), which
// the rules see as translated; the weapon's activity is the one asked for.
int __fastcall hook_vm_hands(void* self, void* edx, int activity, int current) {
    const int game = reinterpret_cast<SelectFn>(vm_hands_select)(self, edx, activity, current);
    const ViewContext c = vm_context;
    vm_context = ViewContext{false, false, -1, 0, -1, "", ""};
    if (c.unseen || (rules.empty() && filters.empty() && !wanted(BLSE_MSG_ANIM_CHOSEN))) return game;
    ViewPick p = {1, c.valid ? c.count : 0, c.valid ? c.index : -1, 0, -1, c.valid ? c.weapon_class : nullptr, c.valid ? c.weapon_model : nullptr};
    return pick_sequence(self, pick_viewmodel, c.valid ? c.activity : activity, activity, game, &p);
}
// The activity each knockback call site plays the linked sequence as (it is pushed right after).
constexpr int link_activity[link_sites] = {143, 144, 145, 146, 147}; // FLYING_IDLE, _LAND, _WALL_HIT, _WALL_FALL, _WALL_LAND
template <int I> int __fastcall hook_link(void* self) {
    const int game = reinterpret_cast<LinkFn>(link_original[I])(self);
    if (rules.empty() && filters.empty() && !wanted(BLSE_MSG_ANIM_CHOSEN)) return game;
    return pick_sequence(self, pick_knockback, link_activity[I], link_activity[I], game);
}
// Only an attack the game found it can make is replaced: otherwise the NPC sets the activity itself
// and the activity rules apply there.
bool __fastcall hook_melee(void* self, void* edx, void* weapon, void* target, int activity, int* sequence) {
    const bool found = reinterpret_cast<MeleeFn>(melee_hook.original())(self, edx, weapon, target, activity, sequence);
    // NPCs attack only with an attack that can hit (false: they change activity instead). The
    // player's melee weapon swings whatever `*sequence` holds, hit or not (in-game test: swings at
    // the air were never offered to rules), so the player's choice is offered either way.
    if ((!found && !is_player(self)) || (rules.empty() && filters.empty() && !wanted(BLSE_MSG_ANIM_CHOSEN))) return found;
    const int game = read_int(sequence, 0);
    if (game < 0) return found;
    const int chosen = pick_sequence(self, pick_melee, activity, activity, game);
    if (chosen != game) {
        __try { *sequence = chosen; }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return found;
}

// Forward the exact virtual calls the weapon made, including other mods' thunk/vtable hooks.
// 0x3ea8d3 is an availability probe, not playback: deliberately not intercepted.
bool __fastcall hook_weapon_melee(void* self, void* edx, void* weapon, void* target, int activity, int* sequence) {
    const auto fn = reinterpret_cast<MeleeFn>(const_cast<void*>(read_pointer(read_pointer(self, 0), 0x52c)));
    const bool found = fn(self, edx, weapon, target, activity, sequence);
    const int game = read_int(sequence, 0);
    if (player_melee_choice(is_player(self), game)) {
        const int chosen = pick_sequence(self, pick_melee, activity, activity, game);
        __try { *sequence = chosen; }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return found; // never turn a failed test into success
}
typedef int(__fastcall* ForceFn)(void*, void*, int, int, int);
int __fastcall hook_player_combo(void* self, void* edx, int activity, int translated, int sequence) {
    const auto fn = reinterpret_cast<ForceFn>(const_cast<void*>(read_pointer(read_pointer(self, 0), 0x4dc)));
    if (player_melee_choice(is_player(self), sequence))
        sequence = pick_sequence(self, pick_melee, activity, translated, sequence);
    return fn(self, edx, activity, translated, sequence);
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

// The site's state in vampire.dll (read with faults contained).
SiteState site_state(const CallSite& s, const void* detour) {
    if (!base || !s.bytes || s.size > 128 || !is_module_code(module, base + s.window) || !is_module_code(module, base + s.window + s.size - 1))
        return SiteState::differs;
    unsigned char copy[128];
    __try { std::memcpy(copy, base + s.window, s.size); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return SiteState::differs; }
    return compare_call_site(copy, reinterpret_cast<std::uintptr_t>(base + s.window), s, reinterpret_cast<std::uintptr_t>(detour));
}

// --- installing the other choice points (all with the first rule, filter or listener) ---
constexpr std::uint32_t rva_select_weighted = 0x8dc40, rva_select_heaviest = 0x8dd30, rva_melee = 0x347180, rva_link_next = 0x345480,
                        rva_link_wall = 0x3454c0, rva_thunk_weighted = 0x125c1, rva_thunk_heaviest = 0x4ec1, rva_thunk_next = 0x6fbe,
                        rva_thunk_wall = 0x10d8e;
// mov eax,4000h; call __chkstk; test ecx,ecx; jz (both selectors; their scope names are checked too)
const unsigned char select_weighted_code[14] = {0xB8, 0x00, 0x40, 0x00, 0x00, 0xE8, 0xA6, 0x36, 0x3A, 0x00, 0x85, 0xC9, 0x74, 0x11};
const unsigned char select_heaviest_code[14] = {0xB8, 0x00, 0x40, 0x00, 0x00, 0xE8, 0xB6, 0x35, 0x3A, 0x00, 0x85, 0xC9, 0x74, 0x11};
// mov eax,617Ch | call __chkstk; push ebx; mov ebx,ecx; push ebp; push esi; test ebx,ebx; push edi; jz (5 bytes taken)
const unsigned char melee_code[20] = {0xB8, 0x7C, 0x61, 0x00, 0x00, 0xE8, 0x66, 0xA1, 0x0E, 0x00, 0x53, 0x8B, 0xD9, 0x55, 0x56, 0x85, 0xDB, 0x57, 0x74, 0x11};
// push esi; mov esi,ecx; mov eax,[esi+6F0h]; push eax; call pSeqdesc; test eax,eax; jz; mov ecx,[eax+2E8h / 2ECh];
// test ecx,ecx; jl; add ecx,eax; push ecx (then LookupSequence(name))
const unsigned char link_next_code[32] = {0x56, 0x8B, 0xF1, 0x8B, 0x86, 0xF0, 0x06, 0x00, 0x00, 0x50, 0xE8, 0x67, 0x60, 0xCC, 0xFF, 0x85,
                                          0xC0, 0x74, 0x16, 0x8B, 0x88, 0xE8, 0x02, 0x00, 0x00, 0x85, 0xC9, 0x7C, 0x0C, 0x03, 0xC8, 0x51};
const unsigned char link_wall_code[32] = {0x56, 0x8B, 0xF1, 0x8B, 0x86, 0xF0, 0x06, 0x00, 0x00, 0x50, 0xE8, 0x27, 0x60, 0xCC, 0xFF, 0x85,
                                          0xC0, 0x74, 0x16, 0x8B, 0x88, 0xEC, 0x02, 0x00, 0x00, 0x85, 0xC9, 0x7C, 0x0C, 0x03, 0xC8, 0x51};
// AddGesture 0x991b0: mov ecx,esi; jz; (IsPlayingGesture: RestartGesture) ... ret 8 | push -1; push edi; call SelectWeightedSequence
const unsigned char gesture_site[26] = {0x8B, 0xCE, 0x74, 0x0E, 0x8B, 0x16, 0x57, 0xFF, 0x92, 0x3C, 0x04, 0x00, 0x00, 0x5F, 0x5E, 0xC2, 0x08,
                                        0x00, 0x6A, 0xFF, 0x57, 0xE8, 0xE4, 0x93, 0xF7, 0xFF};
// The player's animation setter 0x1644f0: push -1; mov ecx,esi; test eax,40000000h; push edi; jnz +9;
// call SelectWeightedSequence | call SelectHeaviestSequence; push 40000000h; mov ecx,esi; mov ebp,eax; call
const unsigned char player_weighted_site[17] = {0x6A, 0xFF, 0x8B, 0xCE, 0xA9, 0x00, 0x00, 0x00, 0x40, 0x57, 0x75, 0x09, 0xE8, 0xE7, 0xDF, 0xEA, 0xFF};
const unsigned char player_heaviest_site[19] = {0xE8, 0xDE, 0x08, 0xEA, 0xFF, 0x68, 0x00, 0x00, 0x00, 0x40, 0x8B, 0xCE, 0x8B, 0xE8, 0xE8, 0x8D, 0xFF, 0xEA, 0xFF};
// The player's weapon layer 0x15fbb0: push -1; push ebp; mov ecx,esi; call SelectWeightedSequence
const unsigned char player_layer_site[10] = {0x6A, 0xFF, 0x55, 0x8B, 0xCE, 0xE8, 0xDE, 0x29, 0xEB, 0xFF};
// The knockback flight (CAI_BaseNPCTroika's task code): mov ecx,esi; call <linked sequence>; ...;
// push <activity>; push <activity>; call [edx+4DCh] (ForcePreTranslatedSequenceAndActivity).
const unsigned char link_idle_site[32] = {0x8B, 0xCE, 0xE8, 0x47, 0x01, 0xD6, 0xFF, 0x85, 0xC0, 0x8B, 0xCE, 0x7C, 0x20, 0x8B, 0x16, 0x50,
                                          0x68, 0x8F, 0x00, 0x00, 0x00, 0x68, 0x8F, 0x00, 0x00, 0x00, 0xFF, 0x92, 0xDC, 0x04, 0x00, 0x00};
const unsigned char link_land_site[64] = {0x8B, 0xCE, 0xE8, 0x85, 0xA9, 0xD5, 0xFF, 0x8B, 0x8E, 0x44, 0x5D, 0x00, 0x00, 0x8B, 0xF8, 0x8B,
                                          0x11, 0xFF, 0x52, 0x20, 0x6A, 0x00, 0x8B, 0xCE, 0xE8, 0xC5, 0x57, 0xD6, 0xFF, 0x6A, 0x00, 0x8B,
                                          0xCE, 0xC6, 0x86, 0x98, 0x64, 0x00, 0x00, 0x00, 0xE8, 0x09, 0xE6, 0xD5, 0xFF, 0x85, 0xFF, 0x8B,
                                          0xCE, 0x7C, 0x20, 0x8B, 0x06, 0x57, 0x68, 0x90, 0x00, 0x00, 0x00, 0x68, 0x90, 0x00, 0x00, 0x00};
const unsigned char link_wall_hit_site[26] = {0x8B, 0xCE, 0xE8, 0x4C, 0x48, 0xD6, 0xFF, 0x85, 0xC0, 0x8B, 0xCE, 0x7C, 0x15,
                                              0x8B, 0x16, 0x50, 0x68, 0x91, 0x00, 0x00, 0x00, 0x68, 0x91, 0x00, 0x00, 0x00};
const unsigned char link_wall_fall_site[26] = {0x8B, 0xCE, 0xE8, 0x77, 0x4E, 0xD6, 0xFF, 0x85, 0xC0, 0x8B, 0xCE, 0x7C, 0x15,
                                               0x8B, 0x16, 0x50, 0x68, 0x92, 0x00, 0x00, 0x00, 0x68, 0x92, 0x00, 0x00, 0x00};
const unsigned char link_wall_land_site[55] = {0x8B, 0xCE, 0xE8, 0xE9, 0x4D, 0xD6, 0xFF, 0x8B, 0x8E, 0x44, 0x5D, 0x00, 0x00, 0x8B, 0xF8,
                                               0x8B, 0x11, 0xFF, 0x52, 0x20, 0x6A, 0x00, 0x8B, 0xCE, 0xE8, 0x59, 0x5E, 0xD6, 0xFF, 0x85,
                                               0xFF, 0xC6, 0x86, 0x98, 0x64, 0x00, 0x00, 0x00, 0x8B, 0xCE, 0x7C, 0x18, 0x8B, 0x06, 0x57,
                                               0x68, 0x93, 0x00, 0x00, 0x00, 0x68, 0x93, 0x00, 0x00, 0x00};
const unsigned char weapon_melee_site[] = {
    0x8b,0x16,0x50,0x57,0x51,0x53,0x8b,0xce,0xff,0x92,0x2c,0x05,0,0,
    0x84,0xc0,0x8b,0x44,0x24,0x20,0x74,0x04,0x85,0xc0,0x7d,0x51,
    0x8a,0x8c,0x24,0x40,0x40,0,0,0x84,0xc9,0x75,0x46};
const unsigned char player_combo_site[] = {0x8b,0x16,0x57,0x50,0x6a,0x4b,0x8b,0xce,0xff,0x92,0xdc,0x04,0,0};
const unsigned char player_melee_code[] = {0xb8,0x0c,0x60,0,0,0xe8,0x56,0x03,0x2d,0,0x8b,0x84,0x24,0x1c,0x60,0,0,0x53,0x55,0x56,0x57,0x6a,0xff,0x8b,0xf9,0xc7,0,0xff,0xff,0xff,0xff};
const unsigned char force_code[] = {0x56,0x8b,0xf1,0x85,0xf6,0x74,0x11,0x8b,0x8e,0x6c,0x02,0,0,0x85,0xc9,0x75,0x0c};
const CallSite weapon_melee_call = {"player melee choice", 0x3ea19b, weapon_melee_site, sizeof(weapon_melee_site), 8, 6};
const CallSite player_combo_call = {"player melee combo", 0x2542fa, player_combo_site, sizeof(player_combo_site), 8, 6};
const CallSite gesture_call = {"gestures (AddGesture's SelectWeightedSequence)", 0x991c3, gesture_site, sizeof(gesture_site), 0x15, 5};
const CallSite player_weighted_call = {"the player (SelectWeightedSequence)", 0x1645c9, player_weighted_site, sizeof(player_weighted_site), 0x0c, 5};
const CallSite player_heaviest_call = {"the player (SelectHeaviestSequence)", 0x1645de, player_heaviest_site, sizeof(player_heaviest_site), 0, 5};
const CallSite player_layer_call = {"the player's weapon layer", 0x15fbd9, player_layer_site, sizeof(player_layer_site), 5, 5};
const CallSite link_calls[link_sites] = {
    {"knockback flight idle", 0x2a6e70, link_idle_site, sizeof(link_idle_site), 2, 5},
    {"knockback landing", 0x2ac632, link_land_site, sizeof(link_land_site), 2, 5},
    {"knockback wall hit", 0x2ac53b, link_wall_hit_site, sizeof(link_wall_hit_site), 2, 5},
    {"knockback wall fall", 0x2abf10, link_wall_fall_site, sizeof(link_wall_fall_site), 2, 5},
    {"knockback wall landing", 0x2abf9e, link_wall_land_site, sizeof(link_wall_land_site), 2, 5},
};
// SendWeaponAnim 0x253390. The weapon: pop edi; pop esi; pop ebp; pop ebx; pop ecx; ret 4 (the
// branch before) | push -1; push ebp; mov ecx,esi; call SelectWeightedSequence; mov ebx,eax; test
// ebx,ebx; jge (the send).
const unsigned char vm_weapon_site[28] = {0x5F, 0x5E, 0x5D, 0x5B, 0x59, 0xC2, 0x04, 0x00, 0x6A, 0xFF, 0x55, 0x8B, 0xCE, 0xE8,
                                          0x2B, 0xF1, 0xDB, 0xFF, 0x8B, 0xD8, 0x85, 0xDB, 0x0F, 0x8D, 0xE4, 0x01, 0x00, 0x00};
// The hands: push ebp; mov ecx,esi; call <hands activity> (weapon +0x5a4); mov ebp,eax; test edi,edi;
// mov [esp+10h],ebp; jz; push 1; mov ecx,edi; call GetViewModel(1); test eax,eax; jz; push -1; push ebp;
// mov ecx,eax; call SelectSameSequence; mov ebp,eax; jmp
const unsigned char vm_hands_site[45] = {0x55, 0x8B, 0xCE, 0xE8, 0x4C, 0xF1, 0xDB, 0xFF, 0x8B, 0xE8, 0x85, 0xFF, 0x89, 0x6C, 0x24,
                                         0x10, 0x74, 0x21, 0x6A, 0x01, 0x8B, 0xCF, 0xE8, 0x6A, 0x06, 0xDC, 0xFF, 0x85, 0xC0, 0x74,
                                         0x0E, 0x6A, 0xFF, 0x55, 0x8B, 0xC8, 0xE8, 0x9E, 0x33, 0xDB, 0xFF, 0x8B, 0xE8, 0xEB, 0x08};
const CallSite vm_weapon_call = {"first person: the weapon's view model (SendWeaponAnim)", 0x253484, vm_weapon_site, sizeof(vm_weapon_site), 0x0d, 5};
const CallSite vm_hands_call = {"first person: the hands' view model (SendWeaponAnim)", 0x253684, vm_hands_site, sizeof(vm_hands_site), 0x24, 5};
constexpr std::uint32_t rva_select_same = 0x8de20, rva_thunk_same = 0x6a4b;
// mov eax,4000h; call __chkstk; test ecx,ecx; jz (as the other selectors)
const unsigned char select_same_code[14] = {0xB8, 0x00, 0x40, 0x00, 0x00, 0xE8, 0xC6, 0x34, 0x3A, 0x00, 0x85, 0xC9, 0x74, 0x11};
void* const link_detours[link_sites] = {reinterpret_cast<void*>(&hook_link<0>), reinterpret_cast<void*>(&hook_link<1>),
                                        reinterpret_cast<void*>(&hook_link<2>), reinterpret_cast<void*>(&hook_link<3>),
                                        reinterpret_cast<void*>(&hook_link<4>)};

void log_pick_unavailable(int kind, const char* why) {
    if (!log_fn) return;
    char line[256];
    sprintf_s(line, "animation: %s picks are not changed (%s); rules still apply where the game resolves activities",
              animation_pick_name(kind), why);
    log_fn(line);
}
// The jump thunk BLSE's detours call through, as the game's own calls do: the game's jump to
// `function`, or a jump another mod put there (in-game test: Protean Frenzy Improved's loader mod
// hooks SelectWeightedSequence's and the knockback link's thunks). A call through it then reaches
// that mod's hook and the game's function exactly as the game's own call would.
bool thunk_usable(std::uint32_t thunk, std::uint32_t function, const char* what) {
    if (thunk_jumps_to(thunk, function)) return true;
    if (!base || !is_module_code(module, base + thunk)) return false;
    unsigned char code = 0;
    __try { code = base[thunk]; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    if (code != 0xE9) return false;
    if (log_fn) {
        char line[200];
        sprintf_s(line, "animation: %s is hooked by another mod (vampire.dll+0x%x); BLSE calls through it, as the game does", what, thunk);
        log_fn(line);
    }
    return true;
}
// A selector the patched call reaches: its thunk (see thunk_usable) and the function's first bytes and name.
bool selector_ok(std::uint32_t thunk, std::uint32_t function, const unsigned char* code, std::size_t size, const char* scope) {
    // Another mod's inline hook at the start (in-game test: Protean Frenzy Improved jumps from
    // SelectWeightedSequence's first 5 bytes, `mov eax,4000h`): the rest must be the game's. BLSE
    // only calls the selector, as the game does, so the call reaches that hook either way.
    bool hooked = false;
    if (!code_is(base + function, code, size) && size > 5 && code_is(base + function + 5, code + 5, size - 5)) {
        __try { hooked = base[function] == 0xE9; }
        __except (EXCEPTION_EXECUTE_HANDLER) { hooked = false; }
        if (hooked && log_fn) {
            char line[200];
            sprintf_s(line, "animation: %s is hooked by another mod at its start; BLSE calls it through that hook, as the game does", scope);
            log_fn(line);
        }
    }
    if (!hooked && is_module_code(module, base + function) && !code_is(base + function, code, size) && log_fn) {
        unsigned char now[16] = {}; // refused: what is there instead, for the report
        const std::size_t n = size < sizeof(now) ? size : sizeof(now);
        __try { std::memcpy(now, base + function, n); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        char line[256];
        int at = sprintf_s(line, "animation: %s at vampire.dll+0x%x differs; it starts with", scope, function);
        for (std::size_t i = 0; i < n && at > 0 && at < static_cast<int>(sizeof(line)) - 4; ++i) at += sprintf_s(line + at, sizeof(line) - at, " %02X", now[i]);
        log_fn(line);
    }
    return is_module_code(module, base + function) && (hooked || code_is(base + function, code, size)) &&
           mentions_string(base + function, 0x60, scope, module) && thunk_usable(thunk, function, scope);
}
// A site redirect_call_site can take: the game's call (not claimed by anyone) or BLSE's own.
bool site_free(const CallSite& s, void* detour) {
    const SiteState st = site_state(s, detour);
    return st == SiteState::ours ||
           (st == SiteState::original && !patch_registry().overlapping(reinterpret_cast<std::uintptr_t>(base + s.window + s.call_at), s.patch_size));
}
// Puts back the game's call at a site this attempt redirected (a group installed all or none).
void undo_call_site(const CallSite& s) {
    unsigned char* call = base + s.window + s.call_at;
    if (write_protected(call, s.bytes + s.call_at, s.patch_size)) patch_registry().release(reinterpret_cast<std::uintptr_t>(call), internal_owner);
}
// Redirects every site, or none: sites this attempt wrote are put back if a later one fails.
bool redirect_group(const CallSite* const* sites, void* const* detours, int count, const char* label) {
    bool fresh[8] = {};
    if (count > 8) return false;
    for (int i = 0; i < count; ++i)
        if (!site_free(*sites[i], detours[i])) return false;
    for (int i = 0; i < count; ++i) {
        fresh[i] = site_state(*sites[i], detours[i]) == SiteState::original;
        if (redirect_call_site(*sites[i], detours[i], label)) continue;
        for (int k = 0; k < i; ++k)
            if (fresh[k]) undo_call_site(*sites[k]);
        return false;
    }
    return true;
}
unsigned picks_installed = 0, picks_tried = 0; // bits 1 << kind
// A callee BLSE only forwards: permit another mod's five-byte entry jump, checking the rest.
bool forwarded_code(std::uint32_t rva, const unsigned char* code, std::size_t size) {
    if (animation_code_is(rva, code, size)) return true;
    const unsigned char jump = 0xe9;
    return animation_code_is(rva, &jump, 1) && animation_code_is(rva + 5, code + 5, size - 5);
}
bool install_pick(int kind) {
    const unsigned bit = 1u << kind;
    if (picks_installed & bit) return true;
    if (picks_tried & bit) return false;
    picks_tried |= bit;
    bool ok = false;
    switch (kind) {
    case pick_activity: ok = install_resolve(); break;
    case pick_gesture:
        if (call_site_target(gesture_call) != rva_thunk_weighted ||
            !selector_ok(rva_thunk_weighted, rva_select_weighted, select_weighted_code, sizeof(select_weighted_code), "CBaseAnimating::SelectWeightedSequence")) {
            log_pick_unavailable(kind, "AddGesture's call or SelectWeightedSequence differs, or is patched");
            break;
        }
        gesture_select = base + rva_thunk_weighted;
        ok = redirect_call_site(gesture_call, reinterpret_cast<void*>(&hook_gesture_select), "animation: gestures");
        break;
    case pick_melee: {
        const CallSite* group[] = {&weapon_melee_call, &player_combo_call};
        void* const detours[] = {reinterpret_cast<void*>(&hook_weapon_melee), reinterpret_cast<void*>(&hook_player_combo)};
        const bool player_ok = forwarded_code(0x160f90, player_melee_code, sizeof(player_melee_code)) &&
            forwarded_code(0x3250d0, force_code, sizeof(force_code)) &&
            thunk_usable(0xd229, 0x160f90, "player melee choice") &&
            thunk_usable(0x158b6, 0x3250d0, "ForcePreTranslatedSequenceAndActivity") &&
            redirect_group(group, detours, 2, "animation: player melee and combos");
        if (!player_ok) log_pick_unavailable(kind, "player melee/combos differ or are patched (neither player site redirected)");
        // The first 5 bytes are the game's or BLSE's own jump still there (vampire.dll not reloaded);
        // the rest must be the game's either way.
        ok = is_module_code(module, base + rva_melee) &&
             (code_is(base + rva_melee, melee_code, 5) || jumps_to(base + rva_melee, reinterpret_cast<void*>(&hook_melee))) &&
             code_is(base + rva_melee + 5, melee_code + 5, sizeof(melee_code) - 5) &&
             mentions_string(base + rva_melee, 0x60, "CBaseCombatCharacter::ChooseMeleeAttackSequence", module);
        if (!ok) { log_pick_unavailable(kind, "NPC ChooseMeleeAttackSequence differs"); ok = player_ok; break; }
        ok = hook(melee_hook, rva_melee, melee_code, 5, reinterpret_cast<void*>(&hook_melee), "BLSE: melee attack choice") || player_ok;
        break;
    }
    case pick_knockback: {
        if (!code_is(base + rva_link_next, link_next_code, sizeof(link_next_code)) || !code_is(base + rva_link_wall, link_wall_code, sizeof(link_wall_code))) {
            log_pick_unavailable(kind, "the knockback flight's sequence links differ or are patched");
            break;
        }
        if (!thunk_usable(rva_thunk_next, rva_link_next, "the knockback flight's next-sequence link") ||
            !thunk_usable(rva_thunk_wall, rva_link_wall, "the knockback flight's wall link")) {
            log_pick_unavailable(kind, "the knockback flight's link thunks differ");
            break;
        }
        // All five or none (a flight half changed would mix two mods' animations).
        bool sites = true;
        const CallSite* group[link_sites];
        for (int i = 0; i < link_sites && sites; ++i) {
            const std::uint32_t t = call_site_target(link_calls[i]);
            sites = (t == rva_thunk_next || t == rva_thunk_wall) && site_free(link_calls[i], link_detours[i]);
            group[i] = &link_calls[i];
        }
        if (!sites) { log_pick_unavailable(kind, "the knockback task code differs or is patched"); break; }
        for (int i = 0; i < link_sites; ++i) link_original[i] = base + call_site_target(link_calls[i]);
        ok = redirect_group(group, link_detours, link_sites, "animation: knockback flights");
        if (!ok) log_pick_unavailable(kind, "a knockback call could not be redirected; none is");
        break;
    }
    case pick_player:
        if (call_site_target(player_weighted_call) != rva_thunk_weighted || call_site_target(player_heaviest_call) != rva_thunk_heaviest ||
            call_site_target(player_layer_call) != rva_thunk_weighted ||
            !selector_ok(rva_thunk_weighted, rva_select_weighted, select_weighted_code, sizeof(select_weighted_code), "CBaseAnimating::SelectWeightedSequence") ||
            !selector_ok(rva_thunk_heaviest, rva_select_heaviest, select_heaviest_code, sizeof(select_heaviest_code), "CBaseAnimating::SelectHeaviestSequence")) {
            log_pick_unavailable(kind, "the player's selector calls or the selectors differ, or are patched");
            break;
        }
        player_weighted = base + rva_thunk_weighted;
        player_heaviest = base + rva_thunk_heaviest;
        player_layer = base + rva_thunk_weighted;
        // Both calls of the setter, or neither (the player would switch between two choices).
        {
            const CallSite* group[2] = {&player_weighted_call, &player_heaviest_call};
            void* const detours[2] = {reinterpret_cast<void*>(&hook_player_weighted), reinterpret_cast<void*>(&hook_player_heaviest)};
            if (!site_free(player_weighted_call, detours[0]) || !site_free(player_heaviest_call, detours[1])) {
                log_pick_unavailable(kind, "the player's animation code differs or is patched");
                break;
            }
            ok = redirect_group(group, detours, 2, "animation: the player");
            if (!ok) { log_pick_unavailable(kind, "a call of the player's animation setter could not be redirected; neither is"); break; }
        }
        if (ok && !redirect_call_site(player_layer_call, reinterpret_cast<void*>(&hook_player_layer), "animation: the player's weapon layer") && log_fn)
            log_fn("animation: the player's weapon layer keeps the game's choice");
        break;
    case pick_viewmodel: {
        // both of SendWeaponAnim's picks or neither (the hands would follow another choice).
        if (call_site_target(vm_weapon_call) != rva_thunk_weighted || call_site_target(vm_hands_call) != rva_thunk_same ||
            !selector_ok(rva_thunk_weighted, rva_select_weighted, select_weighted_code, sizeof(select_weighted_code), "CBaseAnimating::SelectWeightedSequence") ||
            !selector_ok(rva_thunk_same, rva_select_same, select_same_code, sizeof(select_same_code), "CBaseAnimating::SelectSameSequence")) {
            log_pick_unavailable(kind, "SendWeaponAnim's selector calls or the selectors differ, or are patched; neither first-person pick is changed");
            break;
        }
        const CallSite* group[2] = {&vm_weapon_call, &vm_hands_call};
        void* const detours[2] = {reinterpret_cast<void*>(&hook_vm_weapon), reinterpret_cast<void*>(&hook_vm_hands)};
        if (!site_free(vm_weapon_call, detours[0]) || !site_free(vm_hands_call, detours[1])) {
            log_pick_unavailable(kind, "SendWeaponAnim differs or another mod patched it; neither first-person pick is changed");
            break;
        }
        vm_weapon_select = base + rva_thunk_weighted;
        vm_hands_select = base + rva_thunk_same;
        vm_context = ViewContext{false, false, -1, 0, -1, "", ""};
        ok = redirect_group(group, detours, 2, "animation: first person (view models)");
        if (!ok) log_pick_unavailable(kind, "a call of SendWeaponAnim could not be redirected; neither is");
        else if (log_fn) log_fn("animation: first-person (view model) picks hooked");
        break;
    }
    default: break;
    }
    if (ok) picks_installed |= bit;
    return ok;
}
// Kinds 0-4, all with the first rule, filter or listener (as before 0.7); the first-person kind
// only when someone uses it (viewmodel_wanted).
void install_picks() {
    for (int k = 0; k < pick_viewmodel; ++k) install_pick(k);
    if (viewmodel_wanted()) install_pick(pick_viewmodel);
}
bool picks_wanted() { return !rules.empty() || !filters.empty() || wanted(BLSE_MSG_ANIM_CHOSEN); }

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

bool animation_who_matches(const std::string& who_text, std::uint32_t handle, const char* classname, const char* name, const char* model,
                           bool player, bool every_entity) {
    const char* who = who_text.c_str();
    if (!std::strcmp(who, "*")) return !player || every_entity;
    if (who[0] == '#') return static_cast<std::uint32_t>(std::strtoul(who + 1, nullptr, 10)) == handle;
    if (!_strnicmp(who, "model:", 6)) {
        if (!model || !who[6] || (player && !every_entity)) return false;
        std::string m(model), w(who + 6);
        for (auto& c : m) c = static_cast<char>(c == '\\' ? '/' : tolower(static_cast<unsigned char>(c)));
        for (auto& c : w) c = static_cast<char>(c == '\\' ? '/' : tolower(static_cast<unsigned char>(c)));
        return m.find(w) != std::string::npos;
    }
    return (classname && !_stricmp(who, classname)) || (name && *name && !_stricmp(who, name));
}

const AnimationRule* match_animation_rule(const std::vector<AnimationRule>& list, int activity, int translated, std::uint32_t handle,
                                          const char* classname, const char* name, const char* model, bool player) {
    for (const auto& r : list) {
        if (r.activity != activity && r.activity != translated) continue;
        if (animation_who_matches(r.who, handle, classname, name, model, player, false)) return &r;
    }
    return nullptr;
}

bool player_melee_choice(bool player, int sequence) { return player && sequence >= 0; }
int accept_filter_choice(int proposed, int current, int count) { return proposed >= 0 && proposed < count ? proposed : current; }

const char* animation_pick_name(int kind) {
    static const char* const names[pick_kinds] = {"activity", "gesture", "melee", "knockback", "player", "viewmodel"};
    return kind >= 0 && kind < pick_kinds ? names[kind] : "";
}

int viewmodel_who_channel(const std::string& who) {
    const char* w = who.c_str();
    if (!_stricmp(w, "viewmodel") || !_strnicmp(w, "viewmodel:", 10)) return 0;
    if (!_stricmp(w, "hands") || !_strnicmp(w, "hands:", 6)) return 1;
    return -1;
}

namespace {
std::string lower_path(const char* text) {
    std::string out(text ? text : "");
    for (auto& c : out) c = static_cast<char>(c == '\\' ? '/' : tolower(static_cast<unsigned char>(c)));
    return out;
}
}

bool viewmodel_who_matches(const std::string& who, int channel, const char* classname, const char* model, const char* weapon_class,
                           const char* weapon_model) {
    if (channel < 0 || viewmodel_who_channel(who) != channel) return false;
    const std::size_t prefix = channel == 0 ? 9 : 5; // "viewmodel" / "hands"
    if (who.size() == prefix) return true;            // every weapon / every hands model
    const char* text = who.c_str() + prefix + 1;
    if (!*text) return false;
    auto contains = [text](const char* path) { return path && *path && lower_path(path).find(lower_path(text)) != std::string::npos; };
    if (channel == 0) return (classname && !_stricmp(text, classname)) || contains(model);
    // hands: their own model, or the weapon they hold (in-game test: a plain 'hands' rule also
    // changed the shotgun's, the flamethrower's and a Discipline cast's hands)
    return contains(model) || (weapon_class && !_stricmp(text, weapon_class)) || contains(weapon_model);
}

const AnimationRule* match_viewmodel_rule(const std::vector<AnimationRule>& list, int channel, int activity, int translated,
                                          const char* classname, const char* model, const char* weapon_class, const char* weapon_model) {
    for (const auto& r : list) {
        if (r.activity != activity && r.activity != translated) continue;
        if (viewmodel_who_matches(r.who, channel, classname, model, weapon_class, weapon_model)) return &r;
    }
    return nullptr;
}

int viewmodel_paired_index(int weapon_count, int weapon_index, int hands_count) {
    return weapon_count > 0 && weapon_count == hands_count && weapon_index >= 0 && weapon_index < hands_count ? weapon_index : -1;
}

int viewmodel_accept_choice(int proposed, int current, int count) {
    return accept_filter_choice(proposed, current, count < max_viewmodel_sequences ? count : max_viewmodel_sequences);
}

const CallSite& viewmodel_call_site(int channel) { return channel == 1 ? vm_hands_call : vm_weapon_call; }

SiteState compare_call_site(const unsigned char* code, std::uintptr_t window_address, const CallSite& s, std::uintptr_t detour) {
    if (!code || !s.bytes || (s.patch_size != 5 && s.patch_size != 6) || s.call_at + s.patch_size > s.size) return SiteState::differs;
    for (std::size_t i = 0; i < s.size; ++i)
        if ((i < s.call_at || i >= s.call_at + s.patch_size) && code[i] != s.bytes[i]) return SiteState::differs;
    if (std::memcmp(code + s.call_at, s.bytes + s.call_at, s.patch_size) == 0) return SiteState::original;
    if (code[s.call_at] == 0xE8 && (s.patch_size == 5 || code[s.call_at + 5] == 0x90)) {
        std::int32_t rel = 0;
        std::memcpy(&rel, code + s.call_at + 1, 4);
        if (window_address + s.call_at + 5 + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rel)) == detour) return SiteState::ours;
    }
    return SiteState::differs;
}

std::uint32_t call_site_target(const CallSite& s) {
    if (!s.bytes || s.patch_size != 5 || s.call_at + 5 > s.size || s.bytes[s.call_at] != 0xE8) return 0;
    std::int32_t rel = 0;
    std::memcpy(&rel, s.bytes + s.call_at + 1, 4);
    return static_cast<std::uint32_t>(s.window + s.call_at + 5 + static_cast<std::uint32_t>(rel));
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
namespace {
AnimationResult init_animation_checked(HMODULE vampire, const char* profile, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    log_fn = log;
    available = false;
    if (!profile || std::strcmp(profile, supported_profile)) return {false, "not available for this game build (needs a recognized build profile)"};
    if (!vampire) return {false, "vampire.dll is not loaded"};
    base = reinterpret_cast<unsigned char*>(vampire);
    module = vampire;
    bus = &message_bus;
    // Again after an engine restart (vampire.dll may have been reloaded): hooks go in again on use.
    events_installed = events_failed = maintain_installed = resolve_installed = finished_patched = reset_info_installed = false;
    picks_installed = picks_tried = 0; // the other choice points too
    holds.clear();
    pending.clear();
    waits_to_end.clear();
    main_thread = thread;
    // Hooked functions (stolen > 0) may still carry BLSE's own jump when vampire.dll was not
    // reloaded: then the jump, NOPs up to `stolen` and the game's bytes after it.
    struct Check {
        std::uint32_t rva; const unsigned char* code; std::size_t size; const char* what; const char* scope;
        std::size_t stolen = 0; const void* detour = nullptr;
    };
    const Check checks[] = {
        {rva_lookup, lookup_code, sizeof(lookup_code), "LookupSequence", "CBaseAnimating::LookupSequence"},
        {rva_name, name_code, sizeof(name_code), "GetSequenceName", "CBaseAnimating::GetSequenceName"},
        {rva_activity, activity_code, sizeof(activity_code), "GetSequenceActivity", "CBaseAnimating::GetSequenceActivity"},
        {rva_flags, flags_code, sizeof(flags_code), "GetSequenceFlags", "CBaseAnimating::GetSequenceFlags"},
        {rva_duration, duration_code, sizeof(duration_code), "SequenceDuration", "CBaseAnimating::SequenceDuration"},
        {rva_reset_sequence, reset_sequence_code, sizeof(reset_sequence_code), "ResetSequence", nullptr},
        {rva_reset_info, reset_info_code, sizeof(reset_info_code), "ResetSequenceInfo", "CBaseAnimating::ResetSequenceInfo ", // the game's name ends with a space
         6, reinterpret_cast<const void*>(&hook_reset_info)},
        {rva_finished, finished_code, sizeof(finished_code), "OnSequenceFinished", "CBaseAnimating::OnSequenceFinished"},
        {rva_maintain, maintain_code, sizeof(maintain_code), "MaintainActivity", nullptr, 5, reinterpret_cast<const void*>(&hook_maintain)},
        {rva_resolve, resolve_code, sizeof(resolve_code), "ResolveActivityToSequence", nullptr, 5, reinterpret_cast<const void*>(&hook_resolve)},
        {rva_act_index, act_index_code, sizeof(act_index_code), "ActivityList_IndexForName", nullptr},
        {rva_act_name, act_name_code, sizeof(act_name_code), "ActivityList_NameForIndex", nullptr},
    };
    const auto code_ok = [&](const Check& c) {
        if (code_is(base + c.rva, c.code, c.size)) return true;
        if (!c.stolen || c.stolen > c.size || !jumps_to(base + c.rva, c.detour)) return false;
        static const unsigned char nops[16] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
        return (c.stolen <= 5 || code_is(base + c.rva + 5, nops, c.stolen - 5)) &&
               (c.stolen == c.size || code_is(base + c.rva + c.stolen, c.code + c.stolen, c.size - c.stolen));
    };
    for (const auto& c : checks) {
        if (!is_module_code(vampire, base + c.rva) || !code_ok(c) ||
            (c.scope && !mentions_string(base + c.rva, 0x60, c.scope, vampire))) {
            static char reason[96];
            sprintf_s(reason, "the game's %s differs from the analyzed build", c.what);
            return {false, reason};
        }
    }
    if (!models_available()) return {false, "model access is unavailable"};
    available = true;
    animation_subscribe_level(message_bus); // normally done at BLSE's start already (see animation.h)
    init_anim_events(message_bus, thread, log); // model animation events (hooks on first use)
    return {true, "sequences, playing, reading, events and rules (hooks installed on first use)"};
}
}

AnimationResult init_animation(HMODULE vampire, const char* profile, MessageBus& message_bus, DWORD thread, void (*log)(const char*)) {
    const AnimationResult r = init_animation_checked(vampire, profile, message_bus, thread, log);
    init_pending = false;
    std::vector<EarlyRule> early;
    std::vector<Filter> early_f;
    early.swap(early_rules);
    early_f.swap(early_filters);
    if (!r.installed) {
        anim_events_init_failed(); // its early rules and filters are dropped too
        if ((!early.empty() || !early_f.empty()) && log_fn) {
            char line[200];
            sprintf_s(line, "animation: %u rule(s) and %u filter(s) made at startup are dropped (animation is unavailable)",
                      static_cast<unsigned>(early.size()), static_cast<unsigned>(early_f.size()));
            log_fn(line);
        }
        return r;
    }
    // In the order they were made, as if made now (a later call for the same who and activity wins);
    // rules naming activities wait for the first level (apply_kept_rules from animation_tick).
    early.swap(early_rules);
    apply_kept_rules();
    for (const auto& f : early_f) {
        const bool ok = f.fn ? add_animation_filter(f.owner, f.fn, f.user) : add_animation_filter_ex(f.owner, f.fnx, f.user, f.kinds);
        if (!ok && log_fn) log_fn("animation: a filter added at startup is dropped (its hooks are unavailable on this build)");
    }
    return r;
}

bool animation_subscribe_level(MessageBus& message_bus) {
    static bool subscribed = false;
    if (subscribed) return false;
    subscribed = true;
    message_bus.subscribe(internal_owner, BLSE_MSG_LEVEL_INIT, on_level, nullptr);
    anim_events_subscribe_level(message_bus);
    return true;
}

void animation_set_main_thread(DWORD thread) {
    main_thread = thread;
    anim_events_set_main_thread(thread);
}

bool animation_on_main_thread() { return main_thread && GetCurrentThreadId() == main_thread; }

void animation_engine_restart() {
    // vampire.dll is loaded again: until init_animation sees the new one, calls are kept, not run
    // against the old module.
    available = false;
    init_pending = true;
    anim_events_engine_restart();
}

bool animation_available() { return available; }

void animation_tick() {
    if (!available || GetCurrentThreadId() != main_thread || !world_level_running()) return;
    if (!early_rules.empty() && activities_known()) apply_kept_rules(); // rules waiting for the activity names
    if (!events_installed && !events_failed && (wanted(BLSE_MSG_ANIM_STARTED) || wanted(BLSE_MSG_ANIM_ENDED))) install_events();
    if (!resolve_installed && (wanted(BLSE_MSG_ANIM_CHOSEN) || !rules.empty() || !filters.empty())) install_resolve();
    // each kind tried once per engine start; the first-person kind only once someone uses it.
    if ((picks_tried & pick_before_viewmodel) != pick_before_viewmodel && picks_wanted()) install_picks();
    if (!(picks_tried & (1u << pick_viewmodel)) && viewmodel_wanted()) install_pick(pick_viewmodel);
    anim_events_tick();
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
    for (std::size_t k = 0; k < early_rules.size();) {
        if (early_rules[k].owner == owner) early_rules.erase(early_rules.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
    for (std::size_t k = 0; k < early_filters.size();) {
        if (early_filters[k].owner == owner) early_filters.erase(early_filters.begin() + static_cast<std::ptrdiff_t>(k));
        else ++k;
    }
    anim_events_remove_owner(owner); // its event rules and filters
    for (std::size_t k = 0; k < viewmodel_requests.size();) {
        if (viewmodel_requests[k] == owner) viewmodel_requests.erase(viewmodel_requests.begin() + static_cast<std::ptrdiff_t>(k));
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

namespace {
// Keeps a rule to apply later (a later call for the same who and activity replaces it).
bool keep_rule(Owner owner, const char* who, const char* activity, const char* sequences) {
    if (!animation_on_main_thread() || !who || !*who || std::strlen(who) > 200 || !activity || !*activity || std::strlen(activity) > 127)
        return false;
    try {
        for (std::size_t k = 0; k < early_rules.size(); ++k) {
            if (!_stricmp(early_rules[k].who.c_str(), who) && !_stricmp(early_rules[k].activity.c_str(), activity)) {
                early_rules.erase(early_rules.begin() + static_cast<std::ptrdiff_t>(k));
                break;
            }
        }
        early_rules.push_back(EarlyRule{owner, who, activity, sequences ? sequences : ""});
        return true;
    } catch (...) { return false; }
}
bool has_kept_rule(const char* who) {
    for (const auto& e : early_rules)
        if (!_stricmp(e.who.c_str(), who)) return true;
    return false;
}
// The game registers its activity names when the first level starts (in-game test: a rule naming
// ACT_IDLE at startup was dropped as unknown); until then only numbers resolve.
bool activities_known() { return activity_id("ACT_IDLE") >= 0; }
// Applies kept rules, in order, as if made now; those still waiting for activity names are kept again.
void apply_kept_rules() {
    std::vector<EarlyRule> kept;
    kept.swap(early_rules);
    for (const auto& e : kept) {
        if (set_animation_rule(e.owner, e.who.c_str(), e.activity.c_str(), e.sequences.c_str()) || !log_fn) continue;
        char line[400];
        sprintf_s(line, "animation: a rule made at startup is dropped (who '%.200s', activity '%.100s': unknown activity, or the hook is unavailable)",
                  e.who.c_str(), e.activity.c_str());
        log_fn(line);
    }
}
}

bool set_animation_rule(Owner owner, const char* who, const char* activity, const char* sequences) {
    if (!available && init_pending) return keep_rule(owner, who, activity, sequences); // before init_animation: applied by it
    if (!available || GetCurrentThreadId() != main_thread || !who || !*who || std::strlen(who) > 200 || !activity) return false;
    const int act = activity_id(activity);
    if (act < 0) return activities_known() ? false : keep_rule(owner, who, activity, sequences); // applied when a level starts
    // a kept rule for this who may name the same activity ('ACT_IDLE' kept, now 1). It
    // cannot be compared before the names are known, so this rule waits too: both then apply in the
    // order they were made, and the later one wins as documented.
    if (has_kept_rule(who)) return keep_rule(owner, who, activity, sequences);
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
        install_picks(); // gestures, melee, knockback flights, the player (each optional)
        // a first-person who installs the view-model picks (logged if unavailable). The rule is
        // kept either way: kinds 0-4 still read the same text as a classname or name, as before.
        if (viewmodel_who_channel(who) >= 0) install_pick(pick_viewmodel);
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
    if (!available && init_pending) {
        if (!animation_on_main_thread() || !filter) return false;
        try { early_filters.push_back(Filter{owner, filter, nullptr, user, 1u << pick_activity}); return true; }
        catch (...) { return false; }
    }
    if (!available || GetCurrentThreadId() != main_thread || !filter) return false;
    if (!install_resolve()) return false;
    try { filters.push_back(Filter{owner, filter, nullptr, user, 1u << pick_activity}); return true; }
    catch (...) { return false; }
}

bool add_animation_filter_ex(Owner owner, AnimationFilterEx filter, void* user, unsigned kinds) {
    if (!available && init_pending) {
        if (!animation_on_main_thread() || !filter || !kinds || (kinds & ~pick_all)) return false;
        try { early_filters.push_back(Filter{owner, nullptr, filter, user, kinds}); return true; }
        catch (...) { return false; }
    }
    if (!available || GetCurrentThreadId() != main_thread || !filter || !kinds || (kinds & ~pick_all)) return false;
    bool any = false;
    for (int k = 0; k < pick_kinds; ++k)
        if (kinds & (1u << k)) any = install_pick(k) || any;
    if (!any) return false; // none of its kinds can be hooked on this build
    try { filters.push_back(Filter{owner, nullptr, filter, user, kinds}); return true; }
    catch (...) { return false; }
}

unsigned animation_picks_installed() { return picks_installed; }

bool report_viewmodel_picks(Owner owner, bool on) {
    if (!animation_on_main_thread()) return false;
    // Counted: every 'on' needs its own 'off' (Python's scripts share one owner, so one script's
    // 'off' never ends another's request). The owner's requests all end with it.
    try {
        if (!on) {
            for (std::size_t k = viewmodel_requests.size(); k-- > 0;) {
                if (viewmodel_requests[k] != owner) continue;
                viewmodel_requests.erase(viewmodel_requests.begin() + static_cast<std::ptrdiff_t>(k));
                break;
            }
            return true;
        }
        viewmodel_requests.push_back(owner);
    } catch (...) { return false; }
    if (!available) return init_pending; // installed by animation_tick once animation is ready
    return install_pick(pick_viewmodel);
}

bool viewmodel_entities(std::uint32_t& weapon, std::uint32_t& view, std::uint32_t& hands) {
    weapon = view = hands = no_viewmodel_entity;
    if (!ready()) return false;
    const void* player = entity_by_index(1);
    if (!is_player(player)) return false;
    auto entity_at = [player](std::size_t offset) {
        const void* e = entity_from_handle(static_cast<std::uint32_t>(read_int(player, offset)));
        return is_animating(e) ? entity_handle(e) : no_viewmodel_entity;
    };
    weapon = entity_at(active_weapon_offset);
    view = entity_at(view_models_offset);
    hands = entity_at(view_models_offset + 4);
    return true;
}

bool redirect_call_site(const CallSite& s, void* detour, const char* label) {
    const SiteState st = site_state(s, detour);
    unsigned char* call = base ? base + s.window + s.call_at : nullptr;
    auto refuse = [&](const char* why) {
        if (log_fn) {
            char line[256];
            sprintf_s(line, "animation: %s unavailable (%s at vampire.dll+0x%x)", s.what ? s.what : "?", why, s.window + static_cast<unsigned>(s.call_at));
            log_fn(line);
        }
        return false;
    };
    if (st == SiteState::differs) return refuse("the game's code differs");
    if (st == SiteState::ours) { claim_internal_patch(call, s.patch_size, PatchKind::call, label); return true; } // still there
    if (patch_registry().overlapping(reinterpret_cast<std::uintptr_t>(call), s.patch_size)) return refuse("another mod patched it");
    unsigned char patch[6] = {0xE8, 0, 0, 0, 0, 0x90};
    const std::int32_t rel = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(detour) - reinterpret_cast<std::intptr_t>(call + 5));
    std::memcpy(patch + 1, &rel, 4);
    if (!write_protected(call, patch, s.patch_size)) return refuse("the code cannot be written");
    claim_internal_patch(call, s.patch_size, PatchKind::call, label);
    return true;
}

bool thunk_jumps_to(std::uint32_t rva, std::uint32_t target_rva) {
    if (!base || !is_module_code(module, base + rva)) return false;
    unsigned char code[5];
    __try { std::memcpy(code, base + rva, 5); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    std::int32_t rel = 0;
    std::memcpy(&rel, code + 1, 4);
    return code[0] == 0xE9 && static_cast<std::uint32_t>(rva + 5 + static_cast<std::uint32_t>(rel)) == target_rva;
}

bool animation_code_is(std::uint32_t rva, const unsigned char* bytes, std::size_t size) {
    return base && bytes && size && is_module_code(module, base + rva) && is_module_code(module, base + rva + size - 1) && code_is(base + rva, bytes, size);
}
unsigned char* animation_module_base() { return available ? base : nullptr; }
void animation_sequence_name(const void* e, int seq, char (&out)[128]) {
    out[0] = 0;
    if (available && e) sequence_name(e, seq, out);
}
void animation_model_name(const void* e, char (&out)[128]) {
    out[0] = 0;
    if (available && e) model_name(e, out);
}
bool animation_is_player(const void* e) { return is_player(e); }
}
