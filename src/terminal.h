#ifndef BLSE_TERMINAL_H
#define BLSE_TERMINAL_H
// In-game computer terminals and keypads (0.8).
//
// VTMB's computer terminals are 3D world entities (C_BaseTerminal in client.dll, CBaseTerminal /
// CPropHacking / CPropKeypad in vampire.dll) rendered onto a 512x512 procedural texture
// (CTextConsoleRegenerator), not VGUI2 panels.
//
// Addresses (Unofficial Patch / standard build):
//   client.dll (base 0x10000000):
//     ClientModeShared::KeyInput  rva 0xd4310  (local player global at +0x8 -> rva 0x4a0d50;
//                                             terminal lookup at +0x90 -> rva 0xd43a0:
//                                             m_Local.m_idxInteractiveUseEntity at player +0x16b8,
//                                             g_pClientEntityList global rva 0x2b8e9c,
//                                             CClientEntityList::GetBaseEntity rva 0xd0cf0)
//     C_BaseTerminal vtable       rva 0x2334ac (slot 25 KeyEvent rva 0xc7090; WM_CHAR rva 0xc6d50;
//                                             PutChar rva 0xc8060; StartInput rva 0xc82e0)
//     C_BaseTerminal fields:
//       +0x7a8 (1960) uint8_t  m_bDirty            (set to 1 to regenerate monitor texture)
//       +0x7ac (1964) int32_t  m_nScreenColumns    (default 36, row stride always 36 cells / 72 B)
//       +0x7b0 (1968) int32_t  m_nScreenRows       (default 24, max 24)
//       +0x7b4 (1972) uint16_t m_Screen[24][36]    (0x6c0 bytes; cell encoding as in PutChar)
//       +0xe74 (3700) uint8_t  m_TextAttr          (0x80 normal, 0x00 inverted/highlight)
//       +0xe78 (3704) int32_t  m_nCursorCol
//       +0xe7c (3708) int32_t  m_nCursorRow
//       +0xe80 (3712) int32_t  m_nLeftMargin
//       +0xe84 (3716) int32_t  m_nRightMargin
//       +0xe88 (3720) uint8_t  m_bAwaitingInput
//       +0xe8c (3724) int32_t  m_nPromptStartCol
//       +0xe90 (3728) uint16_t m_SavedPromptRow[36] (0x48 bytes saved before user input)
//       +0xed8 (3800) char     m_InputBuffer[36]    (NUL-terminated ANSI, max 35 chars)
//       +0xf04 (3844) uint8_t  m_bInUse
//       +0xf0d (3853) uint8_t  m_bAllowDirKeys
//       +0xf10 (3856) int32_t  m_HackFlags          (1=continue, 2=digits, 4=single_key, 8=sound)
//       +0xf14 (3860) int32_t  m_nMaxInput          (0 = unlimited up to row width)
//
//   vampire.dll (base 0x10000000):
//     hackcmd                     rva 0xdac20   (CBasePlayer +0x1040 = EHANDLE m_hTerminal)
//     get_terminal_string         rva 0x219400  (__stdcall const char*(unsigned), "Hacking_Strings")
//     CPropHacking::CheckDep      rva 0x21bec0  (__thiscall bool(const char*))
//     CBaseTerminal fields: +2061 (0x80d) m_bInUse, +2076 (0x81c) m_HackFlags, +2092 (0x82c) m_szHackGuess[16]
//     CPropHacking fields:  +2464 m_SubDirs (212 B each), +2476 subdir count,
//                           +2484 m_Functions (692 B each), +2496 func count,
//                           +2524 m_nCurrentSubDir (-1 menu, -2 email, >=0 subdir),
//                           +2528 m_nPasswordTarget (-1 none), +2548 m_nCurrentEmail (-1 list),
//                           +2552 m_VisibleEmails base, +2564 visible email count,
//                           +2572 m_nEmailPage, +2580 m_Emails (704 B each), +2592 email count.
//
// Zero inline hooks are placed on client.dll or vampire.dll: compatible with UP 12.0's
// Fix Terminals Quit, Terminal Emails, Window Focus Fix, Swap Terminals Menu and [Terminals Font].
#include "blse_api.h"
#include <cstdint>
#include <string>
#include <vector>

namespace blse {

struct TerminalCommand {
    std::string command; // exact string typed by the player (UTF-8)
    std::string kind;    // "builtin", "subdir", "function", "email"
    std::string label;   // human description or email subject (UTF-8; "" for builtins)
};

// Pure helpers (exposed for offline unit tests).
unsigned char terminal_decode_cell(std::uint16_t cell);
std::uint16_t terminal_encode_cell(unsigned char ch, std::uint8_t attr);
std::vector<std::string> terminal_decode_screen(const std::uint16_t* cells, int cols, int rows);
int terminal_max_input_for(int cols, int right_margin, int prompt_col, int max_input_field);
bool terminal_sanitize_input(const char* utf8, int max_chars, bool digits_only, int caret_in, std::string& ansi_out, int& caret_out);
std::string terminal_format_commands(const std::vector<TerminalCommand>& cmds);

// Lifecycle.
void init_terminal(void (*log)(const char*));
void terminal_tick();           // window / single process: painted frames (syncs "terminal" screen)
void terminal_world_tick();     // world process: pushes server terminal metadata to window process
void terminal_sync_open();      // synchronous check before key dispatch so first key sees "terminal"
void terminal_level_shutdown(); // closes "terminal" screen and drops mirrored metadata
void terminal_engine_restart(); // forgets client.dll / vampire.dll addresses

// Window / single-process queries and actions.
bool terminal_open();
bool read_terminal_state(BLSE_TerminalState& out);
bool set_terminal_input(const char* utf8, int caret = -1);
bool read_terminal_screen(std::vector<std::string>& lines);
bool read_terminal_commands(std::vector<TerminalCommand>& out);

#ifdef BLSE_OFFLINE_TESTS
// Offline tests: bind a fake C_BaseTerminal object buffer (at least 3872 bytes; null restores).
void terminal_test_bind_client(void* fake_terminal);
// Offline tests: inject/inspect split-bridge terminal metadata directly.
void terminal_test_reset();
void terminal_test_send_meta(bool open, std::uint32_t handle, const char* entity_name, const char* mode,
                             const char* subdir, const std::vector<TerminalCommand>& cmds);
#endif
}
#endif
