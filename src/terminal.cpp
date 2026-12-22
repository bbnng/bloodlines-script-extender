// In-game computer terminals and keypads: see terminal.h.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "terminal.h"
#include "game_entities.h"
#include "game_events.h"
#include "menus.h"
#include "signature.h"
#include "split_bridge.h"
#include "split_link.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace blse {
namespace {

constexpr int term_max_cols = 36;
constexpr int term_max_rows = 24;
constexpr int term_input_cap = 35; // m_InputBuffer[36] at +3800 (+3836 is next field)

// client.dll C_BaseTerminal offsets (client.dll 0x100c6b30 / 0x100c6d50 / 0x100c7090).
constexpr std::size_t off_player_use_ent = 0x16B8; // C_BasePlayer::m_Local.m_idxInteractiveUseEntity
constexpr std::size_t off_c_dirty = 1960;          // 0x7a8 uint8_t
constexpr std::size_t off_c_cols = 1964;           // 0x7ac int32_t
constexpr std::size_t off_c_rows = 1968;           // 0x7b0 int32_t
constexpr std::size_t off_c_screen = 1972;         // 0x7b4 uint16_t[24][36]
constexpr std::size_t off_c_attr = 3700;           // 0xe74 uint8_t (0x80 normal, 0x00 highlight)
constexpr std::size_t off_c_cursor_col = 3704;     // 0xe78 int32_t
constexpr std::size_t off_c_cursor_row = 3708;     // 0xe7c int32_t
constexpr std::size_t off_c_right_margin = 3716;   // 0xe84 int32_t
constexpr std::size_t off_c_awaiting = 3720;       // 0xe88 uint8_t
constexpr std::size_t off_c_prompt_col = 3724;     // 0xe8c int32_t
constexpr std::size_t off_c_saved_row = 3728;      // 0xe90 uint16_t[36] (72 bytes)
constexpr std::size_t off_c_input = 3800;          // 0xed8 char[36]
constexpr std::size_t off_c_in_use = 3844;         // 0xf04 uint8_t
constexpr std::size_t off_c_allow_dir = 3853;      // 0xf0d uint8_t
constexpr std::size_t off_c_hack_flags = 3856;     // 0xf10 int32_t
constexpr std::size_t off_c_max_input = 3860;      // 0xf14 int32_t
constexpr int slot_c_key_event = 25;               // +0x64 C_BaseTerminal::KeyEvent (rva 0xc7090)

// vampire.dll CBaseTerminal / CPropHacking offsets (vampire.dll 0x100dac20 / 0x1021a830 / 0x1021cba0).
constexpr std::size_t off_s_player_term = 0x1040;  // CBasePlayer EHANDLE m_hTerminal
constexpr std::size_t off_s_in_use = 2061;         // 0x80d uint8_t
constexpr std::size_t off_s_hack_flags = 2076;     // 0x81c int32_t
constexpr std::size_t off_s_hack_guess = 2092;     // 0x82c char[16]
constexpr std::size_t off_s_subdirs_base = 2464;   // 0x9a0 SubDir*
constexpr std::size_t off_s_subdirs_count = 2476;  // 0x9ac int32_t
constexpr std::size_t off_s_funcs_base = 2484;     // 0x9b4 Function*
constexpr std::size_t off_s_funcs_count = 2496;    // 0x9c0 int32_t
constexpr std::size_t off_s_cur_subdir = 2524;     // 0x9dc int32_t (-1 home, -2 email, >=0 subdir)
constexpr std::size_t off_s_pw_target = 2528;      // 0x9e0 int32_t (-1 none)
constexpr std::size_t off_s_cur_email = 2548;      // 0x9f4 int32_t (-1 list, >=0 reading)
constexpr std::size_t off_s_vis_emails_base = 2552;// 0x9f8 int32_t*
constexpr std::size_t off_s_vis_emails_count = 2564;// 0xa04 int32_t
constexpr std::size_t off_s_email_page = 2572;     // 0xa0c int32_t
constexpr std::size_t off_s_emails_base = 2580;    // 0xa14 Email*
constexpr std::size_t off_s_emails_count = 2592;   // 0xa20 int32_t

constexpr std::size_t subdir_stride = 212;
constexpr std::size_t subdir_desc_off = 16;
constexpr std::size_t subdir_dep_off = 68;
constexpr std::size_t subdir_funcs_off = 132;
constexpr int subdir_max_funcs = 20;

constexpr std::size_t func_stride = 692;
constexpr std::size_t func_desc_off = 16;
constexpr std::size_t func_dep_off = 560;

constexpr std::size_t email_stride = 704;

// Byte patterns.
// client.dll ClientModeShared::KeyInput terminal check (VA 0x100d43a0, RVA 0xd43a0).
const char* const pat_client_keyinput =
    "8B 86 B8 16 00 00 85 C0 7E 24 8B 0D ?? ?? ?? ?? 50 E8 ?? ?? ?? ?? 85 C0 74 14 8B 10 53 8B C8 FF 52 64 84 C0 74 08";
const unsigned char code_get_client_ent[27] = {
    0x8B, 0x44, 0x24, 0x04, 0x85, 0xC0, 0x7C, 0x13, 0x8D, 0x04, 0x40, 0x8B, 0x4C, 0x81,
    0x04, 0x85, 0xC9, 0x74, 0x08, 0x8B, 0x11, 0xFF, 0x52, 0x18, 0xC2, 0x04, 0x00};
// C_BaseTerminal::KeyEvent (VA 0x100c7090, RVA 0xc7090): sub esp,78h; push ebx; push ebp; push esi; mov esi,[esp+88h]; cmp esi,60h
const unsigned char code_term_key_event[16] = {
    0x83, 0xEC, 0x78, 0x53, 0x55, 0x56, 0x8B, 0xB4, 0x24, 0x88, 0x00, 0x00, 0x00, 0x83, 0xFE, 0x60};

// vampire.dll hackcmd (VA 0x100dac20, RVA 0xdac20) verifies player +0x1040 = m_hTerminal.
const char* const pat_server_hackcmd =
    "56 57 E8 ?? ?? ?? ?? 8B F8 85 FF 74 64 8B 8F 40 10 00 00 83 F9 FF 74 59 8B 15 ?? ?? ?? ?? 8B C1 25 FF 1F 00 00";
// vampire.dll get_terminal_string (VA 0x10219400, RVA 0x219400).
const char* const pat_server_getstr =
    "81 EC C0 00 00 00 B9 ?? ?? ?? ?? 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B 8C 24 C4 00 00 00";
// vampire.dll CPropHacking::CheckDependency (VA 0x1021bec0, RVA 0x21bec0).
const char* const pat_server_checkdep =
    "53 8B 5C 24 08 56 57 8B F1 8B FB 83 C9 FF 33 C0 F2 AE F7 D1 49 F7 D9 1B C9 41 85 DB 0F 94 C0 0B C8 0F 85 9B 00 00 00";

typedef void* (__fastcall* GetClientEntFn)(void* list, void* edx, int idx);
typedef const char* (__stdcall* GetTerminalStringFn)(unsigned int idx);
typedef bool (__fastcall* CheckDepFn)(void* self, void* edx, const char* dep);

void (*log_fn)(const char*) = nullptr;
bool bridge_wired = false;

// Client.dll state.
HMODULE client_mod = nullptr;
bool client_looked = false;
void** local_player_global = nullptr;
void** client_entity_list_global = nullptr;
GetClientEntFn get_client_entity = nullptr;
const void* verified_term_vtable = nullptr;
bool last_virtual_open = false;

// Server (vampire.dll) state.
HMODULE server_mod = nullptr;
bool server_looked = false;
bool server_layout_ok = false;
GetTerminalStringFn get_term_string = nullptr;
CheckDepFn check_dep_fn = nullptr;

struct ServerTerminalMeta {
    bool open = false;
    std::uint32_t entity_handle = BLSE_NO_ENTITY;
    std::string entity_name;
    std::string mode;
    std::string subdir;
    std::vector<TerminalCommand> commands;
};

// Window process cache of world-pushed metadata (split mode).
ServerTerminalMeta mirrored_meta;
bool has_mirrored_meta = false;

// World process change detection for pushing updates over split bridge.
struct WorldSig {
    bool valid = false;
    bool open = false;
    std::uint32_t handle = BLSE_NO_ENTITY;
    int hack_flags = 0;
    int hacking_busy = 0;
    int cur_subdir = -99;
    int pw_target = -99;
    int cur_email = -99;
    int vis_emails = -1;
    int email_page = -1;
    int email_count = -1;
    int subdir_count = -1;
    int func_count = -1;
};
WorldSig world_sig;
ServerTerminalMeta last_world_meta;

#ifdef BLSE_OFFLINE_TESTS
void* test_client_terminal = nullptr;
#endif

void logf(const char* line) { if (log_fn) log_fn(line); }

std::uintptr_t module_end(HMODULE m) {
    __try {
        auto* base = reinterpret_cast<const unsigned char*>(m);
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        return reinterpret_cast<std::uintptr_t>(base) + nt->OptionalHeader.SizeOfImage;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

bool in_module(HMODULE m, const void* p, std::size_t n) {
    const auto at = reinterpret_cast<std::uintptr_t>(p);
    const auto lo = reinterpret_cast<std::uintptr_t>(m);
    const auto hi = module_end(m);
    return m && at >= lo && at < hi && n <= hi - at;
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

unsigned char* scan_sections(HMODULE m, const std::uint8_t* bytes, const std::uint8_t* mask, std::size_t n) {
    unsigned char* found = nullptr;
    __try {
        auto* base = reinterpret_cast<unsigned char*>(m);
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s) {
            if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            const Match r = find_unique(base + s->VirtualAddress, s->Misc.VirtualSize, bytes, mask, n);
            if (r.status == MatchStatus::ambiguous || (r.status == MatchStatus::unique && found)) return nullptr;
            if (r.status == MatchStatus::unique) found = base + s->VirtualAddress + r.offset;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
    return found;
}

unsigned char* scan_code(HMODULE m, const char* pattern) {
    std::vector<std::uint8_t> bytes, mask;
    for (const char* p = pattern; *p;) {
        if (*p == ' ') { ++p; continue; }
        if (p[0] == '?' && p[1] == '?') { bytes.push_back(0); mask.push_back(0); p += 2; continue; }
        const int hi = hex_digit(p[0]), lo = hi < 0 ? -1 : hex_digit(p[1]);
        if (hi < 0 || lo < 0) return nullptr;
        bytes.push_back(static_cast<std::uint8_t>(hi * 16 + lo));
        mask.push_back(0xFF);
        p += 2;
    }
    return bytes.empty() ? nullptr : scan_sections(m, bytes.data(), mask.data(), bytes.size());
}

bool read_i32_safe(const void* addr, int& out) {
    __try {
        out = *static_cast<const int*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_u32_safe(const void* addr, std::uint32_t& out) {
    __try {
        out = *static_cast<const std::uint32_t*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool bytes_equal(const void* p, const unsigned char* expected, std::size_t n) {
    __try { return p && std::memcmp(p, expected, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

std::string ansi_to_utf8(const char* s, std::size_t max_len) {
    if (!s || !max_len) return std::string();
    std::size_t len = 0;
    while (len < max_len && s[len]) ++len;
    if (!len) return std::string();
    bool ascii = true;
    for (std::size_t i = 0; i < len; ++i)
        if (static_cast<unsigned char>(s[i]) >= 0x80) { ascii = false; break; }
    if (ascii) return std::string(s, len);
    const int wide = MultiByteToWideChar(CP_ACP, 0, s, static_cast<int>(len), nullptr, 0);
    if (wide <= 0) return std::string(s, len);
    std::wstring w(static_cast<std::size_t>(wide), L'\0');
    MultiByteToWideChar(CP_ACP, 0, s, static_cast<int>(len), &w[0], wide);
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, w.data(), wide, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return std::string(s, len);
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), wide, &out[0], bytes, nullptr, nullptr);
    return out;
}

void copy_utf8_clamped(const std::string& src, char* dst, std::size_t cap) {
    if (!dst || !cap) return;
    std::size_t n = src.size();
    if (n > cap - 1) {
        n = cap - 1;
        while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80) --n;
    }
    if (n) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

// ================================================================ client.dll lookup
bool find_client() {
#ifdef BLSE_OFFLINE_TESTS
    if (test_client_terminal) return true;
#endif
    // Cached per engine start (terminal_engine_restart clears client_mod / client_looked) so we
    // don't acquire the Windows loader lock via GetModuleHandleW on every painted frame.
    if (client_looked && client_mod)
        return local_player_global && client_entity_list_global && get_client_entity;
    HMODULE m = GetModuleHandleW(L"client.dll");
    if (!m) return false;
    if (m != client_mod || !client_looked) {
        client_mod = m;
        client_looked = true;
        local_player_global = nullptr;
        client_entity_list_global = nullptr;
        get_client_entity = nullptr;
        verified_term_vtable = nullptr;
        unsigned char* hit = scan_code(m, pat_client_keyinput);
        if (hit && in_module(m, hit - 0x88, 6)) {
            const unsigned char* lp_mov = hit - 0x88;
            if (lp_mov[0] == 0x8B && lp_mov[1] == 0x35) {
                void** lp = nullptr;
                void** el = nullptr;
                std::int32_t rel = 0;
                std::memcpy(&lp, lp_mov + 2, 4);
                std::memcpy(&el, hit + 12, 4);
                std::memcpy(&rel, hit + 18, 4);
                unsigned char* fn = hit + 22 + rel;
                if (in_module(m, lp, 4) && in_module(m, el, 4) && in_module(m, fn, sizeof(code_get_client_ent)) &&
                    bytes_equal(fn, code_get_client_ent, sizeof(code_get_client_ent))) {
                    local_player_global = lp;
                    client_entity_list_global = el;
                    get_client_entity = reinterpret_cast<GetClientEntFn>(fn);
                }
            }
        }
        if (!local_player_global)
            logf("terminal: client.dll's C_BaseTerminal lookup was not found (another client.dll?): terminal primitives unavailable");
    }
    return local_player_global && client_entity_list_global && get_client_entity;
}

unsigned char* fetch_client_entity_raw(const void** out_vtable, bool& out_in_use) {
    *out_vtable = nullptr;
    out_in_use = false;
    __try {
        auto* player = static_cast<unsigned char*>(*local_player_global);
        if (!player) return nullptr;
        const int idx = *reinterpret_cast<const int*>(player + off_player_use_ent);
        if (idx <= 0 || idx >= max_entities) return nullptr;
        void* list = *client_entity_list_global;
        if (!list) return nullptr;
        auto* ent = static_cast<unsigned char*>(get_client_entity(list, nullptr, idx));
        if (!ent) return nullptr;
        const void* vt = *reinterpret_cast<const void* const*>(ent);
        if (!vt) return nullptr;
        *out_vtable = vt;
        out_in_use = ent[off_c_in_use] != 0;
        return ent;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool verify_term_key_event_slot(const void* vt) {
    __try {
        if (!in_module(client_mod, vt, (slot_c_key_event + 1) * sizeof(void*))) return false;
        const void* key_fn = static_cast<const void* const*>(vt)[slot_c_key_event];
        return in_module(client_mod, key_fn, sizeof(code_term_key_event)) &&
               std::memcmp(key_fn, code_term_key_event, sizeof(code_term_key_event)) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

unsigned char* lookup_client_terminal_raw() {
    const void* vt = nullptr;
    bool in_use = false;
    unsigned char* ent = fetch_client_entity_raw(&vt, in_use);
    if (!ent || !vt) return nullptr;
    if (vt != verified_term_vtable) {
        if (!verify_term_key_event_slot(vt) || rtti_class_name(ent) != "C_BaseTerminal") return nullptr;
        verified_term_vtable = vt;
    }
    return in_use ? ent : nullptr;
}

unsigned char* active_client_terminal() {
#ifdef BLSE_OFFLINE_TESTS
    if (test_client_terminal) {
        auto* p = static_cast<unsigned char*>(test_client_terminal);
        return p[off_c_in_use] ? p : nullptr;
    }
#endif
    if (split_role() == split_world || !level_running() || !find_client()) return nullptr;
    return lookup_client_terminal_raw();
}

// ================================================================ vampire.dll lookup
bool find_server() {
    // Cached per engine start (terminal_engine_restart clears server_mod / server_looked).
    if (server_looked && server_mod) return server_layout_ok;
    HMODULE m = GetModuleHandleW(L"vampire.dll");
    if (!m) return false;
    if (m != server_mod || !server_looked) {
        server_mod = m;
        server_looked = true;
        server_layout_ok = false;
        get_term_string = nullptr;
        check_dep_fn = nullptr;
        unsigned char* hc = scan_code(m, pat_server_hackcmd);
        unsigned char* gs = scan_code(m, pat_server_getstr);
        unsigned char* cd = scan_code(m, pat_server_checkdep);
        bool gs_ok = false;
        if (gs) {
            __try {
                const char* name = nullptr;
                std::memcpy(&name, gs + 12, 4);
                gs_ok = in_module(m, name, 16) && std::memcmp(name, "Hacking_Strings", 16) == 0;
            } __except (EXCEPTION_EXECUTE_HANDLER) { gs_ok = false; }
        }
        if (hc && gs_ok && cd) {
            get_term_string = reinterpret_cast<GetTerminalStringFn>(gs);
            check_dep_fn = reinterpret_cast<CheckDepFn>(cd);
            server_layout_ok = true;
        } else {
            logf("terminal: vampire.dll's CPropHacking was not found (another vampire.dll?): terminal command metadata unavailable");
        }
    }
    return server_layout_ok;
}

const char* safe_term_string(unsigned int idx) {
    if (!get_term_string) return "";
    __try {
        const char* s = get_term_string(idx);
        return s ? s : "";
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "";
    }
}

bool safe_check_dep(void* ent, const char* dep) {
    if (!dep || !*dep) return true;
    if (!check_dep_fn) return true;
    __try {
        return check_dep_fn(ent, nullptr, dep);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void read_fixed_cstr(const void* addr, std::size_t max_len, char* out) {
    out[0] = '\0';
    __try {
        const char* s = static_cast<const char*>(addr);
        std::size_t i = 0;
        for (; i + 1 < max_len && s[i]; ++i) out[i] = s[i];
        out[i] = '\0';
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = '\0';
    }
}

struct ServerRawState {
    bool open = false;
    const void* ent = nullptr;
    std::uint32_t handle = BLSE_NO_ENTITY;
    int hack_flags = 0;
    bool hacking_busy = false;
    int cur_subdir = -1;
    int pw_target = -1;
    int cur_email = -1;
    int vis_emails = 0;
    int email_page = 0;
    int email_count = 0;
    int subdir_count = 0;
    int func_count = 0;
    const unsigned char* subdirs = nullptr;
    const unsigned char* funcs = nullptr;
    const int* vis_email_ids = nullptr;
    const unsigned char* emails = nullptr;
};

bool read_server_terminal_fields_raw(const void* ent, std::uint32_t handle, bool is_hacking, ServerRawState& st) {
    __try {
        const auto* p = static_cast<const unsigned char*>(ent);
        if (p[off_s_in_use] == 0) return true;
        st.open = true;
        st.ent = ent;
        st.handle = handle;
        st.hack_flags = *reinterpret_cast<const int*>(p + off_s_hack_flags);
        st.hacking_busy = p[off_s_hack_guess] != 0;
        if (is_hacking) {
            st.subdirs = *reinterpret_cast<const unsigned char* const*>(p + off_s_subdirs_base);
            st.subdir_count = *reinterpret_cast<const int*>(p + off_s_subdirs_count);
            st.funcs = *reinterpret_cast<const unsigned char* const*>(p + off_s_funcs_base);
            st.func_count = *reinterpret_cast<const int*>(p + off_s_funcs_count);
            st.cur_subdir = *reinterpret_cast<const int*>(p + off_s_cur_subdir);
            st.pw_target = *reinterpret_cast<const int*>(p + off_s_pw_target);
            st.cur_email = *reinterpret_cast<const int*>(p + off_s_cur_email);
            st.vis_email_ids = *reinterpret_cast<const int* const*>(p + off_s_vis_emails_base);
            st.vis_emails = *reinterpret_cast<const int*>(p + off_s_vis_emails_count);
            st.email_page = *reinterpret_cast<const int*>(p + off_s_email_page);
            st.emails = *reinterpret_cast<const unsigned char* const*>(p + off_s_emails_base);
            st.email_count = *reinterpret_cast<const int*>(p + off_s_emails_count);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool probe_server_terminal(ServerRawState& st, std::string& cls_out) {
    st = {};
    cls_out.clear();
    if (!level_running() || !find_server()) return false;
    const void* player = entity_by_index(1);
    if (!player) return true;
    std::uint32_t handle = BLSE_NO_ENTITY;
    if (!read_u32_safe(static_cast<const unsigned char*>(player) + off_s_player_term, handle)) return false;
    if (handle == BLSE_NO_ENTITY) return true;
    const void* ent = entity_from_handle(handle);
    if (!ent) return true;
    const std::string cls = rtti_class_name(ent);
    if (cls != "CPropHacking" && cls != "CPropKeypad" && !rtti_derives_from(ent, ".?AVCBaseTerminal@@")) return true;
    if (!read_server_terminal_fields_raw(ent, handle, cls == "CPropHacking", st)) return false;
    if (st.open) cls_out = cls;
    return true;
}

void push_unique_cmd(std::vector<TerminalCommand>& out, const std::string& cmd, const char* kind, const std::string& label) {
    if (cmd.empty()) return;
    for (const auto& existing : out) {
        if (!_stricmp(existing.command.c_str(), cmd.c_str())) return;
    }
    out.push_back({cmd, kind, label});
}

void push_email_shortcut(std::vector<TerminalCommand>& out, unsigned int str_idx) {
    const char* raw = safe_term_string(str_idx);
    if (!raw || !raw[0] || !raw[1]) return; // format "[n]ext" -> shortcut is raw[1]
    char ch[2] = {raw[1], '\0'};
    push_unique_cmd(out, ansi_to_utf8(ch, 1), "builtin", ansi_to_utf8(raw, 64));
}

bool read_server_meta(ServerTerminalMeta& out, bool include_commands = true) {
    out = {};
    ServerRawState st;
    std::string cls;
    if (!probe_server_terminal(st, cls)) return false;
    if (!st.open) return true;
    out.open = true;
    out.entity_handle = st.handle;
    out.entity_name = entity_name(st.ent);

    if (st.hacking_busy) {
        out.mode = "hacking";
        return true;
    }
    if (st.hack_flags & 1) {
        out.mode = "continue";
        return true;
    }
    if (cls == "CPropKeypad") {
        out.mode = "keypad";
        return true;
    }
    if (cls != "CPropHacking") {
        out.mode = "";
        return true;
    }
    if (st.pw_target != -1) {
        // Never leak the password in terminal_commands.
        out.mode = "password";
        return true;
    }
    if (st.cur_subdir == -2) {
        if (st.cur_email != -1) {
            out.mode = "email_read";
            if (!include_commands) return true;
            push_email_shortcut(out.commands, 24); // [n]ext
            push_email_shortcut(out.commands, 25); // [p]rev
            push_email_shortcut(out.commands, 26); // [d]elete
            push_email_shortcut(out.commands, 27); // [m]enu
            push_email_shortcut(out.commands, 28); // [q]uit
            return true;
        }
        out.mode = "email_list";
        if (!include_commands) return true;
        const int vis = std::min(std::max(st.vis_emails, 0), 128);
        if (st.vis_email_ids && st.emails && st.email_count > 0) {
            for (int i = 0; i < vis; ++i) {
                int idx = -1;
                if (!read_i32_safe(st.vis_email_ids + i, idx)) break;
                if (idx < 0 || idx >= st.email_count) continue;
                char subj[33];
                read_fixed_cstr(st.emails + static_cast<std::size_t>(idx) * email_stride, sizeof(subj), subj);
                push_unique_cmd(out.commands, std::to_string(i + 1), "email", ansi_to_utf8(subj, 32));
            }
        }
        push_email_shortcut(out.commands, 24); // [n]ext
        push_email_shortcut(out.commands, 25); // [p]rev
        push_email_shortcut(out.commands, 28); // [q]uit
        return true;
    }

    const int subdirs_n = std::min(std::max(st.subdir_count, 0), 64);
    const int funcs_n = std::min(std::max(st.func_count, 0), 256);
    const bool in_subdir = st.cur_subdir >= 0 && st.cur_subdir < subdirs_n && st.subdirs != nullptr;
    out.mode = in_subdir ? "subdir" : "menu";
    if (in_subdir) {
        char sname[17];
        read_fixed_cstr(st.subdirs + static_cast<std::size_t>(st.cur_subdir) * subdir_stride, sizeof(sname), sname);
        out.subdir = ansi_to_utf8(sname, 16);
    }
    if (!include_commands) return true;
    if (in_subdir)
        push_unique_cmd(out.commands, ansi_to_utf8(safe_term_string(17), 32), "builtin", ""); // home
    if (st.email_count > 0)
        push_unique_cmd(out.commands, ansi_to_utf8(safe_term_string(36), 32), "builtin", ""); // email

    void* mut_ent = const_cast<void*>(st.ent);
    if (st.subdirs) {
        for (int i = 0; i < subdirs_n; ++i) {
            if (i == st.cur_subdir) continue;
            const unsigned char* sd = st.subdirs + static_cast<std::size_t>(i) * subdir_stride;
            char dep[65];
            read_fixed_cstr(sd + subdir_dep_off, sizeof(dep), dep);
            if (!safe_check_dep(mut_ent, dep)) continue;
            char name[17], desc[33];
            read_fixed_cstr(sd, sizeof(name), name);
            read_fixed_cstr(sd + subdir_desc_off, sizeof(desc), desc);
            push_unique_cmd(out.commands, ansi_to_utf8(name, 16), "subdir", ansi_to_utf8(desc, 32));
        }
    }
    if (in_subdir && st.funcs && funcs_n > 0) {
        const unsigned char* sd = st.subdirs + static_cast<std::size_t>(st.cur_subdir) * subdir_stride;
        for (int slot = 0; slot < subdir_max_funcs; ++slot) {
            int fi = -1;
            if (!read_i32_safe(sd + subdir_funcs_off + static_cast<std::size_t>(slot) * 4, fi)) break;
            if (fi < 0 || fi >= funcs_n) continue;
            const unsigned char* fn = st.funcs + static_cast<std::size_t>(fi) * func_stride;
            char dep[65];
            read_fixed_cstr(fn + func_dep_off, sizeof(dep), dep);
            if (!safe_check_dep(mut_ent, dep)) continue;
            char name[17], desc[33];
            read_fixed_cstr(fn, sizeof(name), name);
            read_fixed_cstr(fn + func_desc_off, sizeof(desc), desc);
            push_unique_cmd(out.commands, ansi_to_utf8(name, 16), "function", ansi_to_utf8(desc, 32));
        }
    }
    push_unique_cmd(out.commands, ansi_to_utf8(safe_term_string(35), 32), "builtin", ""); // list
    push_unique_cmd(out.commands, ansi_to_utf8(safe_term_string(34), 32), "builtin", ""); // help
    push_unique_cmd(out.commands, ansi_to_utf8(safe_term_string(33), 32), "builtin", ""); // quit
    return true;
}

// ================================================================ split bridge ("terminal_meta" + "terminal_ui")
enum : std::uint8_t {
    term_ui_op_state = 1,
    term_ui_op_set_input = 2,
};

bool has_mirrored_client_term = false;
BLSE_TerminalState mirrored_client_term = {};
std::vector<std::string> mirrored_client_screen;
bool last_sent_client_open = false;
std::uint64_t last_sent_client_hash = 0;

void send_meta_over_link(const ServerTerminalMeta& m) {
    LinkWriter w;
    w.u8(m.open ? 1u : 0u);
    w.u32(m.entity_handle);
    w.str(m.entity_name);
    w.str(m.mode);
    w.str(m.subdir);
    const std::size_t count = std::min<std::size_t>(m.commands.size(), 256);
    w.u16(static_cast<std::uint16_t>(count));
    for (std::size_t i = 0; i < count; ++i) {
        w.str(m.commands[i].command);
        w.str(m.commands[i].kind);
        w.str(m.commands[i].label);
    }
    split_bridge_send("terminal_meta", w);
}

void on_terminal_meta(LinkReader& r) {
    if (split_role() != split_screen) return;
    ServerTerminalMeta m;
    m.open = r.u8() != 0;
    m.entity_handle = r.u32();
    m.entity_name = r.str();
    m.mode = r.str();
    m.subdir = r.str();
    const std::uint16_t n = r.u16();
    if (n > 256) return;
    m.commands.reserve(n);
    for (std::uint16_t i = 0; i < n && r.ok(); ++i) {
        TerminalCommand c;
        c.command = r.str();
        c.kind = r.str();
        c.label = r.str();
        m.commands.push_back(std::move(c));
    }
    if (!r.at_end()) return;
    mirrored_meta = std::move(m);
    has_mirrored_meta = true;
}

void on_terminal_meta_drop() {
    mirrored_meta = {};
    has_mirrored_meta = false;
}

void on_terminal_link_down() {
    if (split_role() == split_world) {
        has_mirrored_client_term = false;
        std::memset(&mirrored_client_term, 0, sizeof(mirrored_client_term));
        mirrored_client_screen.clear();
    } else if (split_role() == split_screen) {
        last_sent_client_open = false;
        last_sent_client_hash = 0;
    }
}

void on_terminal_ui_msg(LinkReader& r) {
    const std::uint8_t op = r.u8();
    if (!r.ok()) return;
    if (split_role() == split_world && op == term_ui_op_state) {
        const bool open = r.u8() != 0;
        if (!open) {
            if (!r.at_end()) return;
            has_mirrored_client_term = false;
            std::memset(&mirrored_client_term, 0, sizeof(mirrored_client_term));
            mirrored_client_screen.clear();
            return;
        }
        BLSE_TerminalState st = {};
        st.struct_size = sizeof(st);
        st.open = 1;
        st.awaiting_input = r.u8() ? 1 : 0;
        copy_utf8_clamped(r.str(), st.input, sizeof(st.input));
        st.caret = r.i32();
        st.max_input = r.i32();
        st.columns = r.i32();
        st.rows = r.i32();
        st.cursor_col = r.i32();
        st.cursor_row = r.i32();
        st.prompt_col = r.i32();
        st.hack_flags = r.u32();
        st.allow_dir_keys = r.u8() ? 1 : 0;
        const std::uint16_t n = r.u16();
        if (n > static_cast<std::uint16_t>(term_max_rows)) return;
        std::vector<std::string> lines;
        lines.reserve(n);
        for (std::uint16_t i = 0; i < n && r.ok(); ++i) lines.push_back(r.str());
        if (!r.at_end()) return;
        mirrored_client_term = st;
        mirrored_client_screen = std::move(lines);
        has_mirrored_client_term = true;
    } else if (split_role() == split_screen && op == term_ui_op_set_input) {
        const std::string text = r.str();
        const int caret = r.i32();
        if (!r.at_end()) return;
        set_terminal_input(text.c_str(), caret);
    }
}

void on_terminal_snapshot() {
    if (split_role() != split_world) return;
    if (world_sig.valid && world_sig.open) send_meta_over_link(last_world_meta);
}

void wire_split_bridge() {
    if (bridge_wired) return;
    bridge_wired = true;
    split_bridge_on("terminal_meta", on_terminal_meta);
    split_bridge_on("terminal_ui", on_terminal_ui_msg);
    split_bridge_on_link(nullptr, on_terminal_link_down);
    split_bridge_on_drop(on_terminal_meta_drop);
    split_bridge_snapshot(on_terminal_snapshot);
}

// ================================================================ client buffer helpers
bool read_client_fields_raw(const unsigned char* ent, BLSE_TerminalState& out, char (&raw_input)[36], std::size_t& out_len) {
    out_len = 0;
    raw_input[0] = '\0';
    __try {
        out.open = 1;
        out.awaiting_input = ent[off_c_awaiting] ? 1 : 0;
        int cols = *reinterpret_cast<const int*>(ent + off_c_cols);
        int rows = *reinterpret_cast<const int*>(ent + off_c_rows);
        if (cols < 0) cols = 0;
        if (cols > term_max_cols) cols = term_max_cols;
        if (rows < 0) rows = 0;
        if (rows > term_max_rows) rows = term_max_rows;
        out.columns = cols;
        out.rows = rows;
        out.cursor_col = *reinterpret_cast<const int*>(ent + off_c_cursor_col);
        out.cursor_row = *reinterpret_cast<const int*>(ent + off_c_cursor_row);
        out.prompt_col = *reinterpret_cast<const int*>(ent + off_c_prompt_col);
        const int right_margin = *reinterpret_cast<const int*>(ent + off_c_right_margin);
        const int max_in_field = *reinterpret_cast<const int*>(ent + off_c_max_input);
        out.max_input = terminal_max_input_for(cols, right_margin, out.prompt_col, max_in_field);
        out.hack_flags = static_cast<std::uint32_t>(*reinterpret_cast<const int*>(ent + off_c_hack_flags));
        out.allow_dir_keys = ent[off_c_allow_dir] ? 1 : 0;

        std::size_t len = 0;
        const char* src = reinterpret_cast<const char*>(ent + off_c_input);
        for (; len < term_input_cap && src[len]; ++len) raw_input[len] = src[len];
        raw_input[len] = '\0';
        out_len = len;
        int caret = out.cursor_col - out.prompt_col;
        if (caret < 0) caret = 0;
        if (caret > static_cast<int>(len)) caret = static_cast<int>(len);
        out.caret = caret;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_client_fields(const unsigned char* ent, BLSE_TerminalState& out) {
    char raw_input[36];
    std::size_t len = 0;
    if (!read_client_fields_raw(ent, out, raw_input, len)) return false;
    copy_utf8_clamped(ansi_to_utf8(raw_input, len), out.input, sizeof(out.input));
    return true;
}

bool write_client_input_raw(unsigned char* ent, const std::string& ansi, int caret) {
    __try {
        const int cols = *reinterpret_cast<const int*>(ent + off_c_cols);
        const int rows = *reinterpret_cast<const int*>(ent + off_c_rows);
        const int cur_row = *reinterpret_cast<const int*>(ent + off_c_cursor_row);
        const int prompt_col = *reinterpret_cast<const int*>(ent + off_c_prompt_col);
        const int right_margin = *reinterpret_cast<const int*>(ent + off_c_right_margin);
        if (cols <= 0 || cols > term_max_cols || rows <= 0 || rows > term_max_rows) return false;
        if (cur_row < 0 || cur_row >= rows || prompt_col < 0 || prompt_col >= cols) return false;
        const int max_len = terminal_max_input_for(cols, right_margin, prompt_col,
                                                   *reinterpret_cast<const int*>(ent + off_c_max_input));
        if (static_cast<int>(ansi.size()) > max_len) return false;

        // 1. Restore saved prompt row (exact same operation as C_BaseTerminal::KeyEvent / OnChar).
        auto* row_cells = reinterpret_cast<std::uint16_t*>(ent + off_c_screen + static_cast<std::size_t>(cur_row) * term_max_cols * 2);
        const auto* saved_cells = reinterpret_cast<const std::uint16_t*>(ent + off_c_saved_row);
        std::memcpy(row_cells, saved_cells, term_max_cols * 2);

        // 2. Write each byte using C_BaseTerminal::PutChar cell encoding.
        const std::uint8_t attr = ent[off_c_attr];
        for (std::size_t i = 0; i < ansi.size(); ++i) {
            row_cells[prompt_col + static_cast<int>(i)] =
                terminal_encode_cell(static_cast<unsigned char>(ansi[i]), attr);
        }

        // 3. Update cursor column, input buffer, and dirty flag.
        *reinterpret_cast<int*>(ent + off_c_cursor_col) = prompt_col + caret;
        char* dst = reinterpret_cast<char*>(ent + off_c_input);
        if (!ansi.empty()) std::memcpy(dst, ansi.data(), ansi.size());
        dst[ansi.size()] = '\0';
        ent[off_c_dirty] = 1;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_client_screen_raw(const unsigned char* ent, std::uint16_t (&cells)[term_max_rows * term_max_cols], int& cols, int& rows) {
    __try {
        cols = *reinterpret_cast<const int*>(ent + off_c_cols);
        rows = *reinterpret_cast<const int*>(ent + off_c_rows);
        if (cols < 0) cols = 0;
        if (cols > term_max_cols) cols = term_max_cols;
        if (rows < 0) rows = 0;
        if (rows > term_max_rows) rows = term_max_rows;
        std::memcpy(cells, ent + off_c_screen, sizeof(cells));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string sanitize_field(const std::string& s) {
    std::string out = s;
    for (char& c : out) if (c == '\x1e' || c == '\x1f') c = ' ';
    return out;
}

} // namespace

// ================================================================ pure helpers
unsigned char terminal_decode_cell(std::uint16_t cell) {
    if (cell == 0 || cell == 0x2020u || cell == 0xA0A0u) return ' ';
    if (cell <= 0xFFu) {
        const unsigned char c = static_cast<unsigned char>(cell & 0x7Fu);
        return (c >= 0x20u && c < 0x7Fu) ? c : ' ';
    }
    const unsigned char hi = static_cast<unsigned char>((cell >> 8) & 0xFFu);
    return (hi >= 0x80u || (hi >= 0x20u && hi < 0x7Fu)) ? hi : ' ';
}

std::uint16_t terminal_encode_cell(unsigned char ch, std::uint8_t attr) {
    if (ch < 0x80u) return static_cast<std::uint16_t>((attr & 0x80u) | (ch & 0x7Fu));
    return static_cast<std::uint16_t>((static_cast<unsigned>(ch) << 8) | (attr & 0x80u));
}

std::vector<std::string> terminal_decode_screen(const std::uint16_t* cells, int cols, int rows) {
    std::vector<std::string> out;
    if (!cells || cols <= 0 || rows <= 0) return out;
    if (cols > term_max_cols) cols = term_max_cols;
    if (rows > term_max_rows) rows = term_max_rows;
    out.reserve(static_cast<std::size_t>(rows));
    char line[term_max_cols + 1];
    for (int r = 0; r < rows; ++r) {
        const std::uint16_t* row = cells + static_cast<std::size_t>(r) * term_max_cols;
        int end = cols;
        for (int c = 0; c < cols; ++c) line[c] = static_cast<char>(terminal_decode_cell(row[c]));
        while (end > 0 && line[end - 1] == ' ') --end;
        line[end] = '\0';
        out.push_back(ansi_to_utf8(line, static_cast<std::size_t>(end)));
    }
    return out;
}

int terminal_max_input_for(int cols, int right_margin, int prompt_col, int max_input_field) {
    if (cols > term_max_cols) cols = term_max_cols;
    if (right_margin < 0) right_margin = 0;
    if (prompt_col < 0) prompt_col = 0;
    int avail = cols - right_margin - prompt_col - 1;
    if (avail < 0) avail = 0;
    if (avail > term_input_cap) avail = term_input_cap;
    if (max_input_field > 0 && max_input_field < avail) avail = max_input_field;
    return avail;
}

bool terminal_sanitize_input(const char* utf8, int max_chars, bool digits_only, int caret_in, std::string& ansi_out, int& caret_out) {
    ansi_out.clear();
    caret_out = 0;
    if (max_chars < 0) max_chars = 0;
    if (max_chars > term_input_cap) max_chars = term_input_cap;
    if (!utf8 || !*utf8) return true;

    // Convert UTF-8 -> wide -> system ANSI code page (matching the game's 8-bit terminal).
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (wlen <= 0) return false;
    std::wstring wide(static_cast<std::size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, &wide[0], wlen);
    const int alen = WideCharToMultiByte(CP_ACP, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (alen <= 0) return false;
    std::string raw(static_cast<std::size_t>(alen), '\0');
    WideCharToMultiByte(CP_ACP, 0, wide.c_str(), -1, &raw[0], alen, nullptr, nullptr);
    if (!raw.empty() && raw.back() == '\0') raw.pop_back();

    for (unsigned char c : raw) {
        if (static_cast<int>(ansi_out.size()) >= max_chars) break;
        if (c < 0x20u || c == 0x7Fu) continue;
        if (digits_only && (c < '0' || c > '9')) continue;
        ansi_out.push_back(static_cast<char>(c));
    }
    const int n = static_cast<int>(ansi_out.size());
    caret_out = caret_in < 0 ? n : (caret_in > n ? n : caret_in);
    return true;
}

std::string terminal_format_commands(const std::vector<TerminalCommand>& cmds) {
    std::string out;
    for (std::size_t i = 0; i < cmds.size(); ++i) {
        if (i) out.push_back('\x1e');
        out += sanitize_field(cmds[i].command);
        out.push_back('\x1f');
        out += sanitize_field(cmds[i].kind);
        out.push_back('\x1f');
        out += sanitize_field(cmds[i].label);
    }
    return out;
}

// ================================================================ lifecycle
void init_terminal(void (*log)(const char*)) {
    log_fn = log;
    wire_split_bridge();
}

void terminal_sync_open() {
    if (split_role() == split_world) return;
    const bool now = active_client_terminal() != nullptr;
    if (now != last_virtual_open) {
        last_virtual_open = now;
        set_virtual_screen_open("C_BaseTerminal", "terminal", now);
    }
}

void terminal_tick() {
    terminal_sync_open();
    if (split_role() != split_screen || !split_linked()) return;
    const unsigned char* ent = active_client_terminal();
    if (!ent) {
        if (last_sent_client_open) {
            LinkWriter w;
            w.u8(term_ui_op_state);
            w.u8(0u);
            if (split_bridge_send("terminal_ui", w)) {
                last_sent_client_open = false;
                last_sent_client_hash = 0;
            }
        }
        return;
    }
    BLSE_TerminalState st = {};
    st.struct_size = sizeof(st);
    if (!read_client_fields(ent, st)) return;
    std::uint16_t cells[term_max_rows * term_max_cols];
    int cols = 0, rows = 0;
    std::vector<std::string> lines;
    if (read_client_screen_raw(ent, cells, cols, rows)) lines = terminal_decode_screen(cells, cols, rows);
    LinkWriter w;
    w.u8(term_ui_op_state);
    w.u8(1u);
    w.u8(st.awaiting_input ? 1u : 0u);
    w.str(st.input);
    w.i32(st.caret);
    w.i32(st.max_input);
    w.i32(st.columns);
    w.i32(st.rows);
    w.i32(st.cursor_col);
    w.i32(st.cursor_row);
    w.i32(st.prompt_col);
    w.u32(st.hack_flags);
    w.u8(st.allow_dir_keys ? 1u : 0u);
    w.u16(static_cast<std::uint16_t>(lines.size()));
    for (const auto& l : lines) w.str(l);
    const std::uint64_t h = fnv1a_bytes(fnv1a_begin(), w.data().data(), w.data().size());
    if (last_sent_client_open && h == last_sent_client_hash) return;
    if (split_bridge_send("terminal_ui", w)) {
        last_sent_client_open = true;
        last_sent_client_hash = h;
    }
}

void terminal_world_tick() {
    if (split_role() != split_world || !split_linked()) return;
    ServerRawState st;
    std::string cls;
    if (!probe_server_terminal(st, cls)) return;
    const bool changed = !world_sig.valid || world_sig.open != st.open || world_sig.handle != st.handle ||
                         world_sig.hack_flags != st.hack_flags || world_sig.hacking_busy != (st.hacking_busy ? 1 : 0) ||
                         world_sig.cur_subdir != st.cur_subdir || world_sig.pw_target != st.pw_target ||
                         world_sig.cur_email != st.cur_email || world_sig.vis_emails != st.vis_emails ||
                         world_sig.email_page != st.email_page || world_sig.email_count != st.email_count ||
                         world_sig.subdir_count != st.subdir_count || world_sig.func_count != st.func_count;
    if (!changed) return;
    world_sig = {true, st.open, st.handle, st.hack_flags, st.hacking_busy ? 1 : 0, st.cur_subdir,
                 st.pw_target, st.cur_email, st.vis_emails, st.email_page, st.email_count,
                 st.subdir_count, st.func_count};
    ServerTerminalMeta meta;
    if (!read_server_meta(meta, true)) return;
    last_world_meta = meta;
    send_meta_over_link(meta);
}

void terminal_level_shutdown() {
    if (last_virtual_open) {
        last_virtual_open = false;
        set_virtual_screen_open("C_BaseTerminal", "terminal", false);
    }
    on_terminal_meta_drop();
    has_mirrored_client_term = false;
    std::memset(&mirrored_client_term, 0, sizeof(mirrored_client_term));
    mirrored_client_screen.clear();
    last_sent_client_open = false;
    last_sent_client_hash = 0;
    world_sig = {};
    last_world_meta = {};
}

void terminal_engine_restart() {
    client_mod = nullptr;
    client_looked = false;
    local_player_global = nullptr;
    client_entity_list_global = nullptr;
    get_client_entity = nullptr;
    verified_term_vtable = nullptr;
    last_virtual_open = false;
    server_mod = nullptr;
    server_looked = false;
    server_layout_ok = false;
    get_term_string = nullptr;
    check_dep_fn = nullptr;
    on_terminal_meta_drop();
    has_mirrored_client_term = false;
    std::memset(&mirrored_client_term, 0, sizeof(mirrored_client_term));
    mirrored_client_screen.clear();
    last_sent_client_open = false;
    last_sent_client_hash = 0;
    world_sig = {};
    last_world_meta = {};
}

// ================================================================ queries & actions
bool terminal_open() {
    if (split_role() == split_world) {
        ServerRawState st;
        std::string cls;
        return probe_server_terminal(st, cls) && st.open;
    }
    return active_client_terminal() != nullptr;
}

bool read_terminal_state(BLSE_TerminalState& out) {
    const std::uint32_t size = out.struct_size;
    std::memset(&out, 0, sizeof(out));
    out.struct_size = size;
    out.entity_handle = BLSE_NO_ENTITY;
    if (split_role() == split_world) {
        if (!split_linked()) return false;
        if (!has_mirrored_client_term) return true; // linked, no terminal open
        out = mirrored_client_term;
        out.struct_size = size;
        out.entity_handle = BLSE_NO_ENTITY;
        ServerTerminalMeta meta;
        if (read_server_meta(meta, false) && meta.open) {
            copy_utf8_clamped(meta.mode, out.mode, sizeof(out.mode));
            copy_utf8_clamped(meta.subdir, out.subdir, sizeof(out.subdir));
            out.entity_handle = meta.entity_handle;
            copy_utf8_clamped(meta.entity_name, out.entity_name, sizeof(out.entity_name));
        } else {
            const char* fallback = (out.hack_flags & 1u) ? "continue" : (out.hack_flags & 2u) ? "keypad" : "";
            copy_utf8_clamped(fallback, out.mode, sizeof(out.mode));
        }
        return true;
    }
    if (!find_client()) return false;
    terminal_sync_open();
    const unsigned char* ent = active_client_terminal();
    if (!ent) return true; // available, just not open
    if (!read_client_fields(ent, out)) {
        std::memset(&out, 0, sizeof(out));
        out.struct_size = size;
        out.entity_handle = BLSE_NO_ENTITY;
        return false;
    }

    ServerTerminalMeta meta;
    bool have_meta = false;
    if (split_role() == split_screen && split_linked()) {
        if (has_mirrored_meta && mirrored_meta.open) { meta = mirrored_meta; have_meta = true; }
    } else {
        if (read_server_meta(meta, false) && meta.open) have_meta = true;
    }

    if (have_meta) {
        copy_utf8_clamped(meta.mode, out.mode, sizeof(out.mode));
        copy_utf8_clamped(meta.subdir, out.subdir, sizeof(out.subdir));
        out.entity_handle = meta.entity_handle;
        copy_utf8_clamped(meta.entity_name, out.entity_name, sizeof(out.entity_name));
    } else {
        // Fallback mode from client m_HackFlags if server metadata has not arrived yet.
        const char* fallback = (out.hack_flags & 1u) ? "continue" : (out.hack_flags & 2u) ? "keypad" : "";
        copy_utf8_clamped(fallback, out.mode, sizeof(out.mode));
    }
    return true;
}

bool set_terminal_input(const char* utf8, int caret) {
    if (split_role() == split_world) {
        if (!split_linked() || !has_mirrored_client_term || !mirrored_client_term.open) return false;
        if (!mirrored_client_term.awaiting_input || (mirrored_client_term.hack_flags & 5u) != 0) return false;
        std::string ansi;
        int clamped_caret = 0;
        if (!terminal_sanitize_input(utf8 ? utf8 : "", mirrored_client_term.max_input,
                                     (mirrored_client_term.hack_flags & 2u) != 0, caret, ansi, clamped_caret))
            return false;
        LinkWriter w;
        w.u8(term_ui_op_set_input);
        w.str(utf8 ? utf8 : "");
        w.i32(caret);
        return split_bridge_send("terminal_ui", w);
    }
    unsigned char* ent = active_client_terminal();
    if (!ent) return false;
    BLSE_TerminalState st = {};
    st.struct_size = sizeof(st);
    if (!read_client_fields(ent, st)) return false;
    // Refuse line editing when not awaiting input, on "press enter to continue" (bit 0), or single-key mode (bit 2).
    if (!st.awaiting_input || (st.hack_flags & 5u) != 0) return false;
    std::string ansi;
    int clamped_caret = 0;
    if (!terminal_sanitize_input(utf8 ? utf8 : "", st.max_input, (st.hack_flags & 2u) != 0, caret, ansi, clamped_caret))
        return false;
    return write_client_input_raw(ent, ansi, clamped_caret);
}

bool read_terminal_screen(std::vector<std::string>& lines) {
    lines.clear();
    if (split_role() == split_world) {
        if (!split_linked() || !has_mirrored_client_term || !mirrored_client_term.open) return false;
        lines = mirrored_client_screen;
        return true;
    }
    const unsigned char* ent = active_client_terminal();
    if (!ent) return false;
    std::uint16_t cells[term_max_rows * term_max_cols];
    int cols = 0, rows = 0;
    if (!read_client_screen_raw(ent, cells, cols, rows)) return false;
    lines = terminal_decode_screen(cells, cols, rows);
    return true;
}

bool read_terminal_commands(std::vector<TerminalCommand>& out) {
    out.clear();
    if (split_role() == split_world) {
        ServerTerminalMeta meta;
        if (!read_server_meta(meta) || !meta.open) return false;
        out = std::move(meta.commands);
        return true;
    }
    if (!active_client_terminal()) return false;
    if (split_role() == split_screen && split_linked()) {
        if (!has_mirrored_meta || !mirrored_meta.open) return true; // open, awaiting first meta frame
        out = mirrored_meta.commands;
        return true;
    }
    ServerTerminalMeta meta;
    if (!read_server_meta(meta) || !meta.open) return true; // client open even if server metadata unavailable
    out = std::move(meta.commands);
    return true;
}

#ifdef BLSE_OFFLINE_TESTS
void terminal_test_bind_client(void* fake_terminal) {
    test_client_terminal = fake_terminal;
}

void terminal_test_reset() {
    test_client_terminal = nullptr;
    terminal_engine_restart();
}

void terminal_test_send_meta(bool open, std::uint32_t handle, const char* entity_name, const char* mode,
                             const char* subdir, const std::vector<TerminalCommand>& cmds) {
    wire_split_bridge();
    ServerTerminalMeta m;
    m.open = open;
    m.entity_handle = handle;
    m.entity_name = entity_name ? entity_name : "";
    m.mode = mode ? mode : "";
    m.subdir = subdir ? subdir : "";
    m.commands = cmds;
    send_meta_over_link(m);
}
#endif
} // namespace blse
