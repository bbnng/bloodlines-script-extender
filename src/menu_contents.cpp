#include "scene_view.h"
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
#include "split_bridge.h"
#include "split_link.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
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
constexpr int max_panels = 512, max_depth = 16, max_children = 1024;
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
// Menu sounds (the section at the end of this file).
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
    add_sound_slots(&button_vtable[1], reinterpret_cast<void* const*>(base + rva_button_vtable)); // hover and press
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
        if (ready) add_sound_slots(&check_vtable[1], reinterpret_cast<void* const*>(base + rva_check_vtable));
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

bool menu_panels(const char* screen, std::vector<MenuPanel>& out) {
    out.clear();
    if (!on_menu_thread()) return false;
    const unsigned root = screen_root(screen);
    if (!root) return false;
    walk(root, "", 0, out);
    return true;
}

MenuResult menu_set_text(const char* screen, const char* path, const char* text_given) {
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
    unsigned vpanel = 0;
    const MenuResult found = locate(screen, path, vpanel);
    if (found != MenuResult::ok) return found;
    void* fn = slot_of(vgui_panels(), slot_set_visible); // BLSE's own hook, which then calls the game's
    return fn && call_set_visible(fn, vgui_panels(), vpanel, visible) ? MenuResult::ok : MenuResult::failed;
}

MenuResult menu_move(const char* screen, const char* path, int x, int y, int w, int h) {
    unsigned vpanel = 0;
    const MenuResult found = locate(screen, path, vpanel);
    if (found != MenuResult::ok) return found;
    return move(vgui_panels(), vpanel, x, y, w, h);
}

MenuResult menu_set_image(const char* screen, const char* path, const char* image) {
    if (!image || !*image) return MenuResult::failed;
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    if (kind_of(object) != kind_image) return MenuResult::wrong_kind;
    return set_image_of(object, image);
}

MenuResult menu_press(const char* screen, const char* path) {
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    if (kind_of(object) != kind_button) return MenuResult::wrong_kind;
    void* fn = slot_of(object, slot_do_click);
    if (!code_is(fn, code_do_click, sizeof(code_do_click))) return MenuResult::failed;
    return call_void(fn, object) ? MenuResult::ok : MenuResult::failed;
}

MenuResult menu_command(const char* screen, const char* path, const char* command) {
    if (!command) return MenuResult::failed;
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    if (kind_of(object) == kind_other) return MenuResult::wrong_kind; // not a vgui2 panel
    void* fn = slot_of(object, slot_on_command);
    return fn && call_narrow(fn, object, command) ? MenuResult::ok : MenuResult::failed;
}

MenuResult menu_add_label(Owner owner, const char* screen, const char* parent_path, const char* name, const char* text,
                          int x, int y, int w, int h) {
    const std::string shown = text ? ui_text(text) : std::string(); // "$KEY" translated (b0.5.43)
    return add_panel(NewKind::label, owner, screen, parent_path, name, text ? shown.c_str() : nullptr, x, y, w, h);
}

MenuResult menu_add_button(Owner owner, const char* screen, const char* parent_path, const char* name, const char* text,
                           int x, int y, int w, int h) {
    const std::string shown = text ? ui_text(text) : std::string(); // "$KEY" translated (b0.5.43)
    return add_panel(NewKind::button, owner, screen, parent_path, name, text ? shown.c_str() : nullptr, x, y, w, h);
}

MenuResult menu_add_image(Owner owner, const char* screen, const char* parent_path, const char* name, const char* image,
                          int x, int y, int w, int h) {
    return add_panel(NewKind::image, owner, screen, parent_path, name, image, x, y, w, h);
}

MenuResult menu_remove(Owner owner, const char* screen, const char* path) {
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
constexpr std::size_t panel_fg = 0x20, panel_bg = 0x24, panel_paint_bg = 0x29, entry_font = 0x124, entry_multiline = 0xb1;
constexpr int slot_repaint = 6, slot_set_bg = 50, slot_set_fg = 51, slot_paint_border = 62, slot_paint_bg = 63, slot_set_font = 118, slot_get_font = 119;
constexpr std::size_t panel_paint_border = 0x28;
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
    std::uint32_t fg, bg, font;             // wanted (colors in the panel's byte order)
    std::uint32_t old_fg, old_bg, old_font; // the game's own (also what the game set since: a panel that
    bool old_paint_bg;                      // applies its scheme after it was restyled)
    std::uint32_t seen_fg, seen_bg, seen_font; // what the panel held after BLSE last looked or set it
    bool seen_paint_bg;
};
std::vector<Style>& styles() { static std::vector<Style> v; return v; }

