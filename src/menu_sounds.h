#ifndef BLSE_MENU_SOUNDS_H
#define BLSE_MENU_SOUNDS_H
// Menu sounds (b0.5.49). The game's vgui Button
// has no sounds of its own (only the main menu's CVMenuButton plays some), so mods give buttons
// sounds by rules: (owner, screen pattern, button pattern, kind) -> (file, volume, pitch).
//
// kinds: "hover" (the button lights up under the pointer), "leave" (it goes dark), "press" (the left
// mouse button goes down on it), "click" (it fires its action: mouse release, keyboard, menu_press).
// Patterns: '*' (any characters, '/' included) and '?' (one), case ignored. A button pattern with a
// '/' is matched against the whole path (as menu_panels shows it); without one, against the whole
// path or the button's own name (the last part). For one button and kind, a rule naming the button
// without wildcards beats a wildcard one; otherwise the rule set later wins. A file "" removes the
// rule. Setting a rule again (same owner, screen, button and kind) replaces it and makes it the latest.
//
// The rules are plain data (any thread, under a lock). Attaching them to buttons happens in
// menu_contents.cpp, at paints, only while rules exist (or blse.menu_hover has subscribers).
#include "message_bus.h"
#include <cstddef>
#include <string>
#include <utility>
#include <vector>
namespace blse {
enum class ButtonEvent { hover, leave, press, click };
bool button_event_from_name(const char* name, ButtonEvent& out);
const char* button_event_name(ButtonEvent e);

struct ButtonSoundRule {
    Owner owner = 0;
    std::string screen, button; // patterns
    ButtonEvent kind = ButtonEvent::hover;
    std::string file;           // below sound/
    float volume = 1.0f;        // 0..1
    int pitch = 100;            // 1..255, 100 normal
};
// False for a bad screen, button, kind or file (empty patterns, longer than 255 characters, a file of
// 260 characters or more) or when 512 rules exist. file "" removes the rule (true).
bool set_button_sound(Owner owner, const char* screen, const char* button, const char* kind, const char* file, float volume, int pitch);
void clear_button_sounds(Owner owner); // Python restart, plugin disabled, unloaded or declining to load
// The rules in order (oldest first); with a screen, those whose screen pattern matches it.
std::vector<ButtonSoundRule> button_sounds(const char* screen = nullptr);
bool button_sounds_exist();          // one quick check (no lock)
unsigned button_sounds_generation(); // changes whenever the rules change

// A button's places: (screen, path below it) for each open screen it is in, the nearest first.
typedef std::vector<std::pair<std::string, std::string>> ButtonPlaces;
// True if some rule's screen pattern matches the screen (worth walking its panels).
bool button_screen_named(const char* screen);
// True if some rule (any kind) names this button.
bool button_named(const ButtonPlaces& places);
// The sound for this button and kind: false if no rule names it.
bool button_sound_for(const ButtonPlaces& places, ButtonEvent kind, std::string& file, float& volume, int& pitch);

// Exposed for tests (patterns use entity_lump.h's wildcard_match).
bool button_pattern_matches(const std::string& pattern, const std::string& path);
// The index of the best rule in `rules` for this button and kind, -1 if none.
int best_button_sound(const std::vector<ButtonSoundRule>& rules, const ButtonPlaces& places, ButtonEvent kind);

// 0.8: process-split button sound bridge (WORLD -> SCREEN for Python).
void init_menu_sounds_split();
}
#endif
