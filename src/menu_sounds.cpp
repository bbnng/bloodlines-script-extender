// Menu sounds' rules: see menu_sounds.h. The buttons' side is in menu_contents.cpp.
#include "menu_sounds.h"
#include "entity_lump.h" // wildcard_match: '*' and '?', case ignored
#include "python_module.h"
#include "split_bridge.h"
#include "split_link.h"
#include <atomic>
#include <cstring>
#include <mutex>
namespace blse {
namespace {
constexpr std::size_t max_rules = 512, max_pattern = 255, max_file = 260;
std::mutex rules_lock;
std::vector<ButtonSoundRule>& rules() { static std::vector<ButtonSoundRule> v; return v; }
std::atomic<bool> any_rules{false};
std::atomic<unsigned> generation{1};
void changed() {
    any_rules = !rules().empty();
    ++generation;
}
bool has_wildcard(const std::string& s) { return s.find_first_of("*?") != std::string::npos; }
bool valid_pattern(const char* s) { return s && *s && std::strlen(s) <= max_pattern; }
}

bool button_event_from_name(const char* name, ButtonEvent& out) {
    if (!name) return false;
    if (!_stricmp(name, "hover")) out = ButtonEvent::hover;
    else if (!_stricmp(name, "leave")) out = ButtonEvent::leave;
    else if (!_stricmp(name, "press")) out = ButtonEvent::press;
    else if (!_stricmp(name, "click")) out = ButtonEvent::click;
    else return false;
    return true;
}

const char* button_event_name(ButtonEvent e) {
    switch (e) {
    case ButtonEvent::hover: return "hover";
    case ButtonEvent::leave: return "leave";
    case ButtonEvent::press: return "press";
    case ButtonEvent::click: return "click";
    }
    return "";
}

bool button_pattern_matches(const std::string& pattern, const std::string& path) {
    if (pattern.empty()) return false;
    if (wildcard_match(pattern.c_str(), path.c_str())) return true;
    if (pattern.find('/') != std::string::npos) return false;
    const std::size_t slash = path.rfind('/');
    return slash != std::string::npos && wildcard_match(pattern.c_str(), path.c_str() + slash + 1);
}

int best_button_sound(const std::vector<ButtonSoundRule>& v, const ButtonPlaces& places, ButtonEvent kind) {
    int best = -1;
    bool best_exact = false;
    for (std::size_t i = 0; i < v.size(); ++i) {
        const ButtonSoundRule& r = v[i];
        if (r.kind != kind) continue;
        bool hit = false;
        for (const auto& p : places)
            if (wildcard_match(r.screen.c_str(), p.first.c_str()) && button_pattern_matches(r.button, p.second)) { hit = true; break; }
        if (!hit) continue;
        const bool exact = !has_wildcard(r.button);
        // Later rules come later: an equally specific one replaces the best so far.
        if (best < 0 || exact || !best_exact) {
            best = static_cast<int>(i);
            best_exact = exact;
        }
    }
    return best;
}

bool set_button_sound(Owner owner, const char* screen, const char* button, const char* kind, const char* file, float volume, int pitch) {
    ButtonEvent k;
    if (!valid_pattern(screen) || !valid_pattern(button) || !button_event_from_name(kind, k) || !file || std::strlen(file) >= max_file)
        return false;
    if (!(volume >= 0.0f)) volume = 0.0f; // also NaN
    if (volume > 1.0f) volume = 1.0f;
    if (pitch < 1) pitch = 1;
    if (pitch > 255) pitch = 255;
    try {
        std::lock_guard<std::mutex> hold(rules_lock);
        auto& v = rules();
        for (auto it = v.begin(); it != v.end(); ++it) {
            if (it->owner != owner || it->kind != k || _stricmp(it->screen.c_str(), screen) || _stricmp(it->button.c_str(), button)) continue;
            v.erase(it);
            break;
        }
        if (*file) {
            if (v.size() >= max_rules) { changed(); return false; }
            ButtonSoundRule r;
            r.owner = owner;
            r.screen = screen;
            r.button = button;
            r.kind = k;
            r.file = file;
            r.volume = volume;
            r.pitch = pitch;
            v.push_back(r);
        }
        changed();
        if (split_role() == split_world && owner == python_owner && split_linked()) {
            LinkWriter w;
            w.u8(1u);
            w.str(screen);
            w.str(button);
            w.u8(static_cast<std::uint8_t>(k));
            w.str(file);
            w.f32(volume);
            w.i32(pitch);
            split_bridge_send("btnsnd", w);
        }
        return true;
    } catch (...) {
        return false;
    }
}

void clear_button_sounds(Owner owner) {
    bool had = false;
    try {
        std::lock_guard<std::mutex> hold(rules_lock);
        auto& v = rules();
        for (std::size_t k = v.size(); k-- > 0;)
            if (v[k].owner == owner) { v.erase(v.begin() + static_cast<std::ptrdiff_t>(k)); had = true; }
        changed();
    } catch (...) {}
    if (had && split_role() == split_world && owner == python_owner && split_linked()) {
        LinkWriter w;
        w.u8(2u);
        split_bridge_send("btnsnd", w);
    }
}

std::vector<ButtonSoundRule> button_sounds(const char* screen) {
    std::vector<ButtonSoundRule> out;
    std::lock_guard<std::mutex> hold(rules_lock);
    for (const auto& r : rules())
        if (!screen || wildcard_match(r.screen.c_str(), screen)) out.push_back(r);
    return out;
}

bool button_sounds_exist() { return any_rules; }
unsigned button_sounds_generation() { return generation; }

bool button_screen_named(const char* screen) {
    if (!screen || !any_rules) return false;
    std::lock_guard<std::mutex> hold(rules_lock);
    for (const auto& r : rules()) if (wildcard_match(r.screen.c_str(), screen)) return true;
    return false;
}

bool button_named(const ButtonPlaces& places) {
    if (!any_rules) return false;
    std::lock_guard<std::mutex> hold(rules_lock);
    for (const auto& r : rules())
        for (const auto& p : places)
            if (wildcard_match(r.screen.c_str(), p.first.c_str()) && button_pattern_matches(r.button, p.second)) return true;
    return false;
}

bool button_sound_for(const ButtonPlaces& places, ButtonEvent kind, std::string& file, float& volume, int& pitch) {
    if (!any_rules) return false;
    try {
        std::lock_guard<std::mutex> hold(rules_lock);
        const int i = best_button_sound(rules(), places, kind);
        if (i < 0) return false;
        const ButtonSoundRule& r = rules()[static_cast<std::size_t>(i)];
        file = r.file;
        volume = r.volume;
        pitch = r.pitch;
        return true;
    } catch (...) {
        return false;
    }
}

namespace {
bool btnsnd_split_wired = false;

void send_btnsnd_snapshot(bool clear_first) {
    if (split_role() != split_world || !split_linked()) return;
    if (clear_first) {
        LinkWriter wc;
        wc.u8(2u);
        split_bridge_send("btnsnd", wc);
    }
    std::vector<ButtonSoundRule> snap;
    {
        std::lock_guard<std::mutex> hold(rules_lock);
        for (const auto& r : rules()) if (r.owner == python_owner) snap.push_back(r);
    }
    for (const auto& r : snap) {
        LinkWriter w;
        w.u8(1u);
        w.str(r.screen);
        w.str(r.button);
        w.u8(static_cast<std::uint8_t>(r.kind));
        w.str(r.file);
        w.f32(r.volume);
        w.i32(r.pitch);
        split_bridge_send("btnsnd", w);
    }
}

void on_btnsnd_msg(LinkReader& r) {
    if (split_role() != split_screen) return;
    const std::uint8_t op = r.u8();
    if (!r.ok()) return;
    if (op == 1u) {
        const std::string screen = r.str();
        const std::string button = r.str();
        const std::uint8_t kind = r.u8();
        const std::string file = r.str();
        const float volume = r.f32();
        const int pitch = r.i32();
        if (!r.at_end() || kind > 3) return;
        set_button_sound(remote_python_owner, screen.c_str(), button.c_str(),
                         button_event_name(static_cast<ButtonEvent>(kind)), file.c_str(), volume, pitch);
    } else if (op == 2u) {
        if (!r.at_end()) return;
        clear_button_sounds(remote_python_owner);
    }
}

void on_btnsnd_link_up() { send_btnsnd_snapshot(true); }
void on_btnsnd_snapshot() { send_btnsnd_snapshot(false); }
void on_btnsnd_drop() { if (split_role() == split_screen) clear_button_sounds(remote_python_owner); }
}

void init_menu_sounds_split() {
    if (btnsnd_split_wired) return;
    btnsnd_split_wired = true;
    split_bridge_on("btnsnd", on_btnsnd_msg);
    split_bridge_on_link(on_btnsnd_link_up, nullptr);
    split_bridge_snapshot(on_btnsnd_snapshot);
    split_bridge_on_drop(on_btnsnd_drop);
}
}