const void* without_sounds(const void* vtable); // a sound copy's original vtable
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
    return true;
}
void restore_style(const Style& s) {
    if (!style_alive(s)) return;
    if (s.fg_set) put_fg(s.object, s.old_fg);
    if (s.bg_set) put_bg(s.object, s.old_bg, s.old_paint_bg);
    if (s.font_set) put_font(s.object, s.kind, s.old_font);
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

MenuResult menu_set_font(Owner owner, const char* screen, const char* path, const char* face, int size, int weight) {
    if (!valid_font_face(face) || size < 6 || size > 128 || weight < 100 || weight > 900) return MenuResult::failed;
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
// Forgets the panels added inside a window (they go with it) and the window.
void forget_window(const std::string& name) {
    auto& v = added();
    for (auto it = v.begin(); it != v.end();) it = !_stricmp(it->screen.c_str(), name.c_str()) ? v.erase(it) : it + 1;
    auto& ws = windows();
    for (auto it = ws.begin(); it != ws.end();) it = !_stricmp(it->name.c_str(), name.c_str()) ? ws.erase(it) : it + 1;
}
}

MenuResult window_create(Owner owner, const char* name, const char* title_given, int x, int y, int w, int h) {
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
        if (show_panel(window_vpanel(*existing), true)) existing->shown = true;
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
    if (split_refuse_window_feature("menus", "this is the world process of the split; menus live in the game window's process")) return MenuResult::failed;
    if (!on_menu_thread() || !vgui_panels()) return MenuResult::failed;
    Window* w = window_named(name);
    if (!w) return MenuResult::not_open;
    if (w->owner != owner) return MenuResult::wrong_kind;
    if (!show_panel(window_vpanel(*w), visible)) return MenuResult::failed;
    w->shown = visible;
    return MenuResult::ok;
}

MenuResult window_remove(Owner owner, const char* name) {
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

std::vector<std::string> window_names() {
    std::vector<std::string> out;
    for (const auto& w : windows()) if (window_alive(w)) out.push_back(w.name);
    return out;
}

namespace {
// Owners whose panels go at the next paint: they were removed off the main thread (a plugin that
// crashed elsewhere), where destroying VGUI panels would race the game's painting.
std::mutex removal_lock;
std::vector<Owner> removals;
}

void remove_menu_labels(Owner owner) {
    menu_unblock_owner(owner); // plain data: also before menus are installed (a plugin loading)
    if (!on_menu_thread()) {
        if (!vgui_panels()) return; // menus not installed: nothing was added
        try { std::lock_guard<std::mutex> hold(removal_lock); removals.push_back(owner); } catch (...) {}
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
        try { scenes_client_shutdown(); } catch (...) {} // scene renderables are client.dll objects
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

bool set_armed_ok(void* fn);
void menu_sounds_tick();
bool any_button_added() {
    for (const auto& a : added()) if (a.vtable == &button_vtable[1]) return true;
    return false;
}
}

void menu_tick() {
    if (!on_menu_thread()) return;
    std::vector<Owner> gone;
    try { std::lock_guard<std::mutex> hold(removal_lock); gone.swap(removals); } catch (...) {}
    for (Owner o : gone) remove_menu_labels(o);
    adopt_shown_main_menu(); // the first main menu was never listed open
    try { menu_sounds_tick(); } catch (...) {} // one quick check unless sounds or hover listeners exist
    // Panels that are gone are forgotten; clicks VGUI delivered since the last paint are published
    // (here, not inside the game's click code: a subscriber may remove the button).
    try {
        auto& v = added();
        v.erase(std::remove_if(v.begin(), v.end(), [](const Added& a) { return !alive(a); }), v.end());
        std::vector<void*> clicks;
        clicks.swap(pending_clicks);
        for (void* object : clicks) publish_click(object);
    } catch (...) {}
    // Styles: gone panels are forgotten, the others set again where the game changed them (b0.5.37).
    {
        auto& st = styles();
        for (auto it = st.begin(); it != st.end();) {
            if (!style_alive(*it)) { it = st.erase(it); continue; }
            apply_style(*it);
            ++it;
        }
    }
    // Windows the player closed (their close button hides them) or the game deleted (b0.5.36).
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
            if (MessageBus* bus = menu_bus()) bus->publish(BLSE_MSG_WINDOW_CLOSED, n.data(), n.size());
        }
    } catch (...) {}
    try { poll_widgets(); } catch (...) {} // b0.5.46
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
            void* fn = slot_of(a.object, slot_set_armed); // BLSE's sound wrapper, which calls the game's
            if (set_armed_ok(fn) && call_bool(fn, a.object, over)) a.armed = over;
        }
        if (pressed != a.pressed) {
            void* fn = slot_of(a.object, slot_force_depressed);
            if (code_is(fn, code_force_depressed, sizeof(code_force_depressed)) && call_bool(fn, a.object, pressed)) {
                a.pressed = pressed;
                if (pressed) button_event(a.object, ButtonEvent::press); // VGUI does not see this press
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
        button_event(object, ButtonEvent::click); // VGUI did not deliver this click (no slot 150)
        publish_click(object);
    }
}

// --- b0.5.46: controls, lists, values ---
namespace {
std::string shown_text(const char* text) { return text ? ui_text(text) : std::string(); }
}

MenuResult menu_add_checkbox(Owner owner, const char* screen, const char* parent_path, const char* name, const char* text, bool checked,
                             int x, int y, int w, int h) {
    void* made = nullptr;
    bool fresh = false;
    const std::string shown = shown_text(text);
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
    void* made = nullptr;
    bool fresh = false;
    return add_widget(Widget::list, owner, screen, parent_path, name, nullptr, 0, x, y, w, h, &made, &fresh);
}

MenuResult menu_list_add(Owner owner, const char* screen, const char* list_path, const char* row, const char* text, int height) {
    if (!row || !*row || std::strchr(row, '/') || row[0] == '#' || height < 8 || height > 512) return MenuResult::failed;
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
    unsigned vpanel = 0;
    void* object = nullptr;
    const MenuResult found = locate(screen, path, vpanel, &object);
    if (found != MenuResult::ok) return found;
    return value_of(object, out) ? MenuResult::ok : MenuResult::wrong_kind;
}

MenuResult menu_set_value(const char* screen, const char* path, const char* value) {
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

// ---------------------------------------------------------------- menu sounds
// The game's Button (client.dll's and GameUI.dll's copies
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
        if (button_sound_for(places, e, file, volume, pitch)) play_ui_sound(file.c_str(), volume, pitch);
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
}
