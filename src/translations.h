#ifndef BLSE_TRANSLATIONS_H
#define BLSE_TRANSLATIONS_H
// Translated strings for mods (b0.5.38).
//
// Bin\loader\blse\translations\<mod>_<language>.txt, one string a line: a key, a tab (or '='), the
// text. UTF-8 (with or without a BOM) or UTF-16 LE with a BOM. Keys are matched
// without regard to case, with or without a leading '$'; "\n", "\t" and "\\" in the text are a line
// break, a tab and a backslash; lines starting with ';', '#' or "//" are comments.
// A key missing from the language's file is looked up in <mod>_english.txt, then the key itself is
// returned, so a mod shows something readable without files.
// The language: "language" in [Translations] of Bin\loader\blse\blse.ini; "auto" or missing = Windows' display
// language (english, german, french, russian, ...). Bloodlines itself has no language setting (each
// translation of the game replaces its files).
#include <string>
#include <vector>
namespace blse {
void set_translations_folder(const std::wstring& folder);
// Reads the language again (from blse.ini or Windows) and forgets loaded files (Python restarts too).
void reload_translations();
std::string translation_language();
// The text for `key` in `mod`'s files (UTF-8); the key (without its '$') if there is none. False only
// for an invalid mod name or key.
bool translate(const char* mod, const char* key, std::string& out);
// The keys of `mod`'s file for the current language (or English when it has none), in file order.
bool translation_keys(const char* mod, std::vector<std::string>& out);

// b0.5.43:
// Placeholders: "$FOUND{5}{$GOLD}" looks up FOUND ("Found {} {}") and fills each {} with the next
// parameter in order; a parameter starting with '$' is translated too (in the same way, up to 4 deep).
// translate() above handles them too.
// Any mod's text: the key is looked up in every translations\*_<language>.txt (then *_english.txt),
// files in name order; true and the translation if there is one, else false and `text` unchanged.
bool translate_text(const char* text, std::string& out);
// What BLSE's interface functions show for a text a mod gives them (HUD text and hints, on-screen
// text, labels, buttons, window titles, field hints): a text starting with '$' that has a
// translation in any mod's files is translated; any other text is shown as given.
std::string ui_text(const char* text);
// Exposed for tests: "{}" in `templ` replaced by `params` in order (extra "{}" stay).
std::string fill_placeholders(const std::string& templ, const std::vector<std::string>& params);
// "$KEY{a}{b}" -> "$KEY" and {"a", "b"}; false if the braces do not match.
bool split_placeholders(const std::string& text, std::string& key, std::vector<std::string>& params);

// Exposed for tests.
struct TranslationEntry { std::string key, text; };
// Parses a file's bytes (UTF-8 or UTF-16 LE with BOM) into entries; later duplicates win on lookup.
std::vector<TranslationEntry> parse_translations(const std::string& bytes);
// The lower-case English name of a Windows primary language id (LANG_GERMAN -> "german"), "english" if unknown.
const char* language_name(unsigned primary_language);
// For tests: a fixed language instead of blse.ini / Windows ("" returns to them).
void set_translation_language_for_tests(const char* language);
}
#endif
