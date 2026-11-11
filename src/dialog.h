#ifndef BLSE_DIALOG_H
#define BLSE_DIALOG_H
// Dialogue events. Bloodlines runs conversations in CDialog (vampire.dll), driven by the .dlg
// files: each line has a number, the NPC's or the player's text, and Python conditions and
// actions. BLSE detours two of its methods (build-specific, entry bytes checked):
//   CDialog::process_npc_line -> blse.dialog_line   (the NPC is about to say a line)
//   CDialog::Pick(int choice) -> blse.dialog_choice (the player picked a reply)
// and, for dialogue control, CDialog::get_pc_responses and CDialog::process_pc_line.
//
// CDialog layout (analyzed build): +0 EHANDLE of the NPC, +8 the loaded dialogue file (its name
// in the first 260 bytes, its line count at +0x104, its lines at +0x10c: 0x34-byte entries, one
// 4-byte field per .dlg column: number, male text, female text, next line, condition, action, ...),
// +0x2830 the current/next line number, +0x2834 the number of replies shown, +0x2838 + 4*i the
// line number of reply i, +0x2848 + 0x228*i reply i's condition and action strings.
#include "message_bus.h"
#include "dialog_control.h"
#include <windows.h>
#include <string>
namespace blse {
struct DialogResult { bool installed; const char* reason; };
// Also installs dialogue control (hiding replies, replacing texts; dialog_control.h) when possible.
DialogResult install_dialog(HMODULE vampire_dll, const char* build_profile, MessageBus& bus, DialogControl& control,
                            DWORD main_thread, void (*log)(const char*));

// Exposed for tests: the fields of a CDialog, read with faults contained.
struct DialogView {
    std::string file;      // e.g. "dlg/santamonica/therese.dlg" (as stored by the game)
    int line = -1;         // +0x2830
    int replies = 0;       // +0x2834
};
bool read_dialog(const void* dialog, DialogView& out);
// Reply `index` (0-based): its line number.
bool read_reply(const void* dialog, int index, int& line);
// The texts of `line` in the loaded dialogue file (as written for a male / a female player).
bool read_line_text(const void* dialog, int line, std::string& male, std::string& female);
}
#endif
