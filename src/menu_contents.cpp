#include "scene_view.h"
#include "main_menu_press.h"
#include "menu_contents.h"
#include "menu_sounds.h"
#include "camera_sound.h"
#include "module_check.h"
#include "translations.h"
#include "menus.h"
#include "blse_api.h"
#include "input.h"
#include "hud_overlay.h"
#include "patch_registry.h"
#include "python_module.h"
#include "split_bridge.h"
#include "split_link.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
namespace blse {
namespace {
constexpr std::size_t vp_child_count = 4, vp_children = 0xc, vp_client = 0x1c, vp_pos = 0x20, vp_size = 0x24, vp_visible = 0x42;
constexpr std::size_t panel_vpanel = 4, panel_scheme = 8, panel_name = 0x2c, label_text_image = 0x5c, text_image_text = 0x1c;
constexpr std::size_t entry_length = 0x58, entry_data = 0x60, image_field = 0x58, image_name = 0x5c;
constexpr int slot_set_pos = 2, slot_set_size = 4, slot_set_visible = 13;
constexpr int slot_deleting_destructor = 20, slot_on_command = 78, slot_set_text = 107, slot_set_image = 107, slot_do_click = 147;
constexpr int slot_get_scheme = 4, slot_get_image = 1; // VGUI_Scheme004, IScheme
constexpr int max_panels = 2048, max_depth = 16, max_children = 1024;
const char* const panel_type = ".?AVPanel@vgui2@@";
const char* const label_type = ".?AVLabel@vgui2@@";
const char* const button_type = ".?AVButton@vgui2@@";
const char* const entry_type = ".?AVTextEntry@vgui2@@";
const char* const image_type = ".?AVImagePanel@vgui2@@";
// VPanelWrapper::SetPos / SetSize: forward (x, y) to VPanel +0x20 / +0x28.
const unsigned char code_set_pos[19] = {0x8B, 0x54, 0x24, 0x0C, 0x8B, 0x4C, 0x24, 0x04, 0x52, 0x8B, 0x54, 0x24, 0x0C, 0x8B, 0x01, 0x52, 0xFF, 0x50, 0x20};
const unsigned char code_set_size[19] = {0x8B, 0x54, 0x24, 0x0C, 0x8B, 0x4C, 0x24, 0x04, 0x52, 0x8B, 0x54, 0x24, 0x0C, 0x8B, 0x01, 0x52, 0xFF, 0x50, 0x28};
// The same code in client.dll and GameUI.dll:
// Label::SetText(const wchar_t*): mov edx,[esp+4]; push esi; mov esi,ecx; push edx; mov ecx,[esi+5Ch]; mov eax,[ecx]; call [eax+68h]
const unsigned char code_label_set_text[16] = {0x8B, 0x54, 0x24, 0x04, 0x56, 0x8B, 0xF1, 0x52, 0x8B, 0x4E, 0x5C, 0x8B, 0x01, 0xFF, 0x50, 0x68};
// TextEntry::SetText(const char*): sub esp,0Ch; push ebx; mov ebx,[esp+14h]; push ebp; push esi; push edi; mov esi,ecx; mov edi,ebx; or ecx,-1
const unsigned char code_entry_set_text[18] = {0x83, 0xEC, 0x0C, 0x53, 0x8B, 0x5C, 0x24, 0x14, 0x55, 0x56, 0x57, 0x8B, 0xF1, 0x8B, 0xFB, 0x83, 0xC9, 0xFF};
// ImagePanel::SetImage(IImage*): push ecx; push esi; mov esi,ecx; mov ecx,[esp+0Ch]; test ecx,ecx; mov [esi+58h],ecx
const unsigned char code_set_image[13] = {0x51, 0x56, 0x8B, 0xF1, 0x8B, 0x4C, 0x24, 0x0C, 0x85, 0xC9, 0x89, 0x4E, 0x58};
// Button::DoClick(): push esi; mov esi,ecx; push 1; mov eax,[esi]; call [eax+23Ch] (SetSelected)
const unsigned char code_do_click[13] = {0x56, 0x8B, 0xF1, 0x6A, 0x01, 0x8B, 0x06, 0xFF, 0x90, 0x3C, 0x02, 0x00, 0x00};
// 0.8: the main menu's and Esc menu's buttons (CVMenuButton) do not use the action signal DoClick fires:
// their OnMousePressed (slot 87) tells the menu which button it is:
//   push esi; mov esi,ecx; mov ecx,[menu]; mov eax,[esi+0F0h]; push eax; call menu_press (thiscall, ret 4)
// menu_press(id) checks the menu can act, runs the button's action and plays the click sound.
constexpr int slot_on_mouse_pressed = 87;
const unsigned char code_menu_button_a[5] = {0x56, 0x8B, 0xF1, 0x8B, 0x0D};                         // + menu global
const unsigned char code_menu_button_b[8] = {0x8B, 0x86, 0xF0, 0x00, 0x00, 0x00, 0x50, 0xE8};       // + rel32
constexpr std::uint32_t rva_menu_press = 0x675e0, rva_menu_global = 0x3ef0b4;
const unsigned char code_menu_press[4] = {0x56, 0x8B, 0xF1, 0xE8};                                  // push esi; mov esi,ecx; call
// vgui2.dll CSchemeManager::GetIScheme(HScheme): this + 4 + scheme * 0x154
const unsigned char code_get_scheme[21] = {0x8B, 0x54, 0x24, 0x04, 0x8B, 0xC2, 0xC1, 0xE0, 0x04, 0x03, 0xC2, 0x8D, 0x04, 0x80, 0x8D, 0x44, 0x81, 0x04, 0xC2, 0x04, 0x00};
// CScheme::GetImage(name): mov eax,fs:[0]; push -1; push <handler>
const unsigned char code_get_image[9] = {0x64, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x6A, 0xFF, 0x68};
// client.dll (creating labels): operator new (jmp malloc), Label::Label(parent, name, text) (ret 0Ch), Label's vtable.
constexpr std::uint32_t rva_operator_new = 0x1ac650, rva_label_ctor = 0x1b1fc0, rva_label_vtable = 0x250484;
constexpr std::size_t label_size = 0xb8;
// The same opening for Label::Label(parent, name, text) and ImagePanel::ImagePanel(parent, name).
const unsigned char code_label_ctor[16] = {0x8B, 0x44, 0x24, 0x08, 0x56, 0x8B, 0xF1, 0x8B, 0x4C, 0x24, 0x08, 0x50, 0x51, 0x8B, 0xCE, 0xE8};
// b0.5.32: Button::Button(parent, name, text) (0x101b3630, ret 0Ch, 0xf0 bytes as MessageBox allocates),
// ImagePanel::ImagePanel(parent, name) (0x101c5920, ret 8, 0x60 bytes).
constexpr std::uint32_t rva_button_ctor = 0x1b3630, rva_button_vtable = 0x2506b4, rva_image_ctor = 0x1c5920, rva_image_vtable = 0x253e4c;
constexpr std::size_t button_size = 0xf0, image_size = 0x60;
// The vtables' lengths (entries pointing into client.dll's code before the next class's RTTI locator).
constexpr int label_slots = 138, image_slots = 109, button_slots = 166;
constexpr int slot_fire_action = 150; // DoClick calls slot 150 between SetSelected(1) and (0)
const unsigned char code_button_ctor[16] = {0x8B, 0x44, 0x24, 0x0C, 0x8B, 0x54, 0x24, 0x04, 0x56, 0x8B, 0xF1, 0x8B, 0x4C, 0x24, 0x0C, 0x50};
// A button's command: the KeyValues at +0xc4 (Button::SetCommand makes KeyValues("Command", "command",
// text)); KeyValues slot 11 is GetString(key, default) (ImagePanel::ApplySettings reads "image" with it).
constexpr std::size_t button_action = 0xc4;
constexpr int slot_get_string = 11;
const unsigned char code_get_string[14] = {0x83, 0xEC, 0x40, 0x53, 0x8B, 0x5C, 0x24, 0x48, 0x56, 0x8B, 0xF1, 0x57, 0x6A, 0x00};
const char* const keyvalues_type = ".?AVKeyValues@vgui2@@";
// b0.5.36: mods' own windows and text fields.
// Frame::Frame(parent, name, show_taskbar_icon) (0x101b71e0, ret 0Ch; Source's Frame makes itself a
// popup: a top-level window that takes the mouse and keyboard while shown); MessageBox's own fields
// start at +0xe4, so a Frame is 0xe4 bytes. Slot 118 SetTitle(const char*, bool surface_title) (ret 8;
// it creates the title's TextImage and sets its text).
// TextEntry::TextEntry(parent, name) (0x101acaa0, ret 8, 0x128 bytes as the character screen allocates
// it). Slot 138 SetMultiline(bool): byte +0xb1, which InsertChar tests before dropping '\n'.
// Button slots 138 SetArmed(bool) (+0xb8, the highlight under the pointer) and 141 ForceDepressed(bool)
// (+0xbb), in Source's order: SetArmed, IsArmed, IsDepressed, ForceDepressed, RecalculateDepressedState,
// SetSelected (143, which DoClick calls).
constexpr std::uint32_t rva_frame_ctor = 0x1b71e0, rva_frame_vtable = 0x25174c, rva_entry_ctor = 0x1acaa0, rva_entry_vtable = 0x24ff0c;
constexpr std::size_t frame_size = 0x100, entry_size = 0x128;
constexpr int frame_slots = 145, entry_slots = 173;
constexpr int slot_set_title = 118, slot_set_multiline = 138, slot_catch_enter = 141, slot_set_armed = 138, slot_force_depressed = 141;
const char* const frame_type = ".?AVFrame@vgui2@@";
// The common opening of both constructors, then the call to their base's (relative, so per class).
const unsigned char code_frame_ctor[23] = {0x8B, 0x44, 0x24, 0x08, 0x53, 0x55, 0x56, 0x8B, 0xF1, 0x8B, 0x4C, 0x24,
                                           0x10, 0x57, 0x50, 0x51, 0x8B, 0xCE, 0xE8, 0x69, 0xD4, 0xFF, 0xFF};
const unsigned char code_entry_ctor[23] = {0x8B, 0x44, 0x24, 0x08, 0x53, 0x55, 0x56, 0x8B, 0xF1, 0x8B, 0x4C, 0x24,
                                           0x10, 0x57, 0x50, 0x51, 0x8B, 0xCE, 0xE8, 0x79, 0xCA, 0xFF, 0xFF};
// push ebx; push esi; mov esi,ecx; push edi; mov eax,[esi+88h]; test eax,eax; jne; push 38h
const unsigned char code_set_title[16] = {0x53, 0x56, 0x8B, 0xF1, 0x57, 0x8B, 0x86, 0x88, 0x00, 0x00, 0x00, 0x85, 0xC0, 0x75, 0x2B, 0x6A};
// mov al,[esp+4]; mov [ecx+0B1h],al; ret 4
const unsigned char code_set_multiline[13] = {0x8A, 0x44, 0x24, 0x04, 0x88, 0x81, 0xB1, 0x00, 0x00, 0x00, 0xC2, 0x04, 0x00};
// TextEntry slot 141 SetCatchEnterKey(bool): byte +0xf4. Enter inserts a line break only when both are
// set (OnKeyCodeTyped 0x101af67c: multiline && catch -> InsertChar of a line break); without it,
// Enter does nothing.
const unsigned char code_catch_enter[13] = {0x8A, 0x44, 0x24, 0x04, 0x88, 0x81, 0xF4, 0x00, 0x00, 0x00, 0xC2, 0x04, 0x00};
// mov al,[esp+4]; push esi; mov esi,ecx; cmp [esi+0B8h / 0BBh],al; je
const unsigned char code_set_armed[14] = {0x8A, 0x44, 0x24, 0x04, 0x56, 0x8B, 0xF1, 0x38, 0x86, 0xB8, 0x00, 0x00, 0x00, 0x74};
const unsigned char code_force_depressed[14] = {0x8A, 0x44, 0x24, 0x04, 0x56, 0x8B, 0xF1, 0x38, 0x86, 0xBB, 0x00, 0x00, 0x00, 0x74};

typedef void (__fastcall* SetVisibleFn)(void*, void*, unsigned, bool);
typedef void (__fastcall* SetPairFn)(void*, void*, unsigned, int, int);
typedef void (__fastcall* SetWideFn)(void*, void*, const wchar_t*);
typedef void (__fastcall* SetNarrowFn)(void*, void*, const char*);
typedef void (__fastcall* VoidFn)(void*, void*);
typedef void (__fastcall* PointerFn)(void*, void*, void*);
typedef void* (__fastcall* SchemeFn)(void*, void*, int);
typedef void* (__fastcall* ImageFn)(void*, void*, const char*);
typedef void* (__fastcall* DeleteFn)(void*, void*, unsigned);
typedef void* (__cdecl* NewFn)(std::size_t);
typedef void* (__fastcall* LabelCtorFn)(void*, void*, void* parent, const char* name, const char* text);
typedef void* (__fastcall* ImageCtorFn)(void*, void*, void* parent, const char* name);
typedef const char* (__fastcall* GetStringFn)(void*, void*, const char* key, const char* fallback);
typedef void* (__cdecl* CreateInterfaceFn)(const char*, int*);

struct Raw {
    int child_count;
    const unsigned* children;
    void* object;
    short x, y, w, h;
    bool visible;
};
// No C++ objects in these (SEH).
bool read_vpanel(unsigned vpanel, Raw& r) {
    __try {
        const auto* p = reinterpret_cast<const unsigned char*>(static_cast<std::uintptr_t>(vpanel));
        r.child_count = *reinterpret_cast<const int*>(p + vp_child_count);
        r.children = *reinterpret_cast<const unsigned* const*>(p + vp_children);
        r.object = *reinterpret_cast<void* const*>(p + vp_client);
        r.x = *reinterpret_cast<const short*>(p + vp_pos);
        r.y = *reinterpret_cast<const short*>(p + vp_pos + 2);
        r.w = *reinterpret_cast<const short*>(p + vp_size);
        r.h = *reinterpret_cast<const short*>(p + vp_size + 2);
        r.visible = *(p + vp_visible) != 0;
        if (r.child_count < 0 || r.child_count > max_children || (r.child_count && !r.children)) r.child_count = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
unsigned child_at(const unsigned* children, int i) {
    __try { return children[i]; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// A char* field of an object, up to 127 characters ("" if unreadable or null).
void read_string_field(const void* object, std::size_t offset, char (&out)[128]) {
    out[0] = 0;
    if (!object) return;
    __try {
        const char* s = *reinterpret_cast<const char* const*>(static_cast<const unsigned char*>(object) + offset);
        std::size_t i = 0;
        for (; s && i + 1 < sizeof(out) && s[i]; ++i) out[i] = s[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}
void read_name(const void* object, char (&out)[128]) { read_string_field(object, panel_name, out); }
// The label's text (wide), up to 1023 characters.
void read_label_text(const void* object, wchar_t (&out)[1024]) {
    out[0] = 0;
    __try {
        const unsigned char* image = *reinterpret_cast<const unsigned char* const*>(static_cast<const unsigned char*>(object) + label_text_image);
        if (!image) return;
        const wchar_t* s = *reinterpret_cast<const wchar_t* const*>(image + text_image_text);
        std::size_t i = 0;
        for (; s && i + 1 < 1024 && s[i]; ++i) out[i] = s[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}
// vgui2::Frame::_title (TextImage* at +0x88, text at +0x1C), up to 1023 characters.
void read_frame_title_text(const void* object, wchar_t (&out)[1024]) {
    out[0] = 0;
    __try {
        const unsigned char* image = *reinterpret_cast<const unsigned char* const*>(static_cast<const unsigned char*>(object) + 0x88);
        if (!image) return;
        const wchar_t* s = *reinterpret_cast<const wchar_t* const*>(image + text_image_text);
        std::size_t i = 0;
        for (; s && i + 1 < 1024 && s[i]; ++i) out[i] = s[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}
bool write_frame_title_color(void* object, std::uint32_t col) {
    __try {
        auto* p = static_cast<unsigned char*>(object);
        *reinterpret_cast<std::uint32_t*>(p + 0x80) = col; // _titleFgColor
        *reinterpret_cast<std::uint32_t*>(p + 0x84) = col; // _titleDimFgColor
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// A text entry's text (8-bit, kept as a length and a buffer without a terminator), up to 1023 characters.
void read_entry_text(const void* object, char (&out)[1024]) {
    out[0] = 0;
    __try {
        const auto* p = static_cast<const unsigned char*>(object);
        int n = *reinterpret_cast<const int*>(p + entry_length);
        const char* s = *reinterpret_cast<const char* const*>(p + entry_data);
        if (!s || n <= 0) return;
        if (n > 1023) n = 1023;
        std::memcpy(out, s, static_cast<std::size_t>(n));
        out[n] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}
bool code_is(const void* code, const unsigned char* expected, std::size_t size) {
    __try { return code && std::memcmp(code, expected, size) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The same, or another mod's hook at its start: a 5-byte jump, then the expected code again. Only for
// functions that are called (the mod wants to see the call) and whose first 5 bytes are whole instructions.
bool code_or_hooked(const void* code, const unsigned char* expected, std::size_t size) {
    static const unsigned char jump = 0xE9;
    if (code_is(code, expected, size)) return true;
    return size > 5 && code_is(code, &jump, 1) && code_is(static_cast<const unsigned char*>(code) + 5, expected + 5, size - 5);
}
void* slot_of(const void* object, int slot) {
    __try { return (*static_cast<void* const* const*>(object))[slot]; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void* pointer_at(const void* object, std::size_t offset) {
    __try { return *reinterpret_cast<void* const*>(static_cast<const unsigned char*>(object) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
int int_at(const void* object, std::size_t offset) {
    __try { return *reinterpret_cast<const int*>(static_cast<const unsigned char*>(object) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
// Both addresses inside one loaded module (a jump computed from game code stays in its DLL).
bool same_module(const void* a, const void* b) {
    HMODULE ma = nullptr, mb = nullptr;
    const DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    return GetModuleHandleExA(flags, static_cast<LPCSTR>(a), &ma) && GetModuleHandleExA(flags, static_cast<LPCSTR>(b), &mb) &&
           ma == mb;
}
bool call_set_visible(void* fn, void* iface, unsigned vpanel, bool state) {
    __try { reinterpret_cast<SetVisibleFn>(fn)(iface, nullptr, vpanel, state); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_pair(void* fn, void* iface, unsigned vpanel, int a, int b) {
    __try { reinterpret_cast<SetPairFn>(fn)(iface, nullptr, vpanel, a, b); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_wide(void* fn, void* object, const wchar_t* text) {
    __try { reinterpret_cast<SetWideFn>(fn)(object, nullptr, text); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_narrow(void* fn, void* object, const char* text) {
    __try { reinterpret_cast<SetNarrowFn>(fn)(object, nullptr, text); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_void(void* fn, void* object) {
    __try { reinterpret_cast<VoidFn>(fn)(object, nullptr); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_pointer(void* fn, void* object, void* argument) {
    __try { reinterpret_cast<PointerFn>(fn)(object, nullptr, argument); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void* call_scheme(void* fn, void* manager, int scheme) {
    __try { return reinterpret_cast<SchemeFn>(fn)(manager, nullptr, scheme); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void* call_image(void* fn, void* scheme, const char* name) {
    __try { return reinterpret_cast<ImageFn>(fn)(scheme, nullptr, name); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void* call_new(void* fn, std::size_t size) {
    __try { return reinterpret_cast<NewFn>(fn)(size); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void* call_label_ctor(void* fn, void* memory, void* parent, const char* name, const char* text) {
    __try { return reinterpret_cast<LabelCtorFn>(fn)(memory, nullptr, parent, name, text); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
void* call_image_ctor(void* fn, void* memory, void* parent, const char* name) {
    __try { return reinterpret_cast<ImageCtorFn>(fn)(memory, nullptr, parent, name); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
// The command a button sends ("" if none), up to 127 characters.
void read_command(void* fn, void* keyvalues, char (&out)[128]) {
    out[0] = 0;
    __try {
        const char* s = reinterpret_cast<GetStringFn>(fn)(keyvalues, nullptr, "command", "");
        std::size_t i = 0;
        for (; s && i + 1 < sizeof(out) && s[i]; ++i) out[i] = s[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}
bool set_vtable(void* object, void* vtable) {
    __try { *static_cast<void**>(object) = vtable; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool copy_slots(const void* from, void** to, int count) {
    __try { std::memcpy(to, from, sizeof(void*) * count); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_delete(void* fn, void* object) {
    __try { reinterpret_cast<DeleteFn>(fn)(object, nullptr, 1); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

std::string utf8(const wchar_t* w) {
    if (!w || !*w) return std::string();
    char out[4096];
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, sizeof(out), nullptr, nullptr);
    return n > 0 ? std::string(out) : std::string();
}
// The game's 8-bit text (the system code page) as UTF-8, and back.
std::string ansi_to_utf8(const char* s) {
    wchar_t wide[1024];
    if (!s || !*s || !MultiByteToWideChar(CP_ACP, 0, s, -1, wide, 1024)) return s ? std::string(s) : std::string();
    return utf8(wide);
}
bool to_wide(const char* text, wchar_t (&wide)[1024]) {
    wide[0] = 0;
    if (!text || !*text) return true;
    return MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, 1024) || MultiByteToWideChar(CP_ACP, 0, text, -1, wide, 1024);
}

// Panel kinds, looked up through RTTI once per vtable.
enum Kind { kind_other, kind_panel, kind_label, kind_button, kind_entry, kind_image };
struct KnownKind { const void* vtable; Kind kind; };
KnownKind kinds[256];
int kind_count = 0;
Kind kind_of(const void* object) {
    if (!object) return kind_other;
    const void* vtable = pointer_at(object, 0);
    for (int i = 0; i < kind_count; ++i) if (kinds[i].vtable == vtable) return kinds[i].kind;
    Kind k = kind_other;
    if (rtti_derives_from(object, button_type)) k = kind_button;
    else if (rtti_derives_from(object, label_type)) k = kind_label;
    else if (rtti_derives_from(object, entry_type)) k = kind_entry;
    else if (rtti_derives_from(object, image_type)) k = kind_image;
    else if (rtti_derives_from(object, panel_type)) k = kind_panel;
    if (vtable && kind_count < 256) kinds[kind_count++] = {vtable, k};
    return k;
}
const char* kind_name(Kind k) {
    switch (k) {
    case kind_label: return "label";
    case kind_button: return "button";
    case kind_entry: return "text_entry";
    case kind_image: return "image";
    case kind_panel: return "panel";
    default: return "";
    }
}

// Images set by BLSE: ImagePanel keeps a name only for images from its .res settings. The name is
// believed only while the panel still shows the image BLSE gave it (the panel may be gone and its
// memory reused).
struct SetImage { const void* object; void* picture; std::string name; };
std::vector<SetImage>& set_images() { static std::vector<SetImage> v; return v; }
// Panels BLSE created, with their owners, where they were added, and the vtable they must still have
// (checked before each use: the screen may have been destroyed with them).
struct Added {
    void* object; Owner owner; const void* vtable; std::string screen, path;
    bool armed = false, pressed = false; // buttons: lit and pressed by BLSE (b0.5.36)
    bool own_clicks = false;             // buttons: VGUI delivers their clicks (they light up by themselves)
    std::wstring hint;                   // text fields: shown faintly while empty (b0.5.37)
    std::string value;                   // b0.5.46 controls: the value last seen (changes are reported)
};
std::vector<Added>& added() { static std::vector<Added> v; return v; }

// Panels BLSE creates get their own copy of their class's vtable (the RTTI locator first): no other
// object can have it, so a panel destroyed with its screen, whose memory went to another panel of the
// same class, is never taken for one of BLSE's. In the buttons' copy, slot 150 (the action DoClick
// fires) publishes blse.menu_button instead; the game's own panels are untouched.
void* label_vtable[1 + label_slots] = {};
void* image_vtable[1 + image_slots] = {};
void* button_vtable[1 + button_slots] = {};
void* entry_vtable[1 + entry_slots] = {};
void* frame_vtable[1 + frame_slots] = {};
bool fired_since_press = false; // a button BLSE added got the last click itself
std::vector<void*> pending_clicks; // clicks VGUI delivered, published at the next menu_tick

// Mods' own windows (b0.5.36): game Frames, each addressed by its name like a game screen.
struct Window { std::string name; Owner owner; void* object; bool shown; };
std::vector<Window>& windows() { static std::vector<Window> v; return v; }
bool window_alive(const Window& w) {
    if (pointer_at(w.object, 0) != &frame_vtable[1]) return false;
    void* vpanel = pointer_at(w.object, panel_vpanel);
    return vpanel && pointer_at(vpanel, vp_client) == w.object;
}
unsigned window_vpanel(const Window& w) {
    return static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(pointer_at(w.object, panel_vpanel)));
}
Window* window_named(const char* name) {
    if (!name) return nullptr;
    for (auto& w : windows()) if (!_stricmp(w.name.c_str(), name) && window_alive(w)) return &w;
    return nullptr;
}
// A screen's panel: a mod's window of that name, else the open game screen.
unsigned screen_root(const char* screen) {
    if (const Window* w = window_named(screen)) return window_vpanel(*w);
    return open_screen_panel(screen);
}
bool alive(const Added& a);
void publish_click(void* self) {
    MessageBus* bus = menu_bus();
    if (!bus || !on_menu_thread()) return;
    // One click is one event, whichever way it was noticed (b0.5.37: buttons in mods' windows were
    // reported twice, 15 ms apart).
    static void* last_object = nullptr;
    static DWORD last_tick = 0;
    const DWORD now = GetTickCount();
    if (self == last_object && now - last_tick < 250) return;
    last_object = self;
    last_tick = now;
    try {
        for (auto& a : added()) {
            if (a.object != self || !alive(a)) continue;
            std::string payload = a.screen;
            payload.push_back('\0');
            payload += a.path;
            bus->publish(BLSE_MSG_MENU_BUTTON, payload.data(), payload.size());
            return;
        }
    } catch (...) {}
}
// Menu sounds (C33; the section at the end of this file).
void button_event(void* self, ButtonEvent e);
void add_sound_slots(void** slots, void* const* original);
void __fastcall on_button_fire(void* self, void*) {
    button_event(self, ButtonEvent::click); // first: a subscriber to the click may remove the button
    fired_since_press = true;
    try {
        for (auto& a : added()) if (a.object == self) a.own_clicks = true;
        pending_clicks.push_back(self);
    } catch (...) {}
}
// Copies the class's vtable once and checks that the copy is that class's (by its RTTI).
bool prepare_vtable(const unsigned char* base, std::uint32_t rva, void** to, int slots, const char* type) {
    void* const* original = reinterpret_cast<void* const*>(base + rva);
    // Copied once; again if client.dll came back elsewhere after an engine restart.
    if (to[1] && to[1] == pointer_at(original, 0)) return true;
    void* probe = &to[1]; // an "object" whose vtable is the copy
    if (!copy_slots(original - 1, to, 1 + slots) || !rtti_derives_from(&probe, type)) {
        to[1] = nullptr;
        return false;
    }
    return true;
}
// Text fields BLSE adds (b0.5.37): TextEntry draws its text and caret in PaintBackground (slot 97);
// its Paint (slot 98) is Panel's empty one (a lone ret). In BLSE's copy, Paint draws the hint while
// the field is empty.
constexpr int slot_paint = 98;
void __fastcall on_entry_paint(void* self, void*);
bool hints_available = false;
bool prepare_entry_vtable(const unsigned char* base) {
    if (!prepare_vtable(base, rva_entry_vtable, entry_vtable, entry_slots, entry_type)) return false;
    void* const* original = reinterpret_cast<void* const*>(base + rva_entry_vtable);
    void* paint = pointer_at(original, slot_paint * sizeof(void*));
    hints_available = paint == reinterpret_cast<void*>(&on_entry_paint) ||
                      code_is(paint, reinterpret_cast<const unsigned char*>("\xC3"), 1);
    if (hints_available) entry_vtable[1 + slot_paint] = reinterpret_cast<void*>(&on_entry_paint);
    return true;
}
bool prepare_button_vtable(const unsigned char* base) {
    if (!prepare_vtable(base, rva_button_vtable, button_vtable, button_slots, button_type)) return false;
    button_vtable[1 + slot_fire_action] = reinterpret_cast<void*>(&on_button_fire);
    add_sound_slots(&button_vtable[1], reinterpret_cast<void* const*>(base + rva_button_vtable)); // C33: hover and press
    return true;
}

std::string command_of(void* button) {
    void* keyvalues = pointer_at(button, button_action);
    if (!keyvalues || !rtti_derives_from(keyvalues, keyvalues_type)) return std::string();
    void* fn = slot_of(keyvalues, slot_get_string);
    if (!code_is(fn, code_get_string, sizeof(code_get_string))) return std::string();
    char text[128];
    read_command(fn, keyvalues, text);
    return text;
}

std::string image_of(const void* object) {
    for (const auto& s : set_images())
        if (s.object == object && pointer_at(object, image_field) == s.picture) return s.name;
    char name[128];
    read_string_field(object, image_name, name);
    return name;
}

std::string segment_of(const char* name, int index) {
    if (name && *name) return name;
    return "#" + std::to_string(index);
}

void walk(unsigned vpanel, const std::string& path, int depth, std::vector<MenuPanel>& out) {
    if (static_cast<int>(out.size()) >= max_panels) return;
    Raw r = {};
    if (!read_vpanel(vpanel, r)) return;
    MenuPanel p;
    p.path = path;
    p.cls = rtti_class_name(r.object);
    p.visible = r.visible;
    p.x = r.x; p.y = r.y; p.w = r.w; p.h = r.h;
    const Kind k = kind_of(r.object);
    p.kind = kind_name(k);
    if (k == kind_label || k == kind_button) {
        p.label = true;
        wchar_t text[1024];
        read_label_text(r.object, text);
        p.text = utf8(text);
        if (k == kind_button) p.command = command_of(r.object);
    } else if (k == kind_entry) {
        p.label = true;
        char text[1024];
        read_entry_text(r.object, text);
        p.text = ansi_to_utf8(text);
    } else if (k == kind_image) {
        p.image = image_of(r.object);
    } else if (depth == 0 && rtti_derives_from(r.object, ".?AVFrame@vgui2@@")) {
        wchar_t text[1024];
        read_frame_title_text(r.object, text);
        if (text[0]) p.text = utf8(text);
    }
    out.push_back(p);
    if (depth >= max_depth) return;
    for (int i = 0; i < r.child_count; ++i) {
        const unsigned child = child_at(r.children, i);
        if (!child) continue;
        Raw c = {};
        if (!read_vpanel(child, c)) continue;
        char name[128];
        read_name(c.object, name);
        walk(child, path.empty() ? segment_of(name, i) : path + "/" + segment_of(name, i), depth + 1, out);
    }
}

// "#<index>": the index, else -1.
int index_of(const char* part, std::size_t len) {
    if (len < 2 || len > 6 || part[0] != '#') return -1;
    int index = 0;
    for (std::size_t k = 1; k < len; ++k) {
        if (part[k] < '0' || part[k] > '9') return -1;
        index = index * 10 + (part[k] - '0');
    }
    return index;
}
// The VPANEL at `path` below the screen's panel, or 0. Allocates nothing (no exceptions).
unsigned find(unsigned root, const char* path) {
    unsigned at = root;
    const char* s = path ? path : "";
    while (*s && at) {
        const char* end = std::strchr(s, '/');
        const char* part = s;
        const std::size_t len = end ? static_cast<std::size_t>(end - s) : std::strlen(s);
        s = end ? end + 1 : s + len;
        if (!len) continue;
        Raw r = {};
        if (!read_vpanel(at, r)) return 0;
        unsigned next = 0;
        const bool by_index = part[0] == '#';
        const int index = by_index ? index_of(part, len) : -1;
        for (int i = 0; i < r.child_count && !next; ++i) {
            const unsigned child = child_at(r.children, i);
            if (!child) continue;
            if (by_index) { if (i == index) next = child; continue; }
            Raw c = {};
            if (!read_vpanel(child, c)) continue;
            char name[128];
            read_name(c.object, name);
            if (len < sizeof(name) && !_strnicmp(name, part, len) && !name[len]) next = child;
        }
        at = next;
    }
    return at;
}

MenuResult locate(const char* screen, const char* path, unsigned& vpanel, void** object = nullptr) {
    vpanel = 0;
    if (object) *object = nullptr;
    if (split_refuse_window_feature("menus", "this is the world process of the split; menus live in the game window's process")) return MenuResult::failed;
    if (!on_menu_thread() || !vgui_panels()) return MenuResult::failed;
    const unsigned root = screen_root(screen);
    if (!root) return MenuResult::not_open;
    vpanel = find(root, path);
    if (!vpanel) return MenuResult::not_found;
    if (object) {
        Raw r = {};
        if (!read_vpanel(vpanel, r) || !r.object) return MenuResult::not_found;
        *object = r.object;
    }
    return MenuResult::ok;
}

MenuResult move(void* iface, unsigned vpanel, int x, int y, int w, int h) {
    void* set_pos = slot_of(iface, slot_set_pos);
    void* set_size = slot_of(iface, slot_set_size);
    if (!code_is(set_pos, code_set_pos, sizeof(code_set_pos)) || !code_is(set_size, code_set_size, sizeof(code_set_size)))
        return MenuResult::failed;
    if (!call_pair(set_pos, iface, vpanel, x, y)) return MenuResult::failed;
    if (w >= 0 && h >= 0 && !call_pair(set_size, iface, vpanel, w, h)) return MenuResult::failed;
    return MenuResult::ok;
}

MenuResult set_label_text(void* object, const char* text) {
    void* fn = slot_of(object, slot_set_text);
    if (!code_is(fn, code_label_set_text, sizeof(code_label_set_text))) return MenuResult::failed;
    wchar_t wide[1024];
    if (!to_wide(text, wide)) return MenuResult::failed; // too long or invalid
    return call_wide(fn, object, wide) ? MenuResult::ok : MenuResult::failed;
}

// A panel BLSE created is still alive: it still has the vtable it was given and its VPanel still
// points back to it.
bool alive(const Added& a) {
    if (pointer_at(a.object, 0) != a.vtable) return false;
    void* vpanel = pointer_at(a.object, panel_vpanel);
    return vpanel && pointer_at(vpanel, vp_client) == a.object;
}
// Entries of panels that are gone (deleted with their screen, or a parent BLSE removed): dropped
// when a new panel is made at the same address (else the old entry would come back to life under
// its old owner and path) and at every menu_tick.
void forget_added(const void* object) {
    auto& v = added();
    v.erase(std::remove_if(v.begin(), v.end(), [object](const Added& a) { return a.object == object; }), v.end());
}

bool destroy(void* object) {
    void* fn = slot_of(object, slot_deleting_destructor);
    return fn && call_delete(fn, object);
}

// As ImagePanel::ApplySettings does: scheme manager -> the panel's scheme -> GetImage(name) -> SetImage.
MenuResult set_image_of(void* object, const char* image) {
    void* set = slot_of(object, slot_set_image);
    if (!code_is(set, code_set_image, sizeof(code_set_image))) return MenuResult::failed;
    HMODULE vgui = GetModuleHandleW(L"vgui2.dll");
    auto create = vgui ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(vgui, "CreateInterface")) : nullptr;
    int code = 0;
    void* manager = create ? create("VGUI_Scheme004", &code) : nullptr;
    void* get_scheme = manager ? slot_of(manager, slot_get_scheme) : nullptr;
    if (!code_is(get_scheme, code_get_scheme, sizeof(code_get_scheme))) return MenuResult::failed;
    void* scheme = call_scheme(get_scheme, manager, int_at(object, panel_scheme));
    void* get_image = scheme ? slot_of(scheme, slot_get_image) : nullptr;
    if (!code_is(get_image, code_get_image, sizeof(code_get_image))) return MenuResult::failed;
    void* picture = call_image(get_image, scheme, image);
    if (!picture || !call_pointer(set, object, picture)) return MenuResult::failed;
    try {
        auto& v = set_images();
        // Forget panels that show another image now (or are gone); then this one's.
        v.erase(std::remove_if(v.begin(), v.end(), [&](const SetImage& s) {
                    return s.object == object || pointer_at(s.object, image_field) != s.picture; }),
                v.end());
        v.push_back({object, picture, image});
    } catch (...) {}
    return MenuResult::ok;
}

// A text field's text: it keeps 8-bit text, so UTF-8 is converted to the system code page.
MenuResult set_entry_text(void* object, const char* text) {
    void* fn = slot_of(object, slot_set_text);
    if (!code_is(fn, code_entry_set_text, sizeof(code_entry_set_text))) return MenuResult::failed;
    wchar_t wide[1024];
    char narrow[1024];
    if (!to_wide(text, wide) || (wide[0] && !WideCharToMultiByte(CP_ACP, 0, wide, -1, narrow, sizeof(narrow), nullptr, nullptr)))
        return MenuResult::failed;
    if (!wide[0]) narrow[0] = 0;
    return call_narrow(fn, object, narrow) ? MenuResult::ok : MenuResult::failed;
}

typedef void (__fastcall* BoolFn)(void*, void*, bool);
typedef void (__fastcall* TitleFn)(void*, void*, const char*, bool);
typedef void* (__fastcall* FrameCtorFn)(void*, void*, void* parent, const char* name, bool taskbar);
bool call_bool(void* fn, void* object, bool value) {
    __try { reinterpret_cast<BoolFn>(fn)(object, nullptr, value); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_title(void* fn, void* object, const char* title) {
    __try { reinterpret_cast<TitleFn>(fn)(object, nullptr, title, false); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void* call_frame_ctor(void* fn, void* memory, const char* name) {
    __try { return reinterpret_cast<FrameCtorFn>(fn)(memory, nullptr, nullptr, name, false); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool set_multiline(void* entry, bool on) {
    void* fn = slot_of(entry, slot_set_multiline);
    void* enter = slot_of(entry, slot_catch_enter);
    return code_is(fn, code_set_multiline, sizeof(code_set_multiline)) && code_is(enter, code_catch_enter, sizeof(code_catch_enter)) &&
           call_bool(fn, entry, on) && call_bool(enter, entry, on);
}
MenuResult set_title(void* frame, const char* title) {
    void* fn = slot_of(frame, slot_set_title);
    if (!code_is(fn, code_set_title, sizeof(code_set_title))) return MenuResult::failed;
    wchar_t wide[1024];
    char narrow[1024];
    if (!to_wide(title ? title : "", wide)) return MenuResult::failed;
    if (!wide[0]) narrow[0] = 0;
    else if (!WideCharToMultiByte(CP_ACP, 0, wide, -1, narrow, sizeof(narrow), nullptr, nullptr)) return MenuResult::failed;
    return call_title(fn, frame, narrow) ? MenuResult::ok : MenuResult::failed;
}

enum class NewKind { label, button, image, entry };
// Adds (or updates) a panel named `name` below `parent_path`; `text` is the text or the image.
MenuResult add_panel(NewKind what, Owner owner, const char* screen, const char* parent_path, const char* name, const char* text,
                     int x, int y, int w, int h, bool multiline = false) {
    if (!name || !*name || std::strchr(name, '/') || name[0] == '#') return MenuResult::failed;
    if (what == NewKind::image && (!text || !*text)) return MenuResult::failed;
    unsigned parent = 0;
    void* parent_object = nullptr;
    const MenuResult found = locate(screen, parent_path, parent, &parent_object);
    if (found != MenuResult::ok) return found;
    if (kind_of(parent_object) == kind_other) return MenuResult::wrong_kind;
    const std::string path = parent_path && *parent_path ? std::string(parent_path) + "/" + name : std::string(name);
    const void* const wanted = what == NewKind::label ? &label_vtable[1] : what == NewKind::button ? &button_vtable[1]
                             : what == NewKind::entry ? &entry_vtable[1] : &image_vtable[1];
    // Added before (the screen keeps its panels): update it.
    if (const unsigned existing = find(parent, name)) {
        Raw r = {};
        if (!read_vpanel(existing, r)) return MenuResult::failed;
        bool mine = false;
        for (const auto& a : added()) if (a.object == r.object && a.owner == owner && a.vtable == wanted && alive(a)) mine = true;
        // The game's panel, another mod's, or one of another kind already has that name.
        if (!mine) return MenuResult::wrong_kind;
        const MenuResult t = what == NewKind::image ? set_image_of(r.object, text)
                           : what == NewKind::entry ? set_entry_text(r.object, text) : set_label_text(r.object, text);
        if (t != MenuResult::ok) return t;
        if (what == NewKind::entry) set_multiline(r.object, multiline);
        return move(vgui_panels(), existing, x, y, w, h);
    }
    HMODULE client = GetModuleHandleW(L"client.dll");
    if (!client) return MenuResult::failed;
    auto* base = reinterpret_cast<unsigned char*>(client);
    if (!code_is(base + rva_operator_new, reinterpret_cast<const unsigned char*>("\xE9"), 1)) return MenuResult::failed;
    void* make = nullptr;
    std::size_t size = 0;
    bool ready = false;
    switch (what) {
    case NewKind::label:
        make = base + rva_label_ctor; size = label_size;
        ready = code_is(make, code_label_ctor, sizeof(code_label_ctor)) &&
                prepare_vtable(base, rva_label_vtable, label_vtable, label_slots, label_type);
        break;
    case NewKind::button:
        make = base + rva_button_ctor; size = button_size;
        ready = code_is(make, code_button_ctor, sizeof(code_button_ctor)) && prepare_button_vtable(base);
        break;
    case NewKind::image:
        make = base + rva_image_ctor; size = image_size;
        ready = code_is(make, code_label_ctor, sizeof(code_label_ctor)) &&
                prepare_vtable(base, rva_image_vtable, image_vtable, image_slots, image_type);
        break;
    case NewKind::entry:
        make = base + rva_entry_ctor; size = entry_size;
        ready = code_is(make, code_entry_ctor, sizeof(code_entry_ctor)) && prepare_entry_vtable(base);
        break;
    }
    if (!ready) return MenuResult::failed;
    try { added().reserve(added().size() + 1); } catch (...) { return MenuResult::failed; }
    void* memory = call_new(base + rva_operator_new, size);
    if (!memory) return MenuResult::failed;
    // ImagePanel and TextEntry take (parent, name); Label and Button (parent, name, text).
    void* panel = what == NewKind::image || what == NewKind::entry ? call_image_ctor(make, memory, parent_object, name)
                                                                   : call_label_ctor(make, memory, parent_object, name, "");
    if (!panel) return MenuResult::failed;
    // The constructor left the class's own vtable; BLSE's copy has the same functions.
    if (!set_vtable(panel, const_cast<void*>(wanted))) return MenuResult::failed;
    forget_added(panel); // an earlier panel at this address is gone
    try { added().push_back({panel, owner, wanted, screen ? screen : "", path}); } catch (...) {}
    const unsigned vpanel = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(pointer_at(panel, panel_vpanel)));
    if (what == NewKind::entry && multiline) set_multiline(panel, true);
    const MenuResult t = what == NewKind::image ? set_image_of(panel, text)
                       : what == NewKind::entry ? set_entry_text(panel, text) : set_label_text(panel, text);
    const MenuResult m = move(vgui_panels(), vpanel, x, y, w, h);
    return t != MenuResult::ok ? t : m;
}
}

namespace {
// b0.5.46: more of client.dll's vgui2 controls, made with the constructors its own .res-file
// factory (0x101b5230) uses, with the sizes it allocates: CheckButton(parent, name, text) 0xfc
// bytes; ComboBox(parent, name, lines, editable) 0x138; ProgressBar = Panel(parent, name) then
// ProgressBar's vtable (as the factory does), 0x60; Slider(parent, name) (only built as part of the
// game's own classes: its fields end at 0xa0, BLSE allocates 0x100); PanelListPanel(parent, name)
// 0x78 (a scrolling list: rows of a label and a panel, label column width +0x74). Values: a
// CheckButton's selected byte +0xba (slot 143 SetSelected), a Slider's value +0x80 and range
// +0x78/+0x7c (slot 107 SetValue, 109 SetRange), a ProgressBar's +0x5c (slot 107 SetProgress), a
// ComboBox's text (it is a TextEntry; slot 176 AddItem(text, -1), 177 DeleteAllItems), a list's
// slot 108 AddItem(label, panel) and 112 DeleteAllItems (which deletes the rows).
constexpr std::uint32_t rva_check_ctor = 0x1ba810, rva_check_vtable = 0x251a94, rva_slider_ctor = 0x1bb6e0, rva_slider_vtable = 0x252484,
                        rva_combo_ctor = 0x1c7820, rva_combo_vtable = 0x254cec, rva_panel_ctor = 0x1a9530, rva_progress_vtable = 0x254324,
                        rva_list_ctor = 0x1ca6a0, rva_list_vtable = 0x25594c;
constexpr std::size_t check_size = 0xfc, slider_size = 0x100, combo_size = 0x138, progress_size = 0x60, list_size = 0x78;
constexpr int check_slots = 167, slider_slots = 122, combo_slots = 185, progress_slots = 108, list_slots = 117;
constexpr std::size_t check_selected = 0xba, slider_value = 0x80, progress_value = 0x5c, list_first_column = 0x74;
// Slider slot 116 SetThumbWidth(int) (+0x58): set by .res files (the game's own code uses 16 or 22);
// 0 for BLSE's sliders made in code, which drew no knob.
constexpr int slot_slider_thumb = 116, slider_thumb_width = 16;
const unsigned char code_slider_thumb[10] = {0x8B, 0x44, 0x24, 0x04, 0x89, 0x41, 0x58, 0xC2, 0x04, 0x00};
constexpr int slot_check_set = 143, slot_slider_set = 107, slot_slider_range = 109, slot_progress_set = 107, slot_combo_add = 176,
              slot_combo_clear = 177, slot_list_add = 108, slot_list_clear = 112;
const char* const check_type = ".?AVCheckButton@vgui2@@";
const char* const slider_type = ".?AVSlider@vgui2@@";
const char* const combo_type = ".?AVComboBox@vgui2@@";
const char* const progress_type = ".?AVProgressBar@vgui2@@";
const char* const list_type = ".?AVPanelListPanel@vgui2@@";
const unsigned char code_check_ctor[16] = {0x8B, 0x44, 0x24, 0x0C, 0x8B, 0x54, 0x24, 0x04, 0x53, 0x56, 0x57, 0x8B, 0xF9, 0x8B, 0x4C, 0x24};
const unsigned char code_two_ctor[15] = {0x8B, 0x44, 0x24, 0x08, 0x56, 0x8B, 0xF1, 0x8B, 0x4C, 0x24, 0x08, 0x50, 0x51, 0x8B, 0xCE}; // Slider, ComboBox
const unsigned char code_panel_ctor[16] = {0x83, 0xEC, 0x08, 0x53, 0x56, 0x8B, 0xF1, 0x33, 0xDB, 0x57, 0x88, 0x5E, 0x20, 0x88, 0x5E, 0x21};
const unsigned char code_list_ctor[16] = {0x8B, 0x44, 0x24, 0x08, 0x56, 0x8B, 0xF1, 0x8B, 0x4C, 0x24, 0x08, 0x57, 0x50, 0x51, 0x8B, 0xCE};
const unsigned char code_check_set[7] = {0x56, 0x57, 0x6A, 0x1C, 0x8B, 0xF1, 0xE8};
const unsigned char code_slider_set[14] = {0x8B, 0x44, 0x24, 0x04, 0x56, 0x8B, 0xF1, 0x57, 0x8B, 0x4E, 0x78, 0x8B, 0xBE, 0x80};
const unsigned char code_slider_range[14] = {0x8B, 0x54, 0x24, 0x08, 0x8B, 0x44, 0x24, 0x04, 0x3B, 0xD0, 0x89, 0x41, 0x78, 0x7D};
const unsigned char code_progress_set[7] = {0xD9, 0x44, 0x24, 0x04, 0xD8, 0x51, 0x5C};
const unsigned char code_combo_add[12] = {0x53, 0x8B, 0x5C, 0x24, 0x0C, 0x56, 0x57, 0x6A, 0x1C, 0x8B, 0xF9, 0xE8};
const unsigned char code_combo_clear[14] = {0x8B, 0x89, 0x2C, 0x01, 0x00, 0x00, 0x8B, 0x01, 0xFF, 0xA0, 0xF4, 0x01, 0x00, 0x00};
const unsigned char code_list_add[14] = {0x51, 0x53, 0x55, 0x56, 0x8B, 0xF1, 0x57, 0x6A, 0x00, 0x8B, 0x06, 0x6A, 0x00, 0xFF};
const unsigned char code_list_clear[14] = {0x56, 0x57, 0x8B, 0xF9, 0x33, 0xF6, 0x8B, 0x47, 0x58, 0x85, 0xC0, 0x7E, 0x52, 0x85};

void* check_vtable[1 + check_slots] = {};
void* slider_vtable[1 + slider_slots] = {};
void* combo_vtable[1 + combo_slots] = {};
void* progress_vtable[1 + progress_slots] = {};
void* list_vtable[1 + list_slots] = {};

// The mouse wheel over a list (the game's PanelListPanel ignores it; Panel's OnMouseWheeled, slot
// 90, only passes it to the parent): BLSE's lists scroll their scroll bar (list
// +0x64; ScrollBar slot 107 SetValue(int), 108 GetValue(), in pixels), 3 rows of 24 a notch.
constexpr int slot_mouse_wheeled = 90, slot_scroll_set = 107, slot_scroll_get = 108;
constexpr std::size_t list_scroll_bar = 0x64;
constexpr int wheel_pixels = 72;
const unsigned char code_scroll_set[11] = {0x8B, 0x49, 0x60, 0x8B, 0x01, 0xFF, 0xA0, 0xAC, 0x01, 0x00, 0x00};
const unsigned char code_scroll_get[11] = {0x8B, 0x49, 0x60, 0x8B, 0x01, 0xFF, 0xA0, 0xB0, 0x01, 0x00, 0x00};
typedef int (__fastcall* GetIntFn)(void*, void*);
typedef void (__fastcall* SetIntFn)(void*, void*, int);
bool call_set_int(void* fn, void* object, int v) {
    __try { reinterpret_cast<SetIntFn>(fn)(object, nullptr, v); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int call_get_int(void* fn, void* object) {
    __try { return reinterpret_cast<GetIntFn>(fn)(object, nullptr); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void __fastcall on_list_wheel(void* self, void*, int delta) {
    void* bar = pointer_at(self, list_scroll_bar);
    if (!bar) return;
    void* get = slot_of(bar, slot_scroll_get);
    void* set = slot_of(bar, slot_scroll_set);
    if (!code_is(get, code_scroll_get, sizeof(code_scroll_get)) || !code_is(set, code_scroll_set, sizeof(code_scroll_set))) return;
    const int value = call_get_int(get, bar) - delta * wheel_pixels; // the scroll bar keeps it in its range
    call_set_int(set, bar, value < 0 ? 0 : value);
}

enum class Widget { checkbox, slider, dropdown, progress, list };
typedef void* (__fastcall* ComboCtorFn)(void*, void*, void* parent, const char* name, int lines, bool editable);
typedef void (__fastcall* IntFn)(void*, void*, int);
typedef void (__fastcall* IntPairFn)(void*, void*, int, int);
typedef void (__fastcall* FloatFn)(void*, void*, float);
typedef int (__fastcall* TextIntFn)(void*, void*, const char*, int);
typedef int (__fastcall* PanelPairFn)(void*, void*, void*, void*);
void* call_combo_ctor(void* fn, void* memory, void* parent, const char* name, int lines) {
    __try { return reinterpret_cast<ComboCtorFn>(fn)(memory, nullptr, parent, name, lines, false); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool call_int(void* fn, void* object, int v) {
    __try { reinterpret_cast<IntFn>(fn)(object, nullptr, v); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_int_pair(void* fn, void* object, int a, int b) {
    __try { reinterpret_cast<IntPairFn>(fn)(object, nullptr, a, b); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_float(void* fn, void* object, float v) {
    __try { reinterpret_cast<FloatFn>(fn)(object, nullptr, v); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_text_int(void* fn, void* object, const char* text, int v) {
    __try { reinterpret_cast<TextIntFn>(fn)(object, nullptr, text, v); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_panel_pair(void* fn, void* object, void* a, void* b) {
    __try { reinterpret_cast<PanelPairFn>(fn)(object, nullptr, a, b); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool write_int(void* object, std::size_t offset, int v) {
    __try { *reinterpret_cast<int*>(static_cast<unsigned char*>(object) + offset) = v; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool write_float(void* object, std::size_t offset, float v) {
    __try { *reinterpret_cast<float*>(static_cast<unsigned char*>(object) + offset) = v; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
float float_at(const void* object, std::size_t offset) {
    __try { return *reinterpret_cast<const float*>(static_cast<const unsigned char*>(object) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int byte_at(const void* object, std::size_t offset) {
    __try { return *(static_cast<const unsigned char*>(object) + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void* const* widget_vtable(Widget k) {
    switch (k) {
    case Widget::checkbox: return &check_vtable[1];
    case Widget::slider: return &slider_vtable[1];
    case Widget::dropdown: return &combo_vtable[1];
    case Widget::progress: return &progress_vtable[1];
    default: return &list_vtable[1];
    }
}
// UTF-8 to the game's 8-bit text (the system code page), as text fields keep it.
bool to_game_text(const char* text, std::string& out) {
    wchar_t wide[1024];
    char narrow[1024];
    if (!to_wide(text ? text : "", wide)) return false;
    if (!wide[0]) { out.clear(); return true; }
    if (!WideCharToMultiByte(CP_ACP, 0, wide, -1, narrow, sizeof(narrow), nullptr, nullptr)) return false;
    out = narrow;
    return true;
}

// The value of a control (BLSE's or the game's): "1"/"0", a slider's number, a progress bar's
// fraction, a drop-down's text. False for other panels.
bool value_of(void* object, std::string& out) {
    if (!object) return false;
    if (rtti_derives_from(object, check_type)) { out = byte_at(object, check_selected) ? "1" : "0"; return true; }
    if (rtti_derives_from(object, slider_type)) { out = std::to_string(int_at(object, slider_value)); return true; }
    if (rtti_derives_from(object, progress_type)) {
        char text[64];
        _snprintf_s(text, _TRUNCATE, "%.3f", static_cast<double>(float_at(object, progress_value))); // game memory: any value
        out = text;
        return true;
    }
    if (rtti_derives_from(object, combo_type)) {
        char text[1024];
        read_entry_text(object, text);
        out = ansi_to_utf8(text);
        return true;
    }
    return false;
}

MenuResult set_value_of(void* object, const char* value) {
    if (!value) return MenuResult::failed;
    if (rtti_derives_from(object, check_type)) {
        void* fn = slot_of(object, slot_check_set);
        if (!code_is(fn, code_check_set, sizeof(code_check_set))) return MenuResult::failed;
        const bool on = std::strcmp(value, "0") != 0 && *value;
        return call_bool(fn, object, on) ? MenuResult::ok : MenuResult::failed;
    }
    if (rtti_derives_from(object, slider_type)) {
        void* fn = slot_of(object, slot_slider_set);
        if (!code_is(fn, code_slider_set, sizeof(code_slider_set))) return MenuResult::failed;
        return call_int(fn, object, std::atoi(value)) ? MenuResult::ok : MenuResult::failed;
    }
    if (rtti_derives_from(object, progress_type)) {
        void* fn = slot_of(object, slot_progress_set);
        if (!code_is(fn, code_progress_set, sizeof(code_progress_set))) return MenuResult::failed;
        float f = static_cast<float>(std::atof(value));
        if (!(f >= 0)) f = 0;
        if (f > 1) f = 1;
        return call_float(fn, object, f) ? MenuResult::ok : MenuResult::failed;
    }
    if (rtti_derives_from(object, combo_type)) return set_entry_text(object, value);
    return MenuResult::wrong_kind;
}

MenuResult set_combo_items(void* object, const std::vector<std::string>& items) {
    void* clear = slot_of(object, slot_combo_clear);
    void* add = slot_of(object, slot_combo_add);
    if (!code_is(clear, code_combo_clear, sizeof(code_combo_clear)) || !code_is(add, code_combo_add, sizeof(code_combo_add))) return MenuResult::failed;
    if (!call_void(clear, object)) return MenuResult::failed;
    for (const auto& item : items) {
        std::string text;
        if (!to_game_text(ui_text(item.c_str()).c_str(), text) || !call_text_int(add, object, text.c_str(), -1)) return MenuResult::failed;
    }
    return MenuResult::ok;
}

// Creates a control of `kind` named `name` below `parent_path` (or finds the one this owner made
// before: `*made` is set either way).
MenuResult add_widget(Widget kind, Owner owner, const char* screen, const char* parent_path, const char* name, const char* text,
                      int lines, int x, int y, int w, int h, void** made, bool* fresh) {
    *made = nullptr;
    *fresh = false;
    if (!name || !*name || std::strchr(name, '/') || name[0] == '#') return MenuResult::failed;
    unsigned parent = 0;
    void* parent_object = nullptr;
    const MenuResult found = locate(screen, parent_path, parent, &parent_object);
    if (found != MenuResult::ok) return found;
    if (kind_of(parent_object) == kind_other) return MenuResult::wrong_kind;
    const void* const wanted = widget_vtable(kind);
    if (const unsigned existing = find(parent, name)) {
        Raw r = {};
        if (!read_vpanel(existing, r)) return MenuResult::failed;
        for (const auto& a : added())
            if (a.object == r.object && a.owner == owner && a.vtable == wanted && alive(a)) {
                *made = r.object;
                return move(vgui_panels(), existing, x, y, w, h);
            }
        return MenuResult::wrong_kind;
    }
    HMODULE client = GetModuleHandleW(L"client.dll");
    if (!client) return MenuResult::failed;
    auto* base = reinterpret_cast<unsigned char*>(client);
    if (!code_is(base + rva_operator_new, reinterpret_cast<const unsigned char*>("\xE9"), 1)) return MenuResult::failed;
    void* make = nullptr;
    std::size_t size = 0;
    bool ready = false;
    switch (kind) {
    case Widget::checkbox:
        make = base + rva_check_ctor; size = check_size;
        ready = code_is(make, code_check_ctor, sizeof(code_check_ctor)) && prepare_vtable(base, rva_check_vtable, check_vtable, check_slots, check_type);
        if (ready) add_sound_slots(&check_vtable[1], reinterpret_cast<void* const*>(base + rva_check_vtable)); // C33
        break;
    case Widget::slider:
        make = base + rva_slider_ctor; size = slider_size;
        ready = code_is(make, code_two_ctor, sizeof(code_two_ctor)) && prepare_vtable(base, rva_slider_vtable, slider_vtable, slider_slots, slider_type);
        break;
    case Widget::dropdown:
        make = base + rva_combo_ctor; size = combo_size;
        ready = code_is(make, code_two_ctor, sizeof(code_two_ctor)) && prepare_vtable(base, rva_combo_vtable, combo_vtable, combo_slots, combo_type);
        break;
    case Widget::progress:
        make = base + rva_panel_ctor; size = progress_size;
        ready = code_is(make, code_panel_ctor, sizeof(code_panel_ctor)) &&
                prepare_vtable(base, rva_progress_vtable, progress_vtable, progress_slots, progress_type);
        break;
    case Widget::list:
        make = base + rva_list_ctor; size = list_size;
        ready = code_is(make, code_list_ctor, sizeof(code_list_ctor)) && prepare_vtable(base, rva_list_vtable, list_vtable, list_slots, list_type);
        if (ready) list_vtable[1 + slot_mouse_wheeled] = reinterpret_cast<void*>(&on_list_wheel);
        break;
    }
    if (!ready) return MenuResult::failed;
    try { added().reserve(added().size() + 1); } catch (...) { return MenuResult::failed; }
    void* memory = call_new(base + rva_operator_new, size);
    if (!memory) return MenuResult::failed;
    std::memset(memory, 0, size);
    void* panel = kind == Widget::checkbox ? call_label_ctor(make, memory, parent_object, name, text ? text : "")
                : kind == Widget::dropdown ? call_combo_ctor(make, memory, parent_object, name, lines)
                                           : call_image_ctor(make, memory, parent_object, name);
    if (!panel) return MenuResult::failed;
    if (!set_vtable(panel, const_cast<void*>(wanted))) return MenuResult::failed;
    if (kind == Widget::progress) write_float(panel, progress_value, 0.0f); // as the factory does after Panel's constructor
    if (kind == Widget::list) write_int(panel, list_first_column, 0);        // rows are one wide panel each
    const std::string path = parent_path && *parent_path ? std::string(parent_path) + "/" + name : std::string(name);
    forget_added(panel); // an earlier panel at this address is gone
    try { added().push_back({panel, owner, wanted, screen ? screen : "", path}); } catch (...) {}
    *made = panel;
    *fresh = true;
    const unsigned vpanel = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(pointer_at(panel, panel_vpanel)));
    return move(vgui_panels(), vpanel, x, y, w, h);
}
Added* added_entry(void* object) {
    for (auto& a : added()) if (a.object == object && alive(a)) return &a;
    return nullptr;
}
// Notes a control's value without reporting it (set by the mod, not the player).
void note_value(void* object) {
    if (Added* a = added_entry(object)) {
        std::string v;
        if (value_of(object, v)) a->value = v;
    }
}
// The player changed a control BLSE added: blse.menu_changed (screen, path, value).
void poll_widgets() {
    MessageBus* bus = menu_bus();
    if (!bus) return;
    for (std::size_t i = 0; i < added().size(); ++i) {
        Added& a = added()[i];
        if ((a.vtable != &check_vtable[1] && a.vtable != &slider_vtable[1] && a.vtable != &combo_vtable[1]) || !alive(a)) continue;
        std::string v;
        if (!value_of(a.object, v) || v == a.value) continue;
        a.value = v;
        std::string payload = a.screen;
        payload.push_back('\0');
        payload += a.path;
        payload.push_back('\0');
        payload += v;
        const std::string sent = payload; // a subscriber may add panels (the vector may move)
        if (split_role() == split_screen && split_linked()) {
            LinkWriter w;
            w.u8(35u); // menu_op_value_update
            w.str(a.screen);
            w.str(a.path);
            w.str(v);
            split_bridge_send("menu", w);
        }
        bus->publish(BLSE_MSG_MENU_CHANGED, sent.data(), sent.size());
    }
}
}

const char* describe(MenuResult r) {
    switch (r) {
    case MenuResult::ok: return "ok";
    case MenuResult::not_open: return "the screen is not open";
    case MenuResult::not_found: return "no such panel";
    case MenuResult::not_label: return "the panel has no text (not a label, button or text field)";
    case MenuResult::wrong_kind: return "the panel is not of the kind this needs (an image panel, a button, or a label BLSE added)";
    case MenuResult::failed: return "not available (menus not installed, the game's code differs, or not the main thread)";
    }
    return "unknown";
}

// ================================================================ 0.8: split-link menu/window bridge (helpers)
namespace {
unsigned py_menu_scope_depth = 0;
bool menu_split_wired = false;

enum : std::uint8_t {
    mop_window_create = 1,
    mop_window_show = 2,
    mop_window_remove = 3,
    mop_set_text = 4,
    mop_set_visible = 5,
    mop_move = 6,
    mop_set_image = 7,
    mop_press = 8,
    mop_command = 9,
    mop_hover = 10,
    mop_add_label = 11,
    mop_add_button = 12,
    mop_add_image = 13,
    mop_add_text_entry = 14,
    mop_add_checkbox = 15,
    mop_add_slider = 16,
    mop_add_dropdown = 17,
    mop_add_progress = 18,
    mop_add_list = 19,
    mop_list_add = 20,
    mop_list_clear = 21,
    mop_remove = 22,
    mop_set_colors = 23,
    mop_set_font = 24,
    mop_set_border = 25,
    mop_set_alignment = 26,
    mop_set_model_center_x = 27,
    mop_reset_style = 28,
    mop_set_hint = 29,
    mop_set_value = 30,
    mop_set_items = 31,
    mop_owner_gone = 32,
    mop_panels_sync = 33,
    mop_windows_sync = 34,
    mop_value_update = 35,
};

std::string menu_lower(const char* s) {
    std::string r(s ? s : "");
    for (char& c : r) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return r;
}

struct WindowReplayOp {
    std::string window;
    std::uint8_t op = 0;
    std::string path; // lower-cased panel path (or list_path + '\x1f' + row for list_add)
    std::string payload;
};

std::map<std::string, std::vector<MenuPanel>>& mirrored_panels() { static std::map<std::string, std::vector<MenuPanel>> m; return m; }
std::map<std::string, std::map<std::string, std::string>>& mirrored_values() { static std::map<std::string, std::map<std::string, std::string>> m; return m; }
std::vector<std::string>& mirrored_windows() { static std::vector<std::string> v; return v; }
std::vector<WindowReplayOp>& world_window_replay() { static std::vector<WindowReplayOp> v; return v; }
std::vector<std::string>& dirty_sync_screens() { static std::vector<std::string> v; return v; }
bool dirty_sync_windows = false;

bool world_has_window(const char* name) {
    if (!name || !*name) return false;
    const std::string key = menu_lower(name);
    for (const auto& w : mirrored_windows()) if (menu_lower(w.c_str()) == key) return true;
    return false;
}

bool world_py_owner(Owner owner) { return split_role() == split_world && owner == python_owner; }
bool world_py_call() { return split_role() == split_world && py_menu_scope_depth > 0; }

bool is_panel_setter_op(std::uint8_t op) {
    return (op >= mop_set_text && op <= mop_set_image) ||
           (op >= mop_set_colors && op <= mop_set_model_center_x) ||
           op == mop_set_hint || op == mop_set_value || op == mop_set_items;
}

bool is_panel_add_op(std::uint8_t op) {
    return op >= mop_add_label && op <= mop_add_list;
}

bool path_is_same_or_child(const std::string& candidate, const std::string& target) {
    if (candidate == target) return true;
    if (target.empty() || candidate.size() <= target.size()) return false;
    return candidate.compare(0, target.size(), target) == 0 &&
           (candidate[target.size()] == '/' || candidate[target.size()] == '\x1f');
}

void record_window_replay_op(const std::string& win_key, const std::string& raw) {
    LinkReader r(raw.data(), raw.size());
    const std::uint8_t op = r.u8();
    const std::string screen = r.str();
    if (!r.ok()) return;
    (void)screen;
    auto& rep = world_window_replay();
    if (op == mop_window_create) {
        // Re-calling window_create updates title/rect/shown in place (keeping creation before children).
        for (auto it = rep.begin(); it != rep.end();) {
            it = (it->window == win_key && it->op == mop_window_show) ? rep.erase(it) : it + 1;
        }
        for (auto& e : rep) {
            if (e.window == win_key && e.op == mop_window_create) {
                e.payload = raw;
                return;
            }
        }
        if (rep.size() < 4096) rep.push_back({win_key, op, "", raw});
        return;
    }
    if (op == mop_window_show) {
        for (auto it = rep.begin(); it != rep.end();) {
            it = (it->window == win_key && it->op == mop_window_show) ? rep.erase(it) : it + 1;
        }
        if (rep.size() < 4096) rep.push_back({win_key, op, "", raw});
        return;
    }
    if (is_panel_setter_op(op)) {
        const std::string path = menu_lower(r.str().c_str());
        if (!r.ok()) return;
        for (auto it = rep.begin(); it != rep.end();) {
            it = (it->window == win_key && it->op == op && it->path == path) ? rep.erase(it) : it + 1;
        }
        if (rep.size() < 4096) rep.push_back({win_key, op, path, raw});
        return;
    }
    if (op == mop_reset_style) {
        const std::string path = menu_lower(r.str().c_str());
        if (!r.ok()) return;
        for (auto it = rep.begin(); it != rep.end();) {
            const bool is_style = it->op == mop_set_colors || it->op == mop_set_font || it->op == mop_set_border ||
                                  it->op == mop_set_alignment || it->op == mop_reset_style;
            it = (it->window == win_key && it->path == path && is_style) ? rep.erase(it) : it + 1;
        }
        if (rep.size() < 4096) rep.push_back({win_key, op, path, raw});
        return;
    }
    if (op == mop_remove) {
        const std::string path = menu_lower(r.str().c_str());
        if (!r.ok()) return;
        bool removed_added = false;
        for (auto it = rep.begin(); it != rep.end();) {
            if (it->window == win_key && !it->path.empty() && path_is_same_or_child(it->path, path)) {
                if (is_panel_add_op(it->op) && it->path == path) removed_added = true;
                it = rep.erase(it);
            } else {
                ++it;
            }
        }
        if (!removed_added && rep.size() < 4096) rep.push_back({win_key, op, path, raw});
        return;
    }
    if (op == mop_list_clear) {
        const std::string list_path = menu_lower(r.str().c_str());
        if (!r.ok()) return;
        const std::string prefix = list_path + "\x1f";
        for (auto it = rep.begin(); it != rep.end();) {
            const bool match = it->window == win_key &&
                               ((it->op == mop_list_add && it->path.compare(0, prefix.size(), prefix) == 0) ||
                                (it->op == mop_list_clear && it->path == list_path));
            it = match ? rep.erase(it) : it + 1;
        }
        return;
    }
    if (op == mop_list_add) {
        const std::string list_path = menu_lower(r.str().c_str());
        const std::string row = menu_lower(r.str().c_str());
        if (!r.ok()) return;
        const std::string key = list_path + "\x1f" + row;
        for (auto& e : rep) {
            if (e.window == win_key && e.op == mop_list_add && e.path == key) {
                e.payload = raw;
                return;
            }
        }
        if (rep.size() < 4096) rep.push_back({win_key, op, key, raw});
        return;
    }
    if (is_panel_add_op(op)) {
        const std::string parent = menu_lower(r.str().c_str());
        const std::string name = menu_lower(r.str().c_str());
        if (!r.ok()) return;
        const std::string full = parent.empty() ? name : (parent + "/" + name);
        if (rep.size() < 4096) rep.push_back({win_key, op, full, raw});
        return;
    }
    if (rep.size() < 4096) rep.push_back({win_key, op, "", raw});
}

bool send_menu_op(const LinkWriter& w, const char* record_window = nullptr) {
    if (record_window && *record_window && w.ok()) {
        const std::string key = menu_lower(record_window);
        if (world_has_window(record_window)) record_window_replay_op(key, w.data());
    }
    return split_linked() && split_bridge_send("menu", w);
}

void update_cached_value(const char* screen, const char* path, const char* value) {
    if (!screen || !*screen) return;
    mirrored_values()[menu_lower(screen)][menu_lower(path)] = value ? value : "";
}

void send_windows_to_world() {
    if (split_role() != split_screen || !split_linked()) return;
    const auto names = window_names();
    LinkWriter w;
    w.u8(mop_windows_sync);
    w.u16(static_cast<std::uint16_t>(names.size()));
    for (const auto& n : names) w.str(n);
    split_bridge_send("menu", w);
}
}

PythonMenuBridgeScope::PythonMenuBridgeScope() { ++py_menu_scope_depth; }
PythonMenuBridgeScope::~PythonMenuBridgeScope() { if (py_menu_scope_depth) --py_menu_scope_depth; }

bool menu_panels(const char* screen, std::vector<MenuPanel>& out) {
    out.clear();
    if (split_role() == split_world) {
        if (!screen || !*screen) return false;
        const auto it = mirrored_panels().find(menu_lower(screen));
        if (it == mirrored_panels().end()) return false;
        out = it->second;
        return true;
    }
    if (!on_menu_thread()) return false;
    const unsigned root = screen_root(screen);
    if (!root) return false;
    walk(root, "", 0, out);
    return true;
}

MenuResult menu_set_text(const char* screen, const char* path, const char* text_given) {
    if (world_py_call()) {
        if (!screen || !*screen || !text_given) return MenuResult::failed;
        const std::string shown = ui_text(text_given);
        LinkWriter w;
        w.u8(mop_set_text);
        w.str(screen);
        w.str(path ? path : "");
        w.str(shown);
        send_menu_op(w, screen);
        // Optimistic local panel text cache update.
        auto it = mirrored_panels().find(menu_lower(screen));
        if (it != mirrored_panels().end()) {
            const std::string lp = menu_lower(path);
            for (auto& p : it->second) if (menu_lower(p.path.c_str()) == lp) { p.text = shown; break; }
        }
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    std::string shown; // "$KEY" translated (b0.5.43); null stays null
    if (text_given) shown = ui_text(text_given);
    const char* text = text_given ? shown.c_str() : nullptr;
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    const Kind k = kind_of(object);
    if (k == kind_label || k == kind_button) return set_label_text(object, text);
    if (k != kind_entry) return MenuResult::not_label;
    return set_entry_text(object, text);
}

MenuResult menu_set_visible(const char* screen, const char* path, bool visible) {
    if (world_py_call()) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter w;
        w.u8(mop_set_visible);
        w.str(screen);
        w.str(path ? path : "");
        w.u8(visible ? 1u : 0u);
        send_menu_op(w, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    unsigned vpanel = 0;
    const MenuResult found = locate(screen, path, vpanel);
    if (found != MenuResult::ok) return found;
    void* fn = slot_of(vgui_panels(), slot_set_visible); // BLSE's own hook, which then calls the game's
    return fn && call_set_visible(fn, vgui_panels(), vpanel, visible) ? MenuResult::ok : MenuResult::failed;
}

MenuResult menu_move(const char* screen, const char* path, int x, int y, int w, int h) {
    if (world_py_call()) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_move);
        lw.str(screen);
        lw.str(path ? path : "");
        lw.i32(x); lw.i32(y); lw.i32(w); lw.i32(h);
        send_menu_op(lw, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    unsigned vpanel = 0;
    const MenuResult found = locate(screen, path, vpanel);
    if (found != MenuResult::ok) return found;
    return move(vgui_panels(), vpanel, x, y, w, h);
}

MenuResult menu_set_image(const char* screen, const char* path, const char* image) {
    if (!image || !*image) return MenuResult::failed;
    if (world_py_call()) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter w;
        w.u8(mop_set_image);
        w.str(screen);
        w.str(path ? path : "");
        w.str(image);
        send_menu_op(w, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    if (kind_of(object) != kind_image) return MenuResult::wrong_kind;
    return set_image_of(object, image);
}

namespace { const void* without_sounds(const void* vtable); } // C33: a sound copy's original vtable
MenuResult menu_press(const char* screen, const char* path) {
    if (world_py_call()) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter w;
        w.u8(mop_press);
        w.str(screen);
        w.str(path ? path : "");
        return send_menu_op(w) ? MenuResult::ok : MenuResult::failed;
    }
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    if (kind_of(object) != kind_button) return MenuResult::wrong_kind;
    // A game menu button: press it as its mouse handler does (it works hidden too).
    // Read from the button's own class: with button sounds it has a BLSE copy, whose handler is a wrapper
    // (0.8 and 0.8.1 did not know the button then and called DoClick, which does nothing on it).
    const void* const vtable = without_sounds(pointer_at(object, 0));
    auto* pressed = static_cast<unsigned char*>(pointer_at(vtable, slot_on_mouse_pressed * sizeof(void*)));
    if (code_is(pressed, code_menu_button_a, sizeof(code_menu_button_a)) &&
        code_is(pressed + 9, code_menu_button_b, sizeof(code_menu_button_b))) {
        void* const* menu_global = static_cast<void* const*>(pointer_at(pressed, 5));
        void* menu = menu_global ? pointer_at(menu_global, 0) : nullptr;
        const int rel = int_at(pressed, 17);
        void* press = pressed + 21 + rel;
        const int id = int_at(object, 0xF0);
        if (!menu || !code_is(press, code_menu_press, sizeof(code_menu_press)) || !same_module(press, pressed))
            return MenuResult::failed;
        return main_menu_press(menu_global, press, id) ? MenuResult::ok : MenuResult::failed;
    }
    if (rtti_class_name(object) == "CVMenuButton") {
        // Its handler was changed by another mod. DoClick does nothing on these buttons, so the menu's own
        // press function is used where the known client.dll has it.
        const HMODULE client = GetModuleHandleW(L"client.dll");
        if (!client) return MenuResult::failed;
        auto* base = reinterpret_cast<unsigned char*>(client);
        void* const* menu_global = reinterpret_cast<void* const*>(base + rva_menu_global);
        if (main_menu_block(menu_global, base + rva_menu_press) == MenuBlock::unreadable) return MenuResult::failed;
        return main_menu_press(menu_global, base + rva_menu_press, int_at(object, 0xF0)) ? MenuResult::ok : MenuResult::failed;
    }
    void* fn = slot_of(object, slot_do_click);
    if (!code_is(fn, code_do_click, sizeof(code_do_click))) return MenuResult::failed;
    return call_void(fn, object) ? MenuResult::ok : MenuResult::failed;
}

MenuResult menu_command(const char* screen, const char* path, const char* command) {
    if (!command) return MenuResult::failed;
    if (world_py_call()) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter w;
        w.u8(mop_command);
        w.str(screen);
        w.str(path ? path : "");
        w.str(command);
        return send_menu_op(w) ? MenuResult::ok : MenuResult::failed;
    }
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    if (kind_of(object) == kind_other) return MenuResult::wrong_kind; // not a vgui2 panel
    void* fn = slot_of(object, slot_on_command);
    return fn && call_narrow(fn, object, command) ? MenuResult::ok : MenuResult::failed;
}

// vgui2 Panel::OnCursorEntered / OnCursorExited (VHButton, VUnderscoreLabel: 85 and 86 in client.dll).
constexpr int slot_cursor_entered = 85, slot_cursor_exited = 86;

MenuResult menu_hover(const char* screen, const char* path, bool entered) {
    if (world_py_call()) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter w;
        w.u8(mop_hover);
        w.str(screen);
        w.str(path ? path : "");
        w.u8(entered ? 1u : 0u);
        return send_menu_op(w) ? MenuResult::ok : MenuResult::failed;
    }
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    if (kind_of(object) == kind_other) return MenuResult::wrong_kind; // not a vgui2 panel
    void* fn = slot_of(object, entered ? slot_cursor_entered : slot_cursor_exited);
    return fn && call_void(fn, object) ? MenuResult::ok : MenuResult::failed;
}

MenuResult menu_add_label(Owner owner, const char* screen, const char* parent_path, const char* name, const char* text,
                          int x, int y, int w, int h) {
    const std::string shown = text ? ui_text(text) : std::string(); // "$KEY" translated (b0.5.43)
    if (world_py_owner(owner)) {
        if (!screen || !*screen || !name || !*name) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_add_label);
        lw.str(screen); lw.str(parent_path ? parent_path : ""); lw.str(name); lw.str(shown);
        lw.i32(x); lw.i32(y); lw.i32(w); lw.i32(h);
        send_menu_op(lw, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    return add_panel(NewKind::label, owner, screen, parent_path, name, text ? shown.c_str() : nullptr, x, y, w, h);
}

MenuResult menu_add_button(Owner owner, const char* screen, const char* parent_path, const char* name, const char* text,
                           int x, int y, int w, int h) {
    const std::string shown = text ? ui_text(text) : std::string(); // "$KEY" translated (b0.5.43)
    if (world_py_owner(owner)) {
        if (!screen || !*screen || !name || !*name) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_add_button);
        lw.str(screen); lw.str(parent_path ? parent_path : ""); lw.str(name); lw.str(shown);
        lw.i32(x); lw.i32(y); lw.i32(w); lw.i32(h);
        send_menu_op(lw, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    return add_panel(NewKind::button, owner, screen, parent_path, name, text ? shown.c_str() : nullptr, x, y, w, h);
}

MenuResult menu_add_image(Owner owner, const char* screen, const char* parent_path, const char* name, const char* image,
                          int x, int y, int w, int h) {
    if (world_py_owner(owner)) {
        if (!screen || !*screen || !name || !*name || !image || !*image) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_add_image);
        lw.str(screen); lw.str(parent_path ? parent_path : ""); lw.str(name); lw.str(image);
        lw.i32(x); lw.i32(y); lw.i32(w); lw.i32(h);
        send_menu_op(lw, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    return add_panel(NewKind::image, owner, screen, parent_path, name, image, x, y, w, h);
}

MenuResult menu_remove(Owner owner, const char* screen, const char* path) {
    if (world_py_owner(owner)) {
        if (!screen || !*screen || !path || !*path) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_remove);
        lw.str(screen); lw.str(path);
        send_menu_op(lw, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    auto& v = added();
    for (auto it = v.begin(); it != v.end(); ++it) {
        if (it->object != object || it->owner != owner) continue;
        const bool ok = alive(*it) && destroy(object);
        v.erase(it);
        return ok ? MenuResult::ok : MenuResult::failed;
    }
    return MenuResult::wrong_kind; // only panels this mod added can be removed
}

MenuResult menu_add_text_entry(Owner owner, const char* screen, const char* parent_path, const char* name, const char* text,
                               int x, int y, int w, int h, bool multiline) {
    if (world_py_owner(owner)) {
        if (!screen || !*screen || !name || !*name) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_add_text_entry);
        lw.str(screen); lw.str(parent_path ? parent_path : ""); lw.str(name); lw.str(text ? text : "");
        lw.i32(x); lw.i32(y); lw.i32(w); lw.i32(h); lw.u8(multiline ? 1u : 0u);
        send_menu_op(lw, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    return add_panel(NewKind::entry, owner, screen, parent_path, name, text ? text : "", x, y, w, h, multiline);
}

// ---------------------------------------------------------------- restyling (b0.5.37)
namespace {
// Panel (vgui_controls; the same code in client.dll and GameUI.dll): +0x20 foreground color, +0x24
// background color (R, G, B, A bytes), +0x29 "paint background". Slots: 50 SetBgColor, 51 SetFgColor
// (Label's override also colors its text image), 63 SetPaintBackgroundEnabled, 6 Repaint. Label (and
// Button): 118 SetFont(HFont) (its text image's font, then Repaint), 119 GetFont. TextEntry has no
// SetFont in this version: its constructor sets the font at +0x124 and its painting reads it there.
// A game screen sets its panels' colors and fonts when it applies its scheme (usually once, sometimes
// again): kept styles are checked at every paint and set again where they differ.
constexpr std::size_t panel_fg = 0x20, panel_bg = 0x24, panel_paint_bg = 0x29, label_alignment = 0x58, label_inset_x = 0x88,
                      button_focus_rect = 0xED, entry_font = 0x124, entry_multiline = 0xb1;
constexpr int slot_repaint = 6, slot_set_bg = 50, slot_set_fg = 51, slot_paint_border = 62, slot_paint_bg = 63,
              slot_paint_panel = 98, slot_set_alignment = 111, slot_set_inset = 112, slot_set_font = 118, slot_get_font = 119;
constexpr std::size_t panel_paint_border = 0x28;
// vgui2::Label::SetContentAlignment (slot 111 in client.dll and GameUI.dll):
//   mov eax,[esp+4]; mov edx,[ecx]; mov [ecx+58h],eax; call [edx+18h]; ret 4
const unsigned char code_set_alignment[15] = {
    0x8B, 0x44, 0x24, 0x04, 0x8B, 0x11, 0x89, 0x41, 0x58, 0xFF, 0x52, 0x18, 0xC2, 0x04, 0x00};
// vgui2::Label::SetTextInset (slot 112 in client.dll and GameUI.dll):
//   mov eax,[esp+4]; push esi; mov esi,ecx; mov ecx,[esp+0Ch]; lea edx,[esp+0Ch]; mov ...
const unsigned char code_set_inset[16] = {
    0x8B, 0x44, 0x24, 0x04, 0x56, 0x8B, 0xF1, 0x8B, 0x4C, 0x24, 0x0C, 0x8D, 0x54, 0x24, 0x0C, 0x89};
// vgui2::Button::Paint (slot 98 in client.dll and GameUI.dll):
//   sub esp,18h; push esi; mov esi,ecx; call Label::Paint; ... mov al,[esi+0EDh]; test al,al
// Clearing [object + 0xED] (m_bShouldPaintFocusRect) removes the legacy black dotted focus box.
const unsigned char code_btn_paint_head[7] = {0x83, 0xEC, 0x18, 0x56, 0x8B, 0xF1, 0xE8};
const unsigned char code_btn_paint_tail[44] = {
    0x8B, 0x06, 0x8B, 0xCE, 0xFF, 0x90, 0xE0, 0x00, 0x00, 0x00, 0x84, 0xC0, 0x0F, 0x84, 0xB0, 0x00, 0x00, 0x00,
    0x8B, 0x16, 0x8B, 0xCE, 0xFF, 0x92, 0xBC, 0x00, 0x00, 0x00, 0x84, 0xC0, 0x0F, 0x84, 0x9E, 0x00, 0x00, 0x00,
    0x8A, 0x86, 0xED, 0x00, 0x00, 0x00, 0x84, 0xC0};
// Panel::SetPaintBorderEnabled: mov al,[esp+4]; mov [ecx+28h],al; ret 4
const unsigned char code_paint_border[10] = {0x8A, 0x44, 0x24, 0x04, 0x88, 0x41, 0x28, 0xC2, 0x04, 0x00};
// Panel::Repaint: push ebx; push esi; mov esi,ecx; push edi; mov byte [esi+18h],1; call
const unsigned char code_repaint[10] = {0x53, 0x56, 0x8B, 0xF1, 0x57, 0xC6, 0x46, 0x18, 0x01, 0xE8};
// Panel::SetBgColor / SetFgColor: mov eax,[esp+4]; mov [ecx+24h / 20h],eax; ret 4
const unsigned char code_set_bg[10] = {0x8B, 0x44, 0x24, 0x04, 0x89, 0x41, 0x24, 0xC2, 0x04, 0x00};
const unsigned char code_set_fg[10] = {0x8B, 0x44, 0x24, 0x04, 0x89, 0x41, 0x20, 0xC2, 0x04, 0x00};
// Label::SetFgColor: push ecx; push ebx; push esi; mov esi,ecx; lea ecx,[esp+8]; push ecx; mov ecx,esi; mov eax,[esi]; call [eax+0D4h]
const unsigned char code_label_set_fg[20] = {0x51, 0x53, 0x56, 0x8B, 0xF1, 0x8D, 0x4C, 0x24, 0x08, 0x51, 0x8B, 0xCE, 0x8B, 0x06, 0xFF, 0x90, 0xD4, 0x00, 0x00, 0x00};
// Panel::SetPaintBackgroundEnabled: mov al,[esp+4]; mov [ecx+29h],al; ret 4
const unsigned char code_paint_bg[10] = {0x8A, 0x44, 0x24, 0x04, 0x88, 0x41, 0x29, 0xC2, 0x04, 0x00};
// Label::SetFont: mov edx,[esp+4]; push esi; mov esi,ecx; push edx; mov ecx,[esi+5Ch]; mov eax,[ecx]; call [eax+78h]; mov eax,[esi]; mov ecx,esi; call [eax+18h]
const unsigned char code_set_font[23] = {0x8B, 0x54, 0x24, 0x04, 0x56, 0x8B, 0xF1, 0x52, 0x8B, 0x4E, 0x5C, 0x8B,
                                         0x01, 0xFF, 0x50, 0x78, 0x8B, 0x06, 0x8B, 0xCE, 0xFF, 0x50, 0x18};
// Label::GetFont: mov ecx,[ecx+5Ch]; mov eax,[ecx]; jmp [eax+7Ch]
const unsigned char code_get_font[8] = {0x8B, 0x49, 0x5C, 0x8B, 0x01, 0xFF, 0x60, 0x7C};
constexpr std::size_t max_styles = 512;

typedef void (__fastcall* SetU32Fn)(void*, void*, std::uint32_t);
typedef std::uint32_t (__fastcall* GetU32Fn)(void*, void*);
bool call_u32(void* fn, void* object, std::uint32_t value) {
    __try { reinterpret_cast<SetU32Fn>(fn)(object, nullptr, value); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool call_get_u32(void* fn, void* object, std::uint32_t& out) {
    __try { out = reinterpret_cast<GetU32Fn>(fn)(object, nullptr); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool read_u32(const void* object, std::size_t offset, std::uint32_t& out) {
    __try { out = *reinterpret_cast<const std::uint32_t*>(static_cast<const unsigned char*>(object) + offset); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool read_byte(const void* object, std::size_t offset, unsigned char& out) {
    __try { out = *(static_cast<const unsigned char*>(object) + offset); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool write_u32(void* object, std::size_t offset, std::uint32_t value) {
    __try { *reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(object) + offset) = value; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

struct Style {
    Owner owner; void* object; const void* vtable; Kind kind;
    bool fg_set, bg_set, font_set, border_set, border; // border: its outline drawn (b0.5.37)
    bool old_border, seen_border;
    bool align_set, clear_focus_rect, old_focus_rect_saved;
    unsigned char old_focus_rect;
    int align, old_align, seen_align;
    std::uint32_t fg, bg, font;             // wanted (colors in the panel's byte order)
    std::uint32_t old_fg, old_bg, old_font; // the game's own (also what the game set since: a panel that
    bool old_paint_bg;                      // applies its scheme after it was restyled)
    std::uint32_t seen_fg, seen_bg, seen_font; // what the panel held after BLSE last looked or set it
    bool seen_paint_bg;
};
std::vector<Style>& styles() { static std::vector<Style> v; return v; }

const void* without_sounds(const void* vtable); // C33: a sound copy's original vtable
bool style_alive(const Style& s) {
    if (!s.object || without_sounds(pointer_at(s.object, 0)) != without_sounds(s.vtable)) return false;
    void* vpanel = pointer_at(s.object, panel_vpanel);
    return vpanel && pointer_at(vpanel, vp_client) == s.object;
}
bool has_font(Kind k) { return k == kind_label || k == kind_button || k == kind_entry; }
bool get_font(void* object, Kind k, std::uint32_t& font) {
    if (k == kind_entry) return read_u32(object, entry_font, font);
    void* fn = slot_of(object, slot_get_font);
    return code_is(fn, code_get_font, sizeof(code_get_font)) && call_get_u32(fn, object, font);
}
bool put_font(void* object, Kind k, std::uint32_t font) {
    if (k == kind_entry) {
        void* repaint = slot_of(object, slot_repaint);
        return code_is(repaint, code_repaint, sizeof(code_repaint)) && write_u32(object, entry_font, font) && call_void(repaint, object);
    }
    void* fn = slot_of(object, slot_set_font);
    return code_is(fn, code_set_font, sizeof(code_set_font)) && call_u32(fn, object, font);
}
bool put_fg(void* object, std::uint32_t color) {
    void* fn = slot_of(object, slot_set_fg);
    if (!code_is(fn, code_set_fg, sizeof(code_set_fg)) && !code_is(fn, code_label_set_fg, sizeof(code_label_set_fg))) return false;
    return call_u32(fn, object, color);
}
bool put_bg(void* object, std::uint32_t color, bool paint) {
    void* fn = slot_of(object, slot_set_bg);
    void* enable = slot_of(object, slot_paint_bg);
    return code_is(fn, code_set_bg, sizeof(code_set_bg)) && code_is(enable, code_paint_bg, sizeof(code_paint_bg)) &&
           call_u32(fn, object, color) && call_bool(enable, object, paint);
}
bool can_clear_focus_box(void* object, Kind k) {
    void* paint_fn = (k == kind_button) ? slot_of(object, slot_paint_panel) : nullptr;
    return paint_fn && code_is(paint_fn, code_btn_paint_head, sizeof(code_btn_paint_head)) &&
           code_is(static_cast<unsigned char*>(paint_fn) + 0x0B, code_btn_paint_tail, sizeof(code_btn_paint_tail));
}
bool put_alignment(void* object, int align) {
    void* fn = slot_of(object, slot_set_alignment);
    if (!code_is(fn, code_set_alignment, sizeof(code_set_alignment))) return false;
    void* inset_fn = (align == 1 || align == 4 || align == 7) ? slot_of(object, slot_set_inset) : nullptr;
    if (inset_fn && !code_is(inset_fn, code_set_inset, sizeof(code_set_inset))) inset_fn = nullptr;
    typedef void(__fastcall* SetAlignFn)(void*, void*, int);
    typedef void(__fastcall* SetInsetFn)(void*, void*, int, int);
    __try {
        if (inset_fn) reinterpret_cast<SetInsetFn>(inset_fn)(object, nullptr, 0, 0);
        reinterpret_cast<SetAlignFn>(fn)(object, nullptr, align);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool write_byte(void* object, std::size_t offset, unsigned char value) {
    __try { *(static_cast<unsigned char*>(object) + offset) = value; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Sets what differs from the style; false if a function's code differs.
// A value that differs from what BLSE last saw was set by the game (its scheme, applied after the
// panel was restyled, e.g. a new window's first paint): that is its own look, given back on reset.
bool apply_style(Style& s) {
    std::uint32_t now = 0;
    if (read_u32(s.object, panel_fg, now)) {
        if (now != s.seen_fg) { s.old_fg = now; s.seen_fg = now; }
        if (s.fg_set && now != s.fg) {
            if (!put_fg(s.object, s.fg)) return false;
            s.seen_fg = s.fg;
        }
    }
    unsigned char painted = 0;
    if (read_u32(s.object, panel_bg, now) && read_byte(s.object, panel_paint_bg, painted)) {
        if (now != s.seen_bg || (painted != 0) != s.seen_paint_bg) {
            s.old_bg = s.seen_bg = now;
            s.old_paint_bg = s.seen_paint_bg = painted != 0;
        }
        const bool paint = (s.bg >> 24) != 0; // alpha 0: no background
        if (s.bg_set && (now != s.bg || (painted != 0) != paint)) {
            if (!put_bg(s.object, s.bg, paint)) return false;
            s.seen_bg = s.bg;
            s.seen_paint_bg = paint;
        }
    }
    unsigned char outlined = 0;
    if (read_byte(s.object, panel_paint_border, outlined)) {
        if ((outlined != 0) != s.seen_border) s.old_border = s.seen_border = outlined != 0;
        if (s.border_set && (outlined != 0) != s.border) {
            void* fn = slot_of(s.object, slot_paint_border);
            if (!code_is(fn, code_paint_border, sizeof(code_paint_border)) || !call_bool(fn, s.object, s.border)) return false;
            s.seen_border = s.border;
        }
    }
    if (has_font(s.kind) && get_font(s.object, s.kind, now)) {
        if (now != s.seen_font) { s.old_font = now; s.seen_font = now; }
        if (s.font_set && now != s.font) {
            if (!put_font(s.object, s.kind, s.font)) return false;
            s.seen_font = s.font;
        }
    }
    if ((s.kind == kind_label || s.kind == kind_button) && s.align_set && read_u32(s.object, label_alignment, now)) {
        const int cur_align = static_cast<int>(now);
        if (cur_align != s.seen_align) { s.old_align = s.seen_align = cur_align; }
        std::uint32_t inset_x = 0;
        const bool centered = (s.align == 1 || s.align == 4 || s.align == 7);
        const bool bad_inset = centered && read_u32(s.object, label_inset_x, inset_x) && inset_x != 0;
        if (cur_align != s.align || bad_inset) {
            if (!put_alignment(s.object, s.align)) return false;
            s.seen_align = s.align;
        }
    }
    if (s.clear_focus_rect && s.kind == kind_button) {
        unsigned char focus_rect = 0;
        if (read_byte(s.object, button_focus_rect, focus_rect) && focus_rect != 0)
            write_byte(s.object, button_focus_rect, 0);
    }
    return true;
}
void restore_style(const Style& s) {
    if (!style_alive(s)) return;
    if (s.fg_set) put_fg(s.object, s.old_fg);
    if (s.bg_set) put_bg(s.object, s.old_bg, s.old_paint_bg);
    if (s.font_set) put_font(s.object, s.kind, s.old_font);
    if (s.align_set && (s.kind == kind_label || s.kind == kind_button)) put_alignment(s.object, s.old_align);
    if (s.clear_focus_rect && s.old_focus_rect_saved && s.kind == kind_button) write_byte(s.object, button_focus_rect, s.old_focus_rect);
    if (s.border_set) {
        void* fn = slot_of(s.object, slot_paint_border);
        if (code_is(fn, code_paint_border, sizeof(code_paint_border))) call_bool(fn, s.object, s.old_border);
    }
}
// The style of a panel (with the game's own values the first time).
Style* style_for(Owner owner, void* object, Kind k) {
    auto& v = styles();
    for (auto& s : v) {
        if (s.object != object) continue;
        if (style_alive(s)) { s.owner = owner; return &s; } // the latest change wins, as with items
        s.object = nullptr; // another panel in the memory of a gone one
    }
    v.erase(std::remove_if(v.begin(), v.end(), [](const Style& s) { return !s.object; }), v.end());
    if (v.size() >= max_styles) return nullptr;
    Style s = {};
    s.owner = owner;
    s.object = object;
    s.vtable = pointer_at(object, 0);
    s.kind = k;
    unsigned char painted = 0;
    if (!read_u32(object, panel_fg, s.old_fg) || !read_u32(object, panel_bg, s.old_bg) || !read_byte(object, panel_paint_bg, painted))
        return nullptr;
    s.old_paint_bg = painted != 0;
    if (has_font(k)) get_font(object, k, s.old_font);
    s.seen_fg = s.old_fg;
    s.seen_bg = s.old_bg;
    s.seen_paint_bg = s.old_paint_bg;
    s.seen_font = s.old_font;
    unsigned char outlined = 0;
    read_byte(object, panel_paint_border, outlined);
    s.old_border = s.seen_border = outlined != 0;
    std::uint32_t raw_align = 0;
    if ((k == kind_label || k == kind_button) && read_u32(object, label_alignment, raw_align)) {
        s.old_align = s.seen_align = static_cast<int>(raw_align);
    }
    v.push_back(s);
    return &v.back();
}
MenuResult styled_panel(const char* screen, const char* path, void*& object, Kind& k) {
    unsigned vpanel = 0;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    k = kind_of(object);
    return k == kind_other ? MenuResult::wrong_kind : MenuResult::ok;
}

// The hint of a text field BLSE added, drawn by its Paint (slot 98 of BLSE's copy).
void draw_hint(void* self, const std::wstring& hint) {
    if (int_at(self, entry_length) != 0) return; // not empty
    std::uint32_t font = 0, fg = 0;
    unsigned char multi = 0;
    Raw r = {};
    void* vpanel = pointer_at(self, panel_vpanel);
    if (!read_u32(self, entry_font, font) || !read_u32(self, panel_fg, fg) || !read_byte(self, entry_multiline, multi) || !vpanel ||
        !read_vpanel(static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(vpanel)), r))
        return;
    const int tall = hud_font_tall(font);
    if (tall <= 0) return;
    const std::uint32_t rgba = panel_to_rgba(fg);
    const std::uint32_t faint = (rgba & 0xFFFFFF00u) | ((rgba & 0xFF) / 3);
    const int y = multi ? 2 : (r.h - tall) / 2;
    hud_draw_text(font, faint, 4, y > 0 ? y : 0, hint.c_str(), static_cast<int>(hint.size()));
}
}

namespace {
void __fastcall on_entry_paint(void* self, void*) {
    try {
        for (const auto& a : added()) {
            if (a.object != self) continue;
            if (!a.hint.empty()) draw_hint(self, a.hint);
            break;
        }
    } catch (...) {}
}
}

std::uint32_t rgba_to_panel(std::uint32_t rgba) {
    return ((rgba >> 24) & 0xFF) | (((rgba >> 16) & 0xFF) << 8) | (((rgba >> 8) & 0xFF) << 16) | ((rgba & 0xFF) << 24);
}
std::uint32_t panel_to_rgba(std::uint32_t c) {
    return ((c & 0xFF) << 24) | (((c >> 8) & 0xFF) << 16) | (((c >> 16) & 0xFF) << 8) | ((c >> 24) & 0xFF);
}

MenuResult menu_set_colors(Owner owner, const char* screen, const char* path, const std::uint32_t* fg, const std::uint32_t* bg) {
    if (!fg && !bg) return MenuResult::failed;
    if (world_py_owner(owner)) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter w;
        w.u8(mop_set_colors);
        w.str(screen); w.str(path ? path : "");
        w.u8((fg ? 1u : 0u) | (bg ? 2u : 0u));
        w.u32(fg ? *fg : 0u);
        w.u32(bg ? *bg : 0u);
        send_menu_op(w, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    if (path && std::strcmp(path, "__title") == 0) {
        if (!fg) return MenuResult::failed;
        unsigned vpanel = 0;
        const MenuResult found = locate(screen, "", vpanel);
        if (found != MenuResult::ok) return found;
        Raw r = {};
        if (!read_vpanel(vpanel, r) || !r.object || !rtti_derives_from(r.object, ".?AVFrame@vgui2@@"))
            return MenuResult::wrong_kind;
        const std::uint32_t col = rgba_to_panel(*fg);
        return write_frame_title_color(r.object, col) ? MenuResult::ok : MenuResult::failed;
    }
    void* object = nullptr;
    Kind k = kind_other;
    const MenuResult found = styled_panel(screen, path, object, k);
    if (found != MenuResult::ok) return found;
    Style* s = nullptr;
    try { s = style_for(owner, object, k); } catch (...) { return MenuResult::failed; }
    if (!s) return MenuResult::failed;
    if (fg) { s->fg_set = true; s->fg = rgba_to_panel(*fg); }
    if (bg) { s->bg_set = true; s->bg = rgba_to_panel(*bg); }
    return apply_style(*s) ? MenuResult::ok : MenuResult::failed;
}

MenuResult menu_set_border(Owner owner, const char* screen, const char* path, bool visible) {
    if (world_py_owner(owner)) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter w;
        w.u8(mop_set_border);
        w.str(screen); w.str(path ? path : ""); w.u8(visible ? 1u : 0u);
        send_menu_op(w, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    void* object = nullptr;
    Kind k = kind_other;
    const MenuResult found = styled_panel(screen, path, object, k);
    if (found != MenuResult::ok) return found;
    Style* s = nullptr;
    try { s = style_for(owner, object, k); } catch (...) { return MenuResult::failed; }
    if (!s) return MenuResult::failed;
    s->border_set = true;
    s->border = visible;
    return apply_style(*s) ? MenuResult::ok : MenuResult::failed;
}

MenuResult menu_set_alignment(Owner owner, const char* screen, const char* path, int align) {
    if (align < 0 || align > 8) return MenuResult::failed;
    if (world_py_owner(owner)) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter w;
        w.u8(mop_set_alignment);
        w.str(screen); w.str(path ? path : ""); w.i32(align);
        send_menu_op(w, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    void* object = nullptr;
    Kind k = kind_other;
    const MenuResult found = styled_panel(screen, path, object, k);
    if (found != MenuResult::ok) return found;
    if (k != kind_label && k != kind_button) return MenuResult::not_label;
    void* fn = slot_of(object, slot_set_alignment);
    if (!code_is(fn, code_set_alignment, sizeof(code_set_alignment))) return MenuResult::failed;
    Style* s = nullptr;
    try { s = style_for(owner, object, k); } catch (...) { return MenuResult::failed; }
    if (!s) return MenuResult::failed;
    s->align_set = true;
    s->align = align;
    if (can_clear_focus_box(object, k)) {
        if (!s->old_focus_rect_saved) {
            unsigned char cur_fr = 0;
            if (read_byte(object, button_focus_rect, cur_fr)) {
                s->old_focus_rect = cur_fr;
                s->old_focus_rect_saved = true;
            }
        }
        s->clear_focus_rect = true;
    }
    // Apply immediately (including SetTextInset(0,0) for centered alignments), and let apply_style()
    // keep it enforced whenever PropertySheet::PerformLayout resets PageTab alignment back to west.
    if (!put_alignment(object, align)) return MenuResult::failed;
    s->seen_align = align;
    if (s->clear_focus_rect) write_byte(object, button_focus_rect, 0);
    return MenuResult::ok;
}

namespace {
MenuResult send_model_center_x(const char* screen, const char* path, float center_x_norm) {
    if (!screen || !*screen) return MenuResult::failed;
    LinkWriter w;
    w.u8(mop_set_model_center_x);
    w.str(screen); w.str(path ? path : ""); w.f32(center_x_norm);
    send_menu_op(w, screen);
    return split_linked() ? MenuResult::ok : MenuResult::failed;
}
}

MenuResult menu_set_model_center_x(Owner owner, const char* screen, const char* path, float center_x_norm) {
    if (!(center_x_norm >= 0.0f && center_x_norm <= 1.0f)) return MenuResult::failed;
    if (world_py_owner(owner)) return send_model_center_x(screen, path, center_x_norm);
    (void)owner;
    unsigned vpanel = 0;
    const MenuResult found = locate(screen, path, vpanel);
    if (found != MenuResult::ok) return found;
    Raw r = {};
    if (!read_vpanel(vpanel, r) || !r.object) return MenuResult::failed;
    if (!rtti_derives_from(r.object, ".?AVCStudiomodelPanel@@")) return MenuResult::wrong_kind;
    // CStudiomodelPanel::Paint (client.dll 0x1018B5C0): off-axis frustum with half-FOV 20 deg
    // (tan(20 deg) = 0.36397023426620234), translating model by (+0x60, +0x64, +0x68) when *(+0x5C) != 0.
    constexpr float kTan20 = 0.36397023426620234f;
    __try {
        auto* p = static_cast<unsigned char*>(r.object);
        if (*(p + 0x5C) == 0) return MenuResult::failed;
        const float cam_z = *reinterpret_cast<const float*>(p + 0x68);
        if (!(cam_z < -10.0f && cam_z > -600.0f)) return MenuResult::failed;
        const float cam_x = (center_x_norm * 2.0f - 1.0f) * (-cam_z) * kTan20;
        *reinterpret_cast<float*>(p + 0x60) = cam_x;
        return MenuResult::ok;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return MenuResult::failed;
    }
}

MenuResult menu_set_font(Owner owner, const char* screen, const char* path, const char* face, int size, int weight) {
    if (!valid_font_face(face) || size < 6 || size > 128 || weight < 100 || weight > 900) return MenuResult::failed;
    if (world_py_owner(owner)) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter w;
        w.u8(mop_set_font);
        w.str(screen); w.str(path ? path : ""); w.str(face); w.i32(size); w.i32(weight);
        send_menu_op(w, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    void* object = nullptr;
    Kind k = kind_other;
    const MenuResult found = styled_panel(screen, path, object, k);
    if (found != MenuResult::ok) return found;
    if (!has_font(k)) return MenuResult::not_label;
    std::uint32_t font = 0;
    try { font = hud_font(face, size, weight); } catch (...) { return MenuResult::failed; }
    if (!font) return MenuResult::failed;
    Style* s = nullptr;
    try { s = style_for(owner, object, k); } catch (...) { return MenuResult::failed; }
    if (!s) return MenuResult::failed;
    s->font_set = true;
    s->font = font;
    return apply_style(*s) ? MenuResult::ok : MenuResult::failed;
}

MenuResult menu_reset_style(Owner owner, const char* screen, const char* path) {
    if (world_py_owner(owner)) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter w;
        w.u8(mop_reset_style);
        w.str(screen); w.str(path ? path : "");
        send_menu_op(w, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    void* object = nullptr;
    Kind k = kind_other;
    const MenuResult found = styled_panel(screen, path, object, k);
    if (found != MenuResult::ok) return found;
    auto& v = styles();
    for (auto it = v.begin(); it != v.end(); ++it) {
        if (it->object != object || !style_alive(*it)) continue;
        if (it->owner != owner) return MenuResult::wrong_kind; // another mod's
        const Style s = *it;
        v.erase(it);
        restore_style(s);
        return MenuResult::ok;
    }
    return MenuResult::not_found; // not restyled
}

MenuResult menu_set_hint(Owner owner, const char* screen, const char* path, const char* hint_given) {
    const std::string shown = ui_text(hint_given ? hint_given : "");
    if (world_py_owner(owner)) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter w;
        w.u8(mop_set_hint);
        w.str(screen); w.str(path ? path : ""); w.str(shown);
        send_menu_op(w, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    const char* hint = shown.c_str();
    void* object = nullptr;
    unsigned vpanel = 0;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    wchar_t wide[1024];
    if (!to_wide(hint ? hint : "", wide) || std::wcslen(wide) > 255) return MenuResult::failed;
    for (auto& a : added()) {
        if (a.object != object || !alive(a)) continue;
        if (a.owner != owner || a.vtable != &entry_vtable[1]) break;
        if (!hints_available) return MenuResult::failed;
        try { a.hint = wide; } catch (...) { return MenuResult::failed; }
        void* repaint = slot_of(object, slot_repaint);
        if (code_is(repaint, code_repaint, sizeof(code_repaint))) call_void(repaint, object);
        return MenuResult::ok;
    }
    return MenuResult::wrong_kind; // only text fields this mod added
}

std::size_t menu_style_count() { return styles().size(); }

// ---------------------------------------------------------------- mods' own windows (b0.5.36)
namespace {
bool valid_window_name(const char* name) {
    if (!name || !*name || std::strlen(name) > 63) return false;
    for (const char* p = name; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) return false;
    return true;
}
bool show_panel(unsigned vpanel, bool visible) {
    void* fn = slot_of(vgui_panels(), slot_set_visible);
    return fn && call_set_visible(fn, vgui_panels(), vpanel, visible);
}
// Shows or hides a mod's window. One that was hidden comes back behind the game's own full-screen panel, which
// then gets the mouse instead of the X, check boxes, lists and text fields.
// So it is brought to the front, as when it was made. IPanel slot 19 MoveToFront(vpanel) (vgui2.dll 0x14c40:
// mov ecx,[esp+4]; mov eax,[ecx]; call [eax+68h]; ret 4). One that is shown already keeps its place.
bool show_window(Window& w, bool visible) {
    static const unsigned char code_to_front[12] = {0x8B, 0x4C, 0x24, 0x04, 0x8B, 0x01, 0xFF, 0x50, 0x68, 0xC2, 0x04, 0x00};
    const unsigned vpanel = window_vpanel(w);
    Raw r = {};
    const bool was = read_vpanel(vpanel, r) && r.visible;
    if (!show_panel(vpanel, visible)) return false;
    w.shown = visible;
    void* fn = visible && !was ? slot_of(vgui_panels(), 19) : nullptr;
    if (fn && code_is(fn, code_to_front, sizeof(code_to_front))) call_pointer(fn, vgui_panels(), reinterpret_cast<void*>(static_cast<std::uintptr_t>(vpanel)));
    return true;
}
// Forgets the panels added inside a window (they go with it) and the window.
void forget_window(const std::string& name) {
    auto& v = added();
    for (auto it = v.begin(); it != v.end();) it = !_stricmp(it->screen.c_str(), name.c_str()) ? v.erase(it) : it + 1;
    auto& ws = windows();
    for (auto it = ws.begin(); it != ws.end();) it = !_stricmp(it->name.c_str(), name.c_str()) ? ws.erase(it) : it + 1;
}
}

MenuResult window_create(Owner owner, const char* name, const char* title_given, int x, int y, int w, int h) {
    if (world_py_owner(owner)) {
        const std::string shown = ui_text(title_given ? title_given : "");
        if (!valid_window_name(name) || w <= 0 || h <= 0) return MenuResult::failed;
        if (!world_has_window(name)) mirrored_windows().push_back(name);
        LinkWriter lw;
        lw.u8(mop_window_create);
        lw.str(name); lw.str(shown); lw.i32(x); lw.i32(y); lw.i32(w); lw.i32(h);
        send_menu_op(lw, name);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    if (split_refuse_window_feature("menus", "this is the world process of the split; menus live in the game window's process")) return MenuResult::failed;
    const std::string shown = ui_text(title_given ? title_given : "");
    const char* title = shown.c_str();
    if (!valid_window_name(name) || w <= 0 || h <= 0) return MenuResult::failed;
    if (!on_menu_thread() || !vgui_panels()) return MenuResult::failed;
    if (Window* existing = window_named(name)) {
        if (existing->owner != owner) return MenuResult::wrong_kind; // another mod's window
        const MenuResult t = set_title(existing->object, title);
        const MenuResult m = move(vgui_panels(), window_vpanel(*existing), x, y, w, h);
        // Shown again if the player closed it (b0.5.37).
        show_window(*existing, true);
        return t != MenuResult::ok ? t : m;
    }
    try { forget_window(name); } catch (...) {} // a window of that name that is gone
    HMODULE client = GetModuleHandleW(L"client.dll");
    if (!client) return MenuResult::failed;
    auto* base = reinterpret_cast<unsigned char*>(client);
    void* make = base + rva_frame_ctor;
    if (!code_is(base + rva_operator_new, reinterpret_cast<const unsigned char*>("\xE9"), 1) ||
        !code_is(make, code_frame_ctor, sizeof(code_frame_ctor)) ||
        !prepare_vtable(base, rva_frame_vtable, frame_vtable, frame_slots, frame_type))
        return MenuResult::failed;
    try { windows().reserve(windows().size() + 1); } catch (...) { return MenuResult::failed; }
    void* memory = call_new(base + rva_operator_new, frame_size);
    if (!memory) return MenuResult::failed;
    void* frame = call_frame_ctor(make, memory, name);
    if (!frame || !set_vtable(frame, &frame_vtable[1])) return MenuResult::failed;
    {
        auto& all = windows(); // an earlier window at this address is gone
        all.erase(std::remove_if(all.begin(), all.end(), [frame](const Window& x) { return x.object == frame; }), all.end());
    }
    windows().push_back({name, owner, frame, true});
    const unsigned vpanel = window_vpanel(windows().back());
    const MenuResult t = set_title(frame, title);
    const MenuResult m = move(vgui_panels(), vpanel, x, y, w, h);
    show_panel(vpanel, true);
    return t != MenuResult::ok ? t : m;
}

MenuResult window_show(Owner owner, const char* name, bool visible) {
    if (world_py_owner(owner)) {
        if (!valid_window_name(name)) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_window_show);
        lw.str(name); lw.u8(visible ? 1u : 0u);
        send_menu_op(lw, name);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    if (split_refuse_window_feature("menus", "this is the world process of the split; menus live in the game window's process")) return MenuResult::failed;
    if (!on_menu_thread() || !vgui_panels()) return MenuResult::failed;
    Window* w = window_named(name);
    if (!w) return MenuResult::not_open;
    if (w->owner != owner) return MenuResult::wrong_kind;
    return show_window(*w, visible) ? MenuResult::ok : MenuResult::failed;
}

MenuResult window_remove(Owner owner, const char* name) {
    if (world_py_owner(owner)) {
        if (!valid_window_name(name)) return MenuResult::failed;
        const std::string key = menu_lower(name);
        auto& mw = mirrored_windows();
        for (auto it = mw.begin(); it != mw.end();) it = menu_lower(it->c_str()) == key ? mw.erase(it) : it + 1;
        auto& rep = world_window_replay();
        for (auto it = rep.begin(); it != rep.end();) it = it->window == key ? rep.erase(it) : it + 1;
        mirrored_panels().erase(key);
        mirrored_values().erase(key);
        LinkWriter lw;
        lw.u8(mop_window_remove);
        lw.str(name);
        send_menu_op(lw);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    if (split_refuse_window_feature("menus", "this is the world process of the split; menus live in the game window's process")) return MenuResult::failed;
    if (!on_menu_thread() || !vgui_panels()) return MenuResult::failed;
    Window* w = window_named(name);
    if (!w) return MenuResult::not_open;
    if (w->owner != owner) return MenuResult::wrong_kind;
    const std::string gone = w->name;
    const bool ok = destroy(w->object); // its children (the panels added in it) go with it
    try { forget_window(gone); } catch (...) {}
    return ok ? MenuResult::ok : MenuResult::failed;
}

bool mod_window_shown() {
    for (const auto& w : windows()) if (w.shown) return true; // kept up to date by menu_tick
    return false;
}

std::vector<std::string> window_names() {
    if (split_role() == split_world) return mirrored_windows();
    std::vector<std::string> out;
    for (const auto& w : windows()) if (window_alive(w)) out.push_back(w.name);
    return out;
}

namespace {
// Owners whose panels go at the next paint: they were removed off the main thread (a plugin that
// crashed elsewhere), where destroying VGUI panels would race the game's painting.
std::mutex removal_lock;
std::vector<Owner> removals;
std::atomic<bool> has_pending_removals{false};
}

void remove_menu_labels(Owner owner) {
    menu_unblock_owner(owner); // plain data: also before menus are installed (a plugin loading)
    if (world_py_owner(owner)) {
        for (const auto& wn : mirrored_windows()) {
            const std::string wk = menu_lower(wn.c_str());
            mirrored_panels().erase(wk);
            mirrored_values().erase(wk);
        }
        world_window_replay().clear();
        mirrored_windows().clear();
        if (split_linked()) {
            LinkWriter w;
            w.u8(mop_owner_gone);
            split_bridge_send("menu", w);
        }
        return;
    }
    if (!on_menu_thread()) {
        if (!vgui_panels()) return; // menus not installed: nothing was added
        try {
            std::lock_guard<std::mutex> hold(removal_lock);
            removals.push_back(owner);
            has_pending_removals.store(true, std::memory_order_release);
        } catch (...) {}
        return;
    }
    // Its restyled panels get the game's look back (b0.5.37).
    {
        auto& st = styles();
        std::vector<Style> mine;
        for (auto it = st.begin(); it != st.end();) {
            if (it->owner != owner) { ++it; continue; }
            try { mine.push_back(*it); } catch (...) {}
            it = st.erase(it);
        }
        for (const auto& s : mine) restore_style(s);
    }
    auto& v = added();
    // Newest first (b0.5.46): rows and controls inside a mod's own panels go before their parents.
    for (std::size_t k = v.size(); k-- > 0;) {
        if (v[k].owner != owner) continue;
        if (alive(v[k])) destroy(v[k].object);
        v.erase(v.begin() + static_cast<std::ptrdiff_t>(k));
    }
    // Its windows too (b0.5.36), with whatever other mods added in them.
    std::vector<std::string> names;
    for (const auto& w : windows()) if (w.owner == owner) names.push_back(w.name);
    for (const auto& n : names) {
        if (Window* w = window_named(n.c_str())) destroy(w->object);
        try { forget_window(n); } catch (...) {}
    }
}

// ---------------------------------------------------------------- engine restart
namespace {
// CHLClient (client.dll's VClient008): vtable rva 0x233f44, slot 1 Shutdown() (thiscall, no
// arguments, rva 0xcb990): mov eax,[rva 0x2c37a0]; push esi; push edi; mov esi,ecx; mov edi,[eax].
constexpr std::uint32_t rva_client_vtable = 0x233f44, rva_client_shutdown = 0xcb990, rva_shutdown_operand = 0x2c37a0;
constexpr int slot_client_shutdown = 1;
typedef void (__fastcall* ClientShutdownFn)(void*, void*);
ClientShutdownFn original_client_shutdown = nullptr;
void reset_menu_sounds();
void destroy_everything() {
    auto& v = added();
    for (std::size_t k = v.size(); k-- > 0;) // newest first: rows and controls before their parents
        if (alive(v[k])) destroy(v[k].object);
    v.clear();
    for (const auto& w : windows())
        if (window_alive(w)) destroy(w.object);
    windows().clear();
    styles().clear();
    set_images().clear();
    pending_clicks.clear();
    kind_count = 0;
    reset_menu_sounds();
}
void __fastcall hook_client_shutdown(void* self, void* edx) {
    if (on_menu_thread()) {
        try { destroy_everything(); } catch (...) {}
        try { scenes_client_shutdown(); } catch (...) {} // phase 2a: scene renderables are client.dll objects
    }
    original_client_shutdown(self, edx);
}
}

const char* install_client_shutdown_hook(void* client) {
    if (!client) return "client.dll is not loaded";
    auto* base = reinterpret_cast<unsigned char*>(client);
    void** slot = reinterpret_cast<void**>(base + rva_client_vtable) + slot_client_shutdown;
    void* now = nullptr;
    __try { now = *slot; } __except (EXCEPTION_EXECUTE_HANDLER) { return "client.dll's interface is not readable"; }
    if (now == reinterpret_cast<void*>(&hook_client_shutdown)) return nullptr; // in place
    unsigned char expected[11] = {0xA1, 0, 0, 0, 0, 0x56, 0x57, 0x8B, 0xF1, 0x8B, 0x38};
    const std::uint32_t operand = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(base + rva_shutdown_operand));
    std::memcpy(expected + 1, &operand, 4);
    if (now != base + rva_client_shutdown || !code_is(now, expected, sizeof(expected))) return "client.dll's Shutdown differs from the analyzed one";
    original_client_shutdown = reinterpret_cast<ClientShutdownFn>(now);
    void* replacement = reinterpret_cast<void*>(&hook_client_shutdown);
    if (!write_protected(slot, &replacement, sizeof(replacement))) return "client.dll's interface could not be made writable";
    claim_internal_patch(slot, sizeof(void*), PatchKind::pointer, "mod panels removed before client.dll unloads", &now);
    return nullptr;
}

// ---------------------------------------------------------------- clicks the screen keeps to itself
// Bloodlines' Esc menu (CVMainMenu) takes the mouse for its own buttons: a button added to it never
// hears the click, and the click does not pass the engine's key dispatch either.
// So the left mouse button is watched at every paint while a screen is open; a click pressed and
// released over a visible button BLSE added, which the button did not receive itself, is reported
// the same way, a moment after the release (once VGUI has had the chance to deliver it).
namespace {
constexpr std::size_t vp_parent = 0x10;
constexpr DWORD click_delay_ms = 150;
DWORD pending_release = 0;
bool button_was_down = false;
float press_x = -1, press_y = -1; // where the button went down (0..1 of the screen)

bool ours_in_front() {
    DWORD pid = 0;
    HWND w = GetForegroundWindow();
    return w && GetWindowThreadProcessId(w, &pid) && pid == GetCurrentProcessId();
}

// The panel's rectangle on screen and whether it and all its parents are visible; `root` gets the
// size of the topmost panel (the screen's coordinate space).
bool screen_rect(unsigned vpanel, int& x, int& y, int& w, int& h, int& root_w, int& root_h) {
    Raw r = {};
    if (!read_vpanel(vpanel, r) || !r.visible) return false;
    x = r.x; y = r.y; w = r.w; h = r.h;
    unsigned at = vpanel;
    for (int depth = 0; depth < 32; ++depth) {
        const unsigned parent = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(pointer_at(reinterpret_cast<void*>(static_cast<std::uintptr_t>(at)), vp_parent)));
        if (!parent) {
            root_w = r.w; root_h = r.h;
            return true;
        }
        Raw p = {};
        if (!read_vpanel(parent, p) || !p.visible) return false;
        x += p.x; y += p.y;
        r = p;
        at = parent;
    }
    return false;
}

bool set_armed_ok(void* fn); // C33
void menu_sounds_tick();
bool any_button_added() {
    for (const auto& a : added()) if (a.vtable == &button_vtable[1]) return true;
    return false;
}
}

void menu_tick() {
    if (!on_menu_thread()) return;
    if (has_pending_removals.load(std::memory_order_acquire)) {
        std::vector<Owner> gone;
        try {
            std::lock_guard<std::mutex> hold(removal_lock);
            gone.swap(removals);
            has_pending_removals.store(false, std::memory_order_release);
        } catch (...) {}
        for (Owner o : gone) remove_menu_labels(o);
    }
    adopt_shown_main_menu(); // C33 test: the first main menu was never listed open
    try { menu_sounds_tick(); } catch (...) {} // C33: one quick check unless sounds or hover listeners exist
    // Panels that are gone are forgotten; clicks VGUI delivered since the last paint are published
    // (here, not inside the game's click code: a subscriber may remove the button).
    auto& v = added();
    if (!v.empty() || !pending_clicks.empty()) {
        try {
            if (!v.empty()) v.erase(std::remove_if(v.begin(), v.end(), [](const Added& a) { return !alive(a); }), v.end());
            if (!pending_clicks.empty()) {
                std::vector<void*> clicks;
                clicks.swap(pending_clicks);
                for (void* object : clicks) publish_click(object);
            }
        } catch (...) {}
    }
    // Styles: gone panels are forgotten, the others set again where the game changed them (b0.5.37).
    {
        auto& st = styles();
        if (!st.empty()) {
            for (auto it = st.begin(); it != st.end();) {
                if (!style_alive(*it)) { it = st.erase(it); continue; }
                apply_style(*it);
                ++it;
            }
        }
    }
    // Windows the player closed (their close button hides them) or the game deleted (b0.5.36).
    if (!windows().empty()) {
        try {
            std::vector<std::string> closed;
            for (auto& w : windows()) {
                if (!w.shown) continue;
                Raw r = {};
                if (window_alive(w) && read_vpanel(window_vpanel(w), r) && r.visible) continue;
                w.shown = false;
                closed.push_back(w.name);
            }
            for (const auto& n : closed) {
                if (!window_named(n.c_str())) forget_window(n); // deleted: its panels went with it
                send_windows_to_world();
                if (MessageBus* bus = menu_bus()) bus->publish(BLSE_MSG_WINDOW_CLOSED, n.data(), n.size());
            }
        } catch (...) {}
    }
    if (!v.empty()) { try { poll_widgets(); } catch (...) {} } // b0.5.46
    if (split_role() == split_screen && split_linked()) {
        if (dirty_sync_windows) {
            dirty_sync_windows = false;
            send_windows_to_world();
        }
        if (!dirty_sync_screens().empty()) {
            std::vector<std::string> screens;
            screens.swap(dirty_sync_screens());
            for (const auto& s : screens) menu_contents_bridge_sync_screen(s.c_str());
        }
    }
    if (!any_button_added()) { button_was_down = false; pending_release = 0; return; }
    const int vk = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0 && ours_in_front();
    // Buttons light up under the pointer and look pressed while the button is held over them, also
    // where the screen keeps the mouse to itself (Bloodlines' Esc menu): b0.5.36.
    float px = 0, py = 0;
    const bool pointer = ours_in_front() && cursor_position(px, py);
    for (auto& a : added()) {
        if (a.vtable != &button_vtable[1] || !alive(a)) continue;
        // Only where the screen keeps the mouse (the Esc menu): elsewhere VGUI lights its buttons up
        // itself, and pressing them from here too made a click count twice (b0.5.37).
        // (A button left lit or pressed by BLSE is released once.)
        const bool managed = !a.own_clicks && !window_named(a.screen.c_str());
        if (!managed && !a.armed && !a.pressed) continue;
        const unsigned vpanel = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(pointer_at(a.object, panel_vpanel)));
        int x = 0, y = 0, w = 0, h = 0, rw = 0, rh = 0;
        const bool over = managed && pointer && screen_rect(vpanel, x, y, w, h, rw, rh) && rw > 0 && rh > 0 &&
                          px * rw >= x && py * rh >= y && px * rw < x + w && py * rh < y + h;
        const bool pressed = over && down && press_x >= 0 && press_x * rw >= x && press_y * rh >= y && press_x * rw < x + w && press_y * rh < y + h;
        if (over != a.armed) {
            void* fn = slot_of(a.object, slot_set_armed); // BLSE's sound wrapper (C33), which calls the game's
            if (set_armed_ok(fn) && call_bool(fn, a.object, over)) a.armed = over;
        }
        if (pressed != a.pressed) {
            void* fn = slot_of(a.object, slot_force_depressed);
            if (code_is(fn, code_force_depressed, sizeof(code_force_depressed)) && call_bool(fn, a.object, pressed)) {
                a.pressed = pressed;
                if (pressed) button_event(a.object, ButtonEvent::press); // VGUI does not see this press (C33)
            }
        }
    }
    if (down && !button_was_down) {
        fired_since_press = false;
        pending_release = 0;
        if (!cursor_position(press_x, press_y)) press_x = press_y = -1;
    }
    if (!down && button_was_down) pending_release = GetTickCount() | 1;
    button_was_down = down;
    if (!pending_release || GetTickCount() - pending_release < click_delay_ms) return;
    pending_release = 0;
    if (fired_since_press) return;
    float fx = 0, fy = 0;
    if (!cursor_position(fx, fy) || press_x < 0) return;
    std::vector<void*> hit;
    try {
        for (const auto& a : added()) {
            if (a.vtable != &button_vtable[1] || !alive(a)) continue;
            const unsigned vpanel = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(pointer_at(a.object, panel_vpanel)));
            int x = 0, y = 0, w = 0, h = 0, rw = 0, rh = 0;
            if (!screen_rect(vpanel, x, y, w, h, rw, rh) || rw <= 0 || rh <= 0) continue;
            auto over = [&](float px, float py) {
                const float cx = px * rw, cy = py * rh;
                return cx >= x && cy >= y && cx < x + w && cy < y + h;
            };
            if (over(press_x, press_y) && over(fx, fy)) hit.push_back(a.object);
        }
    } catch (...) { return; }
    for (void* object : hit) {
        button_event(object, ButtonEvent::click); // C33: VGUI did not deliver this click (no slot 150)
        publish_click(object);
    }
}

// --- b0.5.46: controls, lists, values ---
namespace {
std::string shown_text(const char* text) { return text ? ui_text(text) : std::string(); }
}

MenuResult menu_add_checkbox(Owner owner, const char* screen, const char* parent_path, const char* name, const char* text, bool checked,
                             int x, int y, int w, int h) {
    const std::string shown = shown_text(text);
    if (world_py_owner(owner)) {
        if (!screen || !*screen || !name || !*name) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_add_checkbox);
        lw.str(screen); lw.str(parent_path ? parent_path : ""); lw.str(name); lw.str(shown);
        lw.u8(checked ? 1u : 0u);
        lw.i32(x); lw.i32(y); lw.i32(w); lw.i32(h);
        send_menu_op(lw, screen);
        const std::string p = parent_path && *parent_path ? std::string(parent_path) + "/" + name : std::string(name);
        update_cached_value(screen, p.c_str(), checked ? "1" : "0");
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    void* made = nullptr;
    bool fresh = false;
    const MenuResult r = add_widget(Widget::checkbox, owner, screen, parent_path, name, shown.c_str(), 0, x, y, w, h, &made, &fresh);
    if (r != MenuResult::ok) return r;
    const MenuResult t = set_label_text(made, shown.c_str());
    const MenuResult v = set_value_of(made, checked ? "1" : "0");
    note_value(made);
    return t != MenuResult::ok ? t : v;
}

MenuResult menu_add_slider(Owner owner, const char* screen, const char* parent_path, const char* name, int minimum, int maximum, int value,
                           int x, int y, int w, int h) {
    if (maximum <= minimum) return MenuResult::failed;
    if (world_py_owner(owner)) {
        if (!screen || !*screen || !name || !*name) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_add_slider);
        lw.str(screen); lw.str(parent_path ? parent_path : ""); lw.str(name);
        lw.i32(minimum); lw.i32(maximum); lw.i32(value);
        lw.i32(x); lw.i32(y); lw.i32(w); lw.i32(h);
        send_menu_op(lw, screen);
        const std::string p = parent_path && *parent_path ? std::string(parent_path) + "/" + name : std::string(name);
        update_cached_value(screen, p.c_str(), std::to_string(value).c_str());
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    void* made = nullptr;
    bool fresh = false;
    const MenuResult r = add_widget(Widget::slider, owner, screen, parent_path, name, nullptr, 0, x, y, w, h, &made, &fresh);
    if (r != MenuResult::ok) return r;
    if (fresh) {
        // The slider draws only its knob, in the scheme's "Slider/SliderFgColor", which this game's
        // scheme lacks (otherwise the slider is invisible): a knob color and a faint track instead,
        // kept like any restyle (the mod may restyle it).
        const std::uint32_t knob = 0xC8B478FFu, track = 0x00000060u;
        const std::string path = parent_path && *parent_path ? std::string(parent_path) + "/" + name : std::string(name);
        menu_set_colors(owner, screen, path.c_str(), &knob, &track);
        void* thumb = slot_of(made, slot_slider_thumb);
        if (code_is(thumb, code_slider_thumb, sizeof(code_slider_thumb))) call_int(thumb, made, slider_thumb_width);
    }
    void* range = slot_of(made, slot_slider_range);
    if (!code_is(range, code_slider_range, sizeof(code_slider_range)) || !call_int_pair(range, made, minimum, maximum)) return MenuResult::failed;
    const MenuResult v = set_value_of(made, std::to_string(value).c_str());
    note_value(made);
    return v;
}

MenuResult menu_add_dropdown(Owner owner, const char* screen, const char* parent_path, const char* name, const std::vector<std::string>& items,
                             const char* selected, int x, int y, int w, int h) {
    if (items.empty() || items.size() > 256) return MenuResult::failed;
    if (world_py_owner(owner)) {
        if (!screen || !*screen || !name || !*name) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_add_dropdown);
        lw.str(screen); lw.str(parent_path ? parent_path : ""); lw.str(name);
        lw.u16(static_cast<std::uint16_t>(items.size()));
        for (const auto& it : items) lw.str(it);
        const std::string first = shown_text(selected && *selected ? selected : items[0].c_str());
        lw.str(first);
        lw.i32(x); lw.i32(y); lw.i32(w); lw.i32(h);
        send_menu_op(lw, screen);
        const std::string p = parent_path && *parent_path ? std::string(parent_path) + "/" + name : std::string(name);
        update_cached_value(screen, p.c_str(), first.c_str());
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    void* made = nullptr;
    bool fresh = false;
    const int lines = items.size() < 12 ? static_cast<int>(items.size()) : 12;
    const MenuResult r = add_widget(Widget::dropdown, owner, screen, parent_path, name, nullptr, lines, x, y, w, h, &made, &fresh);
    if (r != MenuResult::ok) return r;
    const MenuResult i = set_combo_items(made, items);
    if (i != MenuResult::ok) return i;
    const std::string first = shown_text(selected && *selected ? selected : items[0].c_str());
    const MenuResult v = set_value_of(made, first.c_str());
    note_value(made);
    return v;
}

MenuResult menu_add_progress(Owner owner, const char* screen, const char* parent_path, const char* name, float value, int x, int y, int w, int h) {
    if (world_py_owner(owner)) {
        if (!screen || !*screen || !name || !*name) return MenuResult::failed;
        if (!(value >= 0.0f)) value = 0.0f;
        if (value > 1.0f) value = 1.0f;
        LinkWriter lw;
        lw.u8(mop_add_progress);
        lw.str(screen); lw.str(parent_path ? parent_path : ""); lw.str(name);
        lw.f32(value);
        lw.i32(x); lw.i32(y); lw.i32(w); lw.i32(h);
        send_menu_op(lw, screen);
        char text[32];
        sprintf_s(text, "%f", static_cast<double>(value));
        const std::string p = parent_path && *parent_path ? std::string(parent_path) + "/" + name : std::string(name);
        update_cached_value(screen, p.c_str(), text);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    void* made = nullptr;
    bool fresh = false;
    const MenuResult r = add_widget(Widget::progress, owner, screen, parent_path, name, nullptr, 0, x, y, w, h, &made, &fresh);
    if (r != MenuResult::ok) return r;
    if (!(value >= 0.0f)) value = 0.0f; // also NaN
    if (value > 1.0f) value = 1.0f;
    char text[32];
    sprintf_s(text, "%f", static_cast<double>(value));
    return set_value_of(made, text);
}

MenuResult menu_add_list(Owner owner, const char* screen, const char* parent_path, const char* name, int x, int y, int w, int h) {
    if (world_py_owner(owner)) {
        if (!screen || !*screen || !name || !*name) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_add_list);
        lw.str(screen); lw.str(parent_path ? parent_path : ""); lw.str(name);
        lw.i32(x); lw.i32(y); lw.i32(w); lw.i32(h);
        send_menu_op(lw, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    void* made = nullptr;
    bool fresh = false;
    return add_widget(Widget::list, owner, screen, parent_path, name, nullptr, 0, x, y, w, h, &made, &fresh);
}

MenuResult menu_list_add(Owner owner, const char* screen, const char* list_path, const char* row, const char* text, int height) {
    if (!row || !*row || std::strchr(row, '/') || row[0] == '#' || height < 8 || height > 512) return MenuResult::failed;
    if (world_py_owner(owner)) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_list_add);
        lw.str(screen); lw.str(list_path ? list_path : ""); lw.str(row); lw.str(shown_text(text)); lw.i32(height);
        send_menu_op(lw, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    unsigned vpanel = 0;
    void* list = nullptr;
    const MenuResult found = locate(screen, list_path, vpanel, &list);
    if (found != MenuResult::ok) return found;
    const Added* mine = added_entry(list);
    if (!mine || mine->vtable != &list_vtable[1] || mine->owner != owner) return MenuResult::wrong_kind;
    const std::string list_name = list_path ? list_path : "";
    const std::string path = list_name + "/" + row;
    const std::string shown = shown_text(text);
    int x = 0, y = 0, w = 0, h = 0, rw = 0, rh = 0;
    const int width = screen_rect(vpanel, x, y, w, h, rw, rh) && w > 40 ? w - 24 : 200; // room for the scroll bar
    for (auto& a : added()) // the row exists: new text
        if (a.owner == owner && a.screen == (screen ? screen : "") && a.path == path && a.vtable == &button_vtable[1] && alive(a)) {
            const unsigned rv = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(pointer_at(a.object, panel_vpanel)));
            move(vgui_panels(), rv, 0, 0, width, height);
            return set_label_text(a.object, shown.c_str());
        }
    void* add = slot_of(list, slot_list_add);
    if (!code_is(add, code_list_add, sizeof(code_list_add))) return MenuResult::failed;
    HMODULE client = GetModuleHandleW(L"client.dll");
    if (!client) return MenuResult::failed;
    auto* base = reinterpret_cast<unsigned char*>(client);
    if (!code_is(base + rva_operator_new, reinterpret_cast<const unsigned char*>("\xE9"), 1) ||
        !code_is(base + rva_label_ctor, code_label_ctor, sizeof(code_label_ctor)) || !code_is(base + rva_button_ctor, code_button_ctor, sizeof(code_button_ctor)) ||
        !prepare_vtable(base, rva_label_vtable, label_vtable, label_slots, label_type) || !prepare_button_vtable(base))
        return MenuResult::failed;
    try { added().reserve(added().size() + 2); } catch (...) { return MenuResult::failed; }
    // A row: an empty label (the list's label column, 0 wide) and a button with the text.
    void* label_memory = call_new(base + rva_operator_new, label_size);
    void* label = label_memory ? call_label_ctor(base + rva_label_ctor, label_memory, list, (std::string(row) + "_label").c_str(), "") : nullptr;
    if (!label || !set_vtable(label, &label_vtable[1])) return MenuResult::failed;
    forget_added(label);
    added().push_back({label, owner, &label_vtable[1], screen ? screen : "", path + "_label"});
    void* button_memory = call_new(base + rva_operator_new, button_size);
    void* button = button_memory ? call_label_ctor(base + rva_button_ctor, button_memory, list, row, "") : nullptr;
    if (!button || !set_vtable(button, &button_vtable[1])) return MenuResult::failed;
    forget_added(button);
    added().push_back({button, owner, &button_vtable[1], screen ? screen : "", path});
    set_label_text(button, shown.c_str());
    const unsigned lv = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(pointer_at(label, panel_vpanel)));
    const unsigned bv = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(pointer_at(button, panel_vpanel)));
    move(vgui_panels(), lv, 0, 0, 0, height);
    move(vgui_panels(), bv, 0, 0, width, height);
    return call_panel_pair(add, list, label, button) ? MenuResult::ok : MenuResult::failed;
}

MenuResult menu_list_clear(Owner owner, const char* screen, const char* list_path) {
    if (world_py_owner(owner)) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_list_clear);
        lw.str(screen); lw.str(list_path ? list_path : "");
        send_menu_op(lw, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    unsigned vpanel = 0;
    void* list = nullptr;
    const MenuResult found = locate(screen, list_path, vpanel, &list);
    if (found != MenuResult::ok) return found;
    const Added* mine = added_entry(list);
    if (!mine || mine->vtable != &list_vtable[1] || mine->owner != owner) return MenuResult::wrong_kind;
    void* clear = slot_of(list, slot_list_clear);
    if (!code_is(clear, code_list_clear, sizeof(code_list_clear))) return MenuResult::failed;
    // The list deletes its rows: BLSE forgets them first.
    const std::string prefix = std::string(list_path ? list_path : "") + "/";
    auto& v = added();
    for (std::size_t k = v.size(); k-- > 0;)
        if (v[k].owner == owner && v[k].screen == (screen ? screen : "") && v[k].path.compare(0, prefix.size(), prefix) == 0)
            v.erase(v.begin() + static_cast<std::ptrdiff_t>(k));
    return call_void(clear, list) ? MenuResult::ok : MenuResult::failed;
}

MenuResult menu_value(const char* screen, const char* path, std::string& out) {
    if (split_role() == split_world) {
        if (!screen || !*screen) return MenuResult::not_open;
        const std::string ks = menu_lower(screen);
        const std::string kp = menu_lower(path);
        const auto sit = mirrored_values().find(ks);
        if (sit != mirrored_values().end()) {
            const auto pit = sit->second.find(kp);
            if (pit != sit->second.end()) { out = pit->second; return MenuResult::ok; }
        }
        const auto mit = mirrored_panels().find(ks);
        if (mit != mirrored_panels().end()) {
            for (const auto& p : mit->second) {
                if (menu_lower(p.path.c_str()) == kp && p.kind == "text_entry") { out = p.text; return MenuResult::ok; }
            }
            return MenuResult::not_found;
        }
        return MenuResult::not_open;
    }
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    return value_of(object, out) ? MenuResult::ok : MenuResult::wrong_kind;
}

MenuResult menu_set_value(const char* screen, const char* path, const char* value) {
    if (world_py_call()) {
        if (!screen || !*screen) return MenuResult::failed;
        const std::string shown = shown_text(value);
        LinkWriter lw;
        lw.u8(mop_set_value);
        lw.str(screen); lw.str(path ? path : ""); lw.str(shown);
        send_menu_op(lw, screen);
        update_cached_value(screen, path, shown.c_str());
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    const std::string shown = shown_text(value);
    const MenuResult r = set_value_of(object, shown.c_str());
    if (r == MenuResult::ok) note_value(object);
    return r;
}

MenuResult menu_set_items(Owner owner, const char* screen, const char* path, const std::vector<std::string>& items) {
    if (items.size() > 256) return MenuResult::failed;
    if (world_py_owner(owner)) {
        if (!screen || !*screen) return MenuResult::failed;
        LinkWriter lw;
        lw.u8(mop_set_items);
        lw.str(screen); lw.str(path ? path : "");
        lw.u16(static_cast<std::uint16_t>(items.size()));
        for (const auto& it : items) lw.str(it);
        send_menu_op(lw, screen);
        return split_linked() ? MenuResult::ok : MenuResult::failed;
    }
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    const Added* mine = added_entry(object);
    if (!mine || mine->vtable != &combo_vtable[1] || mine->owner != owner) return MenuResult::wrong_kind;
    const MenuResult r = set_combo_items(object, items);
    note_value(object);
    return r;
}

namespace {
bool read_chargen_pools_zero(const void* stats_panel) {
    if (!stats_panel) return false;
    __try {
        // Matches client.dll CharEditStatsPanel::OnCommand("accept") (0x10180E20):
        // checks 7 pool counts at stats_panel + 128, stride 8 bytes.
        const auto* base = static_cast<const unsigned char*>(stats_panel) + 128;
        for (int i = 0; i < 7; ++i) {
            const int pool = *reinterpret_cast<const int*>(base + i * 8);
            if (pool != 0) return false;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
}

bool chargen_can_accept() {
    std::vector<MenuPanel> panels;
    if (!menu_panels("character", panels)) return false;
    std::string stats_path, name_text;
    for (const MenuPanel& p : panels) {
        if (p.cls == "CharEditStatsPanel") stats_path = p.path;
        else if (p.path == "Name" && p.kind == "text_entry") name_text = p.text;
    }
    if (stats_path.empty()) return false;
    std::size_t a = 0, b = name_text.size();
    while (a < b && static_cast<unsigned char>(name_text[a]) <= ' ') ++a;
    while (b > a && static_cast<unsigned char>(name_text[b - 1]) <= ' ') --b;
    const std::string trimmed = name_text.substr(a, b - a);
    if (trimmed.empty() || _stricmp(trimmed.c_str(), "Unnamed") == 0) return false;
    unsigned vpanel = 0;
    void* stats_obj = nullptr;
    if (locate("character", stats_path.c_str(), vpanel, &stats_obj) != MenuResult::ok || !stats_obj) return false;
    return read_chargen_pools_zero(stats_obj);
}

bool mod_window_typing() { return mod_window_shown() && (menu_input_flags() & BLSE_MENU_INPUT_TEXT_FOCUS) != 0; }

// vgui2 gives the mouse to the panel under it only while the surface's pointer is not "none", and during play
// it is none: the game sets the arrow for its own screens only (client.dll's client mode, a fixed list of
// them), so no click reached a mod's window over play. The same here for mods' windows.
// vguimatsurface.dll ("VGUI_Surface015"): slot 52 SetCursor(cursor), slot 55 IsCursorVisible().
using SurfaceSetCursor = void(__thiscall*)(void*, int);
using SurfaceCursorVisible = bool(__thiscall*)(void*);
// Other mods hook these two; a fault in one of them must not end the game.
bool surface_set_cursor(void* set, void* surface, int cursor) {
    __try { reinterpret_cast<SurfaceSetCursor>(set)(surface, cursor); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool surface_cursor_visible(void* visible, void* surface) {
    __try { return reinterpret_cast<SurfaceCursorVisible>(visible)(surface); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return true; }
}

void mod_window_pointer(bool wanted) {
    static bool ours = false;
    if (!wanted && !ours) return;
    if (!on_menu_thread()) return;
    // The game's own screens with a pointer are open over the closed window: it stays theirs, and is taken
    // away once they are closed. (Conversations have none; VTMB Dialogue Mouse sees to its own.)
    if (!wanted && screen_open([](const char* n) {
            for (const char* s : {"inventory", "character", "journal", "map", "hotkeys", "character_creation", "console", "help", "confirm", "notice"})
                if (!std::strcmp(n, s)) return true;
            return false;
        })) return;
    HMODULE module = GetModuleHandleW(L"vguimatsurface.dll");
    auto create = module ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(module, "CreateInterface")) : nullptr;
    int code = 0;
    void* surface = create ? create("VGUI_Surface015", &code) : nullptr;
    if (!surface) return;
    static const unsigned char code_set[12] = {0x8B, 0x44, 0x24, 0x04, 0x50, 0x89, 0x81, 0x5C, 0x01, 0x00, 0x00, 0xE8};
    static const unsigned char code_visible[15] = {0x8B, 0x91, 0x5C, 0x01, 0x00, 0x00, 0x33, 0xC0, 0x83, 0xFA, 0x01, 0x0F, 0x95, 0xC0, 0xC3};
    void* set = slot_of(surface, 52); // VTMB Dialogue Mouse hooks it, for conversations
    void* visible = slot_of(surface, 55);
    if (!code_or_hooked(set, code_set, sizeof(code_set)) || !code_is(visible, code_visible, sizeof(code_visible))) return;
    constexpr int none = 1, arrow = 2;
    if (wanted) {
        if (surface_cursor_visible(visible, surface)) return;
        ours = surface_set_cursor(set, surface, arrow);
    } else {
        ours = false;
        if (!game_ui_active()) surface_set_cursor(set, surface, none);
    }
}

int menu_input_flags() {
    if (!on_menu_thread()) return 0;
    HMODULE vgui = GetModuleHandleW(L"vgui2.dll");
    auto create = vgui ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(vgui, "CreateInterface")) : nullptr;
    int code = 0;
    void* input = create ? create("VGUI_Input004", &code) : nullptr;
    if (!input) return 0;
    // Verified in vgui2.dll (CInputWin32):
    //   slot 3  GetFocus():           mov eax,[ecx+3B0h]; push eax; call ...
    //   slot 24 GetAppModalSurface(): mov eax,[ecx+3A4h]; ret
    //   slot 35 GetMouseCapture():    mov eax,[ecx+3A0h]; ret
    static const unsigned char code_get_focus[8] = {0x8B, 0x81, 0xB0, 0x03, 0x00, 0x00, 0x50, 0xE8};
    static const unsigned char code_get_modal[7] = {0x8B, 0x81, 0xA4, 0x03, 0x00, 0x00, 0xC3};
    static const unsigned char code_get_capture[7] = {0x8B, 0x81, 0xA0, 0x03, 0x00, 0x00, 0xC3};
    int flags = 0;
    void* fn_focus = slot_of(input, 3);
    std::uint32_t focus_vp = 0;
    if (code_is(fn_focus, code_get_focus, sizeof(code_get_focus)) && call_get_u32(fn_focus, input, focus_vp) && focus_vp) {
        Raw r = {};
        if (read_vpanel(focus_vp, r) && r.object &&
            rtti_derives_from(r.object, entry_type) && !rtti_derives_from(r.object, combo_type)) {
            flags |= BLSE_MENU_INPUT_TEXT_FOCUS;
        }
    }
    void* fn_capture = slot_of(input, 35);
    std::uint32_t cap_vp = 0;
    if (code_is(fn_capture, code_get_capture, sizeof(code_get_capture)) && call_get_u32(fn_capture, input, cap_vp) && cap_vp) {
        flags |= BLSE_MENU_INPUT_CAPTURE;
    }
    void* fn_modal = slot_of(input, 24);
    std::uint32_t modal_vp = 0;
    if (code_is(fn_modal, code_get_modal, sizeof(code_get_modal)) && call_get_u32(fn_modal, input, modal_vp) && modal_vp) {
        Raw r = {};
        if (read_vpanel(modal_vp, r) && r.object && !rtti_derives_from(r.object, frame_type)) {
            flags |= BLSE_MENU_INPUT_CAPTURE;
        }
    }
    return flags;
}

// ---------------------------------------------------------------- menu sounds (C33)
// Research: docs/research/c33-menu-sounds.md. The game's Button (client.dll's and GameUI.dll's copies
// of vgui_controls, the same code and slots) has no sounds. Every hover, press and click of a Button
// goes through three virtual calls: slot 138 SetArmed(bool) (the highlight byte +0xb8; OnCursorEntered
// and OnCursorExited call it, no class overrides it), slot 87 OnMousePressed(MouseCode) (where the main
// menu runs its actions) and slot 150 FireActionSignal() (mouse release, DoClick from keys or code).
// For a button a rule names, BLSE swaps the object's vtable pointer for a BLSE copy of its class's
// vtable (the RTTI locator kept before it) whose three slots are wrappers; the wrappers call the
// class's own functions from the original vtable, kept just before the locator. One copy per class
// vtable and loaded DLL, never freed (a button may still use it; a few KB per engine restart).
// Buttons no rule names keep the game's vtable. Nothing is swapped while no rule exists and nobody
// listens to blse.menu_hover.
namespace {
constexpr int slot_mouse_pressed = 87, slot_is_enabled = 47;
constexpr std::size_t button_armed = 0xb8, panel_enabled = 0x19;
constexpr int min_copy_slots = button_slots, max_copy_slots = 400, max_copies = 512, max_pending_hovers = 64;
constexpr DWORD rewalk_ms = 250;
// Button::OnMousePressed: push esi; mov esi,ecx; mov eax,[esi]; call [eax+0BCh] (IsEnabled); test al,al; je
const unsigned char code_mouse_pressed[15] = {0x56, 0x8B, 0xF1, 0x8B, 0x06, 0xFF, 0x90, 0xBC, 0x00, 0x00, 0x00, 0x84, 0xC0, 0x74, 0x56};
// Button::FireActionSignal: push esi; mov esi,ecx; mov ecx,[esi+0C4h]; test ecx,ecx; je
const unsigned char code_fire_action[13] = {0x56, 0x8B, 0xF1, 0x8B, 0x8E, 0xC4, 0x00, 0x00, 0x00, 0x85, 0xC9, 0x74, 0x12};
// Panel::IsEnabled: mov al,[ecx+19h]; ret
const unsigned char code_is_enabled[4] = {0x8A, 0x41, 0x19, 0xC3};

// The DLLs whose Buttons get sounds, each checked once per load: its Button vtable (by RTTI) has the
// analyzed code in slots 87, 138 and 150 (so the slots are in the analyzed order).
struct SoundModule { const wchar_t* name; std::uint32_t button_rva; HMODULE base; bool ok; };
SoundModule sound_modules[2] = {{L"client.dll", rva_button_vtable, nullptr, false}, {L"GameUI.dll", 0x58b34, nullptr, false}};
bool check_sound_module(HMODULE base, std::uint32_t rva) {
    void* const* bt = reinterpret_cast<void* const*>(reinterpret_cast<unsigned char*>(base) + rva);
    const void* probe = bt;
    return module_contains(base, bt) && rtti_class_name(&probe) == "Button" &&
           code_is(pointer_at(bt, slot_mouse_pressed * sizeof(void*)), code_mouse_pressed, sizeof(code_mouse_pressed)) &&
           code_is(pointer_at(bt, slot_set_armed * sizeof(void*)), code_set_armed, sizeof(code_set_armed)) &&
           code_is(pointer_at(bt, slot_fire_action * sizeof(void*)), code_fire_action, sizeof(code_fire_action));
}
// The checked module a vtable belongs to, or null.
HMODULE sound_module_of(const void* vtable) {
    HMODULE m = module_of(vtable);
    if (!m) return nullptr;
    for (auto& s : sound_modules) {
        if (GetModuleHandleW(s.name) != m) continue;
        if (s.base != m) { s.base = m; s.ok = check_sound_module(m, s.button_rva); }
        return s.ok ? m : nullptr;
    }
    return nullptr;
}

// A copy: block[0] the original vtable, block[1] its RTTI locator, block + 2 the vtable objects get.
// Stale copies (their DLL unloaded or reloaded) are only kept for the wrappers' lookups.
struct SoundCopy { HMODULE module; const void* original; void** block; bool stale; };
SoundCopy copies[max_copies];
int copy_count = 0;
// BLSE's own copies (its buttons' and checkboxes'), with the class vtables they copy.
struct OwnSounds { const void* copy; void* const* original; };
OwnSounds own_sounds[4];
int own_count = 0;
std::vector<std::string> pending_hovers; // payloads, published at the next paint
unsigned walked_generation = 0;
DWORD walked_at = 0;
bool walked_all = false;
std::string walked_screens;

void* const* copy_original(const void* vtable) {
    for (int i = 0; i < copy_count; ++i)
        if (copies[i].block && copies[i].block + 2 == vtable) return static_cast<void* const*>(copies[i].original);
    return nullptr;
}
// The class's own vtable behind a BLSE copy with sound wrappers (null if `vtable` is none).
void* const* sound_original(const void* vtable) {
    for (int i = 0; i < own_count; ++i) if (own_sounds[i].copy == vtable) return own_sounds[i].original;
    return copy_original(vtable);
}
void* original_slot(const void* self, int slot) {
    void* const* original = sound_original(pointer_at(self, 0));
    return original ? pointer_at(original, static_cast<std::size_t>(slot) * sizeof(void*)) : nullptr;
}
bool enabled(const void* self) {
    void* fn = slot_of(self, slot_is_enabled);
    return !code_is(fn, code_is_enabled, sizeof(code_is_enabled)) || byte_at(self, panel_enabled) != 0;
}

// The button's places: for each open screen (or mod's window) it is in, the screen's name and the
// button's path below it, as menu_panels writes paths; the nearest screen first.
void places_of(void* self, ButtonPlaces& out) {
    void* vp = pointer_at(self, panel_vpanel);
    unsigned at = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(vp));
    if (!at || pointer_at(vp, vp_client) != self) return;
    std::vector<std::pair<unsigned, std::string>> roots;
    for (const auto& n : open_screen_names())
        if (const unsigned v = open_screen_panel(n.c_str())) roots.push_back({v, n});
    for (const auto& w : windows()) if (window_alive(w)) roots.push_back({window_vpanel(w), w.name});
    std::vector<std::string> parts;
    for (int depth = 0; at && depth < 32; ++depth) {
        for (const auto& r : roots) {
            if (r.first != at || parts.empty()) continue;
            std::string path;
            for (std::size_t k = parts.size(); k-- > 0;) { path += parts[k]; if (k) path += '/'; }
            out.push_back({r.second, path});
        }
        const unsigned parent = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(
            pointer_at(reinterpret_cast<void*>(static_cast<std::uintptr_t>(at)), vp_parent)));
        if (!parent) break;
        Raw me = {}, up = {};
        if (!read_vpanel(at, me) || !read_vpanel(parent, up)) break;
        char name[128];
        read_name(me.object, name);
        int index = -1;
        if (!name[0]) for (int i = 0; i < up.child_count && index < 0; ++i) if (child_at(up.children, i) == at) index = i;
        parts.push_back(name[0] ? std::string(name) : segment_of("", index));
        at = parent;
    }
}

bool hover_listened() {
    MessageBus* bus = menu_bus();
    return bus && (bus->subscriber_count(BLSE_MSG_MENU_HOVER) != 0 || split_wanted(BLSE_MSG_MENU_HOVER));
}

// A wrapper saw a hover, leave, press or click: the rule's sound, and blse.menu_hover queued.
void button_event(void* self, ButtonEvent e) {
    if (!on_menu_thread()) return;
    const bool listened = e == ButtonEvent::hover && hover_listened();
    if (!listened && !button_sounds_exist()) return; // the one quick check
    try {
        ButtonPlaces places;
        places_of(self, places);
        if (places.empty()) return;
        std::string file;
        float volume = 1.0f;
        int pitch = 100;
        if (button_sound_for(places, e, file, volume, pitch)) play_ui_sound_here(file.c_str(), volume, pitch);
        if (listened && pending_hovers.size() < static_cast<std::size_t>(max_pending_hovers)) {
            std::string payload = places[0].first;
            payload.push_back('\0');
            payload += places[0].second;
            pending_hovers.push_back(payload);
        }
    } catch (...) {}
}

// The wrappers: the same calling convention as the slots they replace (thiscall; 87 and 138 take one
// argument, ret 4; 150 none). The original is always called, as the game would have.
void __fastcall sound_set_armed(void* self, void* edx, bool state) {
    void* fn = original_slot(self, slot_set_armed);
    if (!fn) return; // never: only BLSE's copies have this wrapper
    const int before = byte_at(self, button_armed);
    reinterpret_cast<BoolFn>(fn)(self, edx, state);
    const int after = byte_at(self, button_armed); // disabled buttons are never armed
    if (before != after) button_event(self, after ? ButtonEvent::hover : ButtonEvent::leave);
}
void __fastcall sound_mouse_pressed(void* self, void* edx, int code) {
    void* fn = original_slot(self, slot_mouse_pressed);
    if (!fn) return;
    // Before the original: the main menu's buttons run their action there (which may delete them).
    if (code == 0 /* MOUSE_LEFT */ && enabled(self)) button_event(self, ButtonEvent::press);
    reinterpret_cast<IntFn>(fn)(self, edx, code);
}
void __fastcall sound_fire_action(void* self, void* edx) {
    void* fn = original_slot(self, slot_fire_action);
    if (!fn) return;
    button_event(self, ButtonEvent::click); // before: the action may close the screen
    reinterpret_cast<VoidFn>(fn)(self, edx);
}

void add_sound_slots(void** slots, void* const* original) {
    if (!sound_module_of(original)) return; // the DLL's Button differs: BLSE's buttons stay without sounds
    slots[slot_mouse_pressed] = reinterpret_cast<void*>(&sound_mouse_pressed);
    slots[slot_set_armed] = reinterpret_cast<void*>(&sound_set_armed);
    if (slots[slot_fire_action] != reinterpret_cast<void*>(&on_button_fire)) slots[slot_fire_action] = reinterpret_cast<void*>(&sound_fire_action);
    for (int i = 0; i < own_count; ++i)
        if (own_sounds[i].copy == slots) { own_sounds[i].original = original; return; }
    if (own_count < 4) own_sounds[own_count++] = {slots, original};
}
bool set_armed_ok(void* fn) {
    return fn == reinterpret_cast<void*>(&sound_set_armed) || code_is(fn, code_set_armed, sizeof(code_set_armed));
}
const void* without_sounds(const void* vtable) {
    void* const* original = copy_original(vtable);
    return original ? static_cast<const void*>(original) : vtable;
}

// Any vtable BLSE made (its panels' own copies and the sound copies): never swapped.
bool blse_vtable(const void* vt) {
    const void* const own[] = {&label_vtable[1], &image_vtable[1], &button_vtable[1], &entry_vtable[1], &frame_vtable[1],
                               &check_vtable[1], &slider_vtable[1], &combo_vtable[1], &progress_vtable[1], &list_vtable[1]};
    for (const void* o : own) if (o == vt) return true;
    return copy_original(vt) != nullptr;
}

// The sound copy of a class vtable (made at the first need), or null.
void* const* sound_copy_for(HMODULE module, const void* vt) {
    for (int i = 0; i < copy_count; ++i)
        if (!copies[i].stale && copies[i].module == module && copies[i].original == vt)
            return copies[i].block ? copies[i].block + 2 : nullptr; // no block: the class could not be copied
    if (copy_count >= max_copies) return nullptr;
    SoundCopy& c = copies[copy_count++];
    c = {module, vt, nullptr, false};
    // The class's slots: the entries that are the DLL's code (its next data is the next class's locator).
    int n = 0;
    while (n < max_copy_slots && is_module_code(module, pointer_at(vt, static_cast<std::size_t>(n) * sizeof(void*)))) ++n;
    if (n < min_copy_slots) return nullptr;
    void** block = new (std::nothrow) void*[2 + static_cast<std::size_t>(n)];
    if (!block) return nullptr;
    block[0] = const_cast<void*>(vt);
    block[1] = pointer_at(static_cast<const void* const*>(vt) - 1, 0);
    const void* probe = block + 2;
    if (!copy_slots(vt, block + 2, n) || !rtti_derives_from(&probe, button_type)) {
        delete[] block;
        return nullptr;
    }
    block[2 + slot_mouse_pressed] = reinterpret_cast<void*>(&sound_mouse_pressed);
    block[2 + slot_set_armed] = reinterpret_cast<void*>(&sound_set_armed);
    block[2 + slot_fire_action] = reinterpret_cast<void*>(&sound_fire_action);
    c.block = block;
    return block + 2;
}

// Gives a game Button its class's sound copy (once: a swapped one has a BLSE vtable).
void attach_sounds(void* object) {
    const void* vt = pointer_at(object, 0);
    if (!vt || blse_vtable(vt)) return;
    HMODULE module = sound_module_of(vt);
    void* const* copy = module ? sound_copy_for(module, vt) : nullptr;
    if (copy) set_vtable(object, const_cast<void**>(copy));
}

// The buttons below a screen's panel that a rule names (every button while hover listeners exist).
void sound_walk(unsigned vpanel, const std::string& path, int depth, const std::string& screen, bool all, int& budget) {
    if (budget-- <= 0) return;
    Raw r = {};
    if (!read_vpanel(vpanel, r)) return;
    if (!path.empty() && r.object && kind_of(r.object) == kind_button) {
        ButtonPlaces here;
        here.push_back({screen, path});
        if (all || button_named(here)) attach_sounds(r.object);
    }
    if (depth >= max_depth) return;
    for (int i = 0; i < r.child_count; ++i) {
        const unsigned child = child_at(r.children, i);
        if (!child) continue;
        Raw c = {};
        if (!read_vpanel(child, c)) continue;
        char name[128];
        read_name(c.object, name);
        sound_walk(child, path.empty() ? segment_of(name, i) : path + "/" + segment_of(name, i), depth + 1, screen, all, budget);
    }
}

// At every paint: queued hovers are published; while rules exist (or hover listeners), the open
// screens are walked when they or the rules change, else four times a second (rebuilt menus, tabs).
void menu_sounds_tick() {
    const bool listened = hover_listened();
    if (!pending_hovers.empty()) {
        std::vector<std::string> sent;
        sent.swap(pending_hovers);
        MessageBus* bus = menu_bus();
        if (bus && listened) for (const auto& p : sent) bus->publish(BLSE_MSG_MENU_HOVER, p.data(), p.size());
    }
    if (!listened && !button_sounds_exist()) return;
    std::vector<std::string> names = open_screen_names();
    for (const auto& w : window_names()) names.push_back(w);
    std::string seen;
    for (const auto& n : names) { seen += n; seen += '\n'; }
    const DWORD now = GetTickCount();
    const unsigned generation = button_sounds_generation();
    if (generation == walked_generation && listened == walked_all && seen == walked_screens && now - walked_at < rewalk_ms) return;
    walked_generation = generation;
    walked_all = listened;
    walked_screens = seen;
    walked_at = now;
    for (const auto& n : names) {
        if (!listened && !button_screen_named(n.c_str())) continue;
        const unsigned root = screen_root(n.c_str());
        int budget = max_panels;
        if (root) sound_walk(root, "", 0, n, listened, budget);
    }
}
// client.dll is about to unload (an engine restart; GameUI.dll goes too): copies are not used for
// new swaps any more, the DLLs are checked again when they are back.
void reset_menu_sounds() {
    for (int i = 0; i < copy_count; ++i) copies[i].stale = true;
    for (auto& s : sound_modules) { s.base = nullptr; s.ok = false; }
    pending_hovers.clear();
    walked_generation = 0;
}
}
std::size_t menu_sound_copy_count() { return static_cast<std::size_t>(copy_count); }

// ================================================================ 0.8: split-link menu/window dispatch
void menu_contents_bridge_sync_screen(const char* screen) {
    if (split_role() != split_screen || !split_linked() || !screen || !*screen) return;
    std::vector<MenuPanel> list;
    if (!menu_panels(screen, list)) return;
    if (list.size() > 512) list.resize(512);
    LinkWriter w;
    w.u8(mop_panels_sync);
    w.str(screen);
    w.u16(static_cast<std::uint16_t>(list.size()));
    for (const auto& p : list) {
        w.str(p.path);
        w.str(p.cls);
        w.str(p.kind);
        w.str(p.text);
        w.str(p.image);
        w.str(p.command);
        w.u8((p.label ? 1u : 0u) | (p.visible ? 2u : 0u));
        w.i32(p.x); w.i32(p.y); w.i32(p.w); w.i32(p.h);
        std::string val;
        const bool has_val = menu_value(screen, p.path.c_str(), val) == MenuResult::ok;
        w.u8(has_val ? 1u : 0u);
        if (has_val) w.str(val);
    }
    split_bridge_send("menu", w);
}

void menu_contents_bridge_screen_closed(const char* screen) {
    if (split_role() != split_screen || !split_linked() || !screen || !*screen) return;
    LinkWriter w;
    w.u8(mop_panels_sync);
    w.str(screen);
    w.u16(0xFFFFu);
    split_bridge_send("menu", w);
}

namespace {
void on_menu_contents_msg(LinkReader& r) {
    const std::uint8_t op = r.u8();
    if (!r.ok()) return;
    if (split_role() == split_screen) {
        std::string sync_screen;
        bool sync_windows = false;
        switch (op) {
        case mop_window_create: {
            const std::string name = r.str(), title = r.str();
            const int x = r.i32(), y = r.i32(), w = r.i32(), h = r.i32();
            if (!r.at_end()) return;
            window_create(remote_python_owner, name.c_str(), title.c_str(), x, y, w, h);
            sync_screen = name;
            sync_windows = true;
            break;
        }
        case mop_window_show: {
            const std::string name = r.str();
            const bool vis = r.u8() != 0;
            if (!r.at_end()) return;
            window_show(remote_python_owner, name.c_str(), vis);
            sync_screen = name;
            sync_windows = true;
            break;
        }
        case mop_window_remove: {
            const std::string name = r.str();
            if (!r.at_end()) return;
            window_remove(remote_python_owner, name.c_str());
            menu_contents_bridge_screen_closed(name.c_str());
            sync_windows = true;
            break;
        }
        case mop_set_text: {
            const std::string s = r.str(), p = r.str(), t = r.str();
            if (!r.at_end()) return;
            menu_set_text(s.c_str(), p.c_str(), t.c_str());
            sync_screen = s;
            break;
        }
        case mop_set_visible: {
            const std::string s = r.str(), p = r.str();
            const bool v = r.u8() != 0;
            if (!r.at_end()) return;
            menu_set_visible(s.c_str(), p.c_str(), v);
            sync_screen = s;
            break;
        }
        case mop_move: {
            const std::string s = r.str(), p = r.str();
            const int x = r.i32(), y = r.i32(), w = r.i32(), h = r.i32();
            if (!r.at_end()) return;
            menu_move(s.c_str(), p.c_str(), x, y, w, h);
            sync_screen = s;
            break;
        }
        case mop_set_image: {
            const std::string s = r.str(), p = r.str(), img = r.str();
            if (!r.at_end()) return;
            menu_set_image(s.c_str(), p.c_str(), img.c_str());
            sync_screen = s;
            break;
        }
        case mop_press: {
            const std::string s = r.str(), p = r.str();
            if (!r.at_end()) return;
            menu_press(s.c_str(), p.c_str());
            break;
        }
        case mop_command: {
            const std::string s = r.str(), p = r.str(), c = r.str();
            if (!r.at_end()) return;
            menu_command(s.c_str(), p.c_str(), c.c_str());
            break;
        }
        case mop_hover: {
            const std::string s = r.str(), p = r.str();
            const bool entered = r.u8() != 0;
            if (!r.at_end()) return;
            menu_hover(s.c_str(), p.c_str(), entered);
            break;
        }
        case mop_add_label: {
            const std::string s = r.str(), par = r.str(), name = r.str(), text = r.str();
            const int x = r.i32(), y = r.i32(), w = r.i32(), h = r.i32();
            if (!r.at_end()) return;
            menu_add_label(remote_python_owner, s.c_str(), par.c_str(), name.c_str(), text.c_str(), x, y, w, h);
            sync_screen = s;
            break;
        }
        case mop_add_button: {
            const std::string s = r.str(), par = r.str(), name = r.str(), text = r.str();
            const int x = r.i32(), y = r.i32(), w = r.i32(), h = r.i32();
            if (!r.at_end()) return;
            menu_add_button(remote_python_owner, s.c_str(), par.c_str(), name.c_str(), text.c_str(), x, y, w, h);
            sync_screen = s;
            break;
        }
        case mop_add_image: {
            const std::string s = r.str(), par = r.str(), name = r.str(), img = r.str();
            const int x = r.i32(), y = r.i32(), w = r.i32(), h = r.i32();
            if (!r.at_end()) return;
            menu_add_image(remote_python_owner, s.c_str(), par.c_str(), name.c_str(), img.c_str(), x, y, w, h);
            sync_screen = s;
            break;
        }
        case mop_add_text_entry: {
            const std::string s = r.str(), par = r.str(), name = r.str(), text = r.str();
            const int x = r.i32(), y = r.i32(), w = r.i32(), h = r.i32();
            const bool ml = r.u8() != 0;
            if (!r.at_end()) return;
            menu_add_text_entry(remote_python_owner, s.c_str(), par.c_str(), name.c_str(), text.c_str(), x, y, w, h, ml);
            sync_screen = s;
            break;
        }
        case mop_add_checkbox: {
            const std::string s = r.str(), par = r.str(), name = r.str(), text = r.str();
            const bool chk = r.u8() != 0;
            const int x = r.i32(), y = r.i32(), w = r.i32(), h = r.i32();
            if (!r.at_end()) return;
            menu_add_checkbox(remote_python_owner, s.c_str(), par.c_str(), name.c_str(), text.c_str(), chk, x, y, w, h);
            sync_screen = s;
            break;
        }
        case mop_add_slider: {
            const std::string s = r.str(), par = r.str(), name = r.str();
            const int mn = r.i32(), mx = r.i32(), val = r.i32();
            const int x = r.i32(), y = r.i32(), w = r.i32(), h = r.i32();
            if (!r.at_end()) return;
            menu_add_slider(remote_python_owner, s.c_str(), par.c_str(), name.c_str(), mn, mx, val, x, y, w, h);
            sync_screen = s;
            break;
        }
        case mop_add_dropdown: {
            const std::string s = r.str(), par = r.str(), name = r.str();
            const std::uint16_t n = r.u16();
            if (n > 256) return;
            std::vector<std::string> items;
            items.reserve(n);
            for (std::uint16_t i = 0; i < n && r.ok(); ++i) items.push_back(r.str());
            const std::string sel = r.str();
            const int x = r.i32(), y = r.i32(), w = r.i32(), h = r.i32();
            if (!r.at_end()) return;
            menu_add_dropdown(remote_python_owner, s.c_str(), par.c_str(), name.c_str(), items, sel.c_str(), x, y, w, h);
            sync_screen = s;
            break;
        }
        case mop_add_progress: {
            const std::string s = r.str(), par = r.str(), name = r.str();
            const float val = r.f32();
            const int x = r.i32(), y = r.i32(), w = r.i32(), h = r.i32();
            if (!r.at_end()) return;
            menu_add_progress(remote_python_owner, s.c_str(), par.c_str(), name.c_str(), val, x, y, w, h);
            sync_screen = s;
            break;
        }
        case mop_add_list: {
            const std::string s = r.str(), par = r.str(), name = r.str();
            const int x = r.i32(), y = r.i32(), w = r.i32(), h = r.i32();
            if (!r.at_end()) return;
            menu_add_list(remote_python_owner, s.c_str(), par.c_str(), name.c_str(), x, y, w, h);
            sync_screen = s;
            break;
        }
        case mop_list_add: {
            const std::string s = r.str(), lp = r.str(), row = r.str(), text = r.str();
            const int height = r.i32();
            if (!r.at_end()) return;
            menu_list_add(remote_python_owner, s.c_str(), lp.c_str(), row.c_str(), text.c_str(), height);
            sync_screen = s;
            break;
        }
        case mop_list_clear: {
            const std::string s = r.str(), lp = r.str();
            if (!r.at_end()) return;
            menu_list_clear(remote_python_owner, s.c_str(), lp.c_str());
            sync_screen = s;
            break;
        }
        case mop_remove: {
            const std::string s = r.str(), p = r.str();
            if (!r.at_end()) return;
            menu_remove(remote_python_owner, s.c_str(), p.c_str());
            sync_screen = s;
            break;
        }
        case mop_set_colors: {
            const std::string s = r.str(), p = r.str();
            const std::uint8_t mask = r.u8();
            const std::uint32_t fg = r.u32(), bg = r.u32();
            if (!r.at_end()) return;
            menu_set_colors(remote_python_owner, s.c_str(), p.c_str(), (mask & 1u) ? &fg : nullptr, (mask & 2u) ? &bg : nullptr);
            break;
        }
        case mop_set_font: {
            const std::string s = r.str(), p = r.str(), face = r.str();
            const int sz = r.i32(), wt = r.i32();
            if (!r.at_end()) return;
            menu_set_font(remote_python_owner, s.c_str(), p.c_str(), face.c_str(), sz, wt);
            break;
        }
        case mop_set_border: {
            const std::string s = r.str(), p = r.str();
            const bool vis = r.u8() != 0;
            if (!r.at_end()) return;
            menu_set_border(remote_python_owner, s.c_str(), p.c_str(), vis);
            break;
        }
        case mop_set_alignment: {
            const std::string s = r.str(), p = r.str();
            const int al = r.i32();
            if (!r.at_end()) return;
            menu_set_alignment(remote_python_owner, s.c_str(), p.c_str(), al);
            break;
        }
        case mop_set_model_center_x: {
            const std::string s = r.str(), p = r.str();
            const float cx = r.f32();
            if (!r.at_end()) return;
            menu_set_model_center_x(remote_python_owner, s.c_str(), p.c_str(), cx);
            break;
        }
        case mop_reset_style: {
            const std::string s = r.str(), p = r.str();
            if (!r.at_end()) return;
            menu_reset_style(remote_python_owner, s.c_str(), p.c_str());
            break;
        }
        case mop_set_hint: {
            const std::string s = r.str(), p = r.str(), hint = r.str();
            if (!r.at_end()) return;
            menu_set_hint(remote_python_owner, s.c_str(), p.c_str(), hint.c_str());
            break;
        }
        case mop_set_value: {
            const std::string s = r.str(), p = r.str(), val = r.str();
            if (!r.at_end()) return;
            menu_set_value(s.c_str(), p.c_str(), val.c_str());
            sync_screen = s;
            break;
        }
        case mop_set_items: {
            const std::string s = r.str(), p = r.str();
            const std::uint16_t n = r.u16();
            if (n > 256) return;
            std::vector<std::string> items;
            items.reserve(n);
            for (std::uint16_t i = 0; i < n && r.ok(); ++i) items.push_back(r.str());
            if (!r.at_end()) return;
            menu_set_items(remote_python_owner, s.c_str(), p.c_str(), items);
            sync_screen = s;
            break;
        }
        case mop_owner_gone:
            if (!r.at_end()) return;
            remove_menu_labels(remote_python_owner);
            sync_windows = true;
            break;
        default: break;
        }
        if (sync_windows) dirty_sync_windows = true;
        if (!sync_screen.empty()) {
            const std::string k = menu_lower(sync_screen.c_str());
            bool seen = false;
            for (const auto& existing : dirty_sync_screens()) {
                if (menu_lower(existing.c_str()) == k) { seen = true; break; }
            }
            if (!seen) dirty_sync_screens().push_back(sync_screen);
        }
    } else if (split_role() == split_world) {
        if (op == mop_panels_sync) {
            const std::string screen = r.str();
            const std::uint16_t n = r.u16();
            const std::string key = menu_lower(screen.c_str());
            if (n == 0xFFFFu) {
                if (!r.at_end()) return;
                mirrored_panels().erase(key);
                mirrored_values().erase(key);
                return;
            }
            if (n > 512) return;
            std::vector<MenuPanel> list;
            list.reserve(n);
            std::map<std::string, std::string> vals;
            for (std::uint16_t i = 0; i < n && r.ok(); ++i) {
                MenuPanel p;
                p.path = r.str();
                p.cls = r.str();
                p.kind = r.str();
                p.text = r.str();
                p.image = r.str();
                p.command = r.str();
                const std::uint8_t fl = r.u8();
                p.label = (fl & 1u) != 0;
                p.visible = (fl & 2u) != 0;
                p.x = r.i32(); p.y = r.i32(); p.w = r.i32(); p.h = r.i32();
                const bool has_val = r.u8() != 0;
                if (has_val) vals[menu_lower(p.path.c_str())] = r.str();
                list.push_back(std::move(p));
            }
            if (!r.at_end()) return;
            mirrored_panels()[key] = std::move(list);
            mirrored_values()[key] = std::move(vals);
        } else if (op == mop_windows_sync) {
            const std::uint16_t n = r.u16();
            if (n > 128) return;
            std::vector<std::string> names;
            names.reserve(n);
            for (std::uint16_t i = 0; i < n && r.ok(); ++i) names.push_back(r.str());
            if (!r.at_end()) return;
            mirrored_windows() = std::move(names);
        } else if (op == mop_value_update) {
            const std::string screen = r.str(), path = r.str(), val = r.str();
            if (!r.at_end()) return;
            update_cached_value(screen.c_str(), path.c_str(), val.c_str());
        }
    }
}

void replay_world_windows(bool clear_first) {
    if (split_role() != split_world || !split_linked()) return;
    if (clear_first) {
        LinkWriter wc;
        wc.u8(mop_owner_gone);
        split_bridge_send("menu", wc);
    }
    for (const auto& entry : world_window_replay()) {
        // entry.payload is already version-prefixed binary LinkWriter data; send directly.
        split_bridge_send_raw("menu", entry.payload);
    }
}

void on_menu_contents_link_up() {
    if (split_role() == split_world) {
        replay_world_windows(true);
    } else if (split_role() == split_screen) {
        send_windows_to_world();
        for (const auto& name : open_screen_names()) menu_contents_bridge_sync_screen(name.c_str());
    }
}

void on_menu_contents_link_down() {
    if (split_role() == split_world) {
        mirrored_panels().clear();
        mirrored_values().clear();
    } else if (split_role() == split_screen) {
        dirty_sync_screens().clear();
        dirty_sync_windows = false;
    }
}

void on_menu_contents_snapshot() { replay_world_windows(false); }

void on_menu_contents_drop() {
    if (split_role() == split_screen) {
        dirty_sync_screens().clear();
        dirty_sync_windows = false;
        remove_menu_labels(remote_python_owner);
    }
}
}

void init_menu_contents_split() {
    if (menu_split_wired) return;
    menu_split_wired = true;
    split_bridge_on("menu", on_menu_contents_msg);
    split_bridge_on_link(on_menu_contents_link_up, on_menu_contents_link_down);
    split_bridge_snapshot(on_menu_contents_snapshot);
    split_bridge_on_drop(on_menu_contents_drop);
}

#ifdef BLSE_OFFLINE_TESTS
std::size_t menu_contents_test_replay_size() { return world_window_replay().size(); }
#endif
}
