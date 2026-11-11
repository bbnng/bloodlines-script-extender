#ifndef BLSE_INI_FILES_H
#define BLSE_INI_FILES_H
// Settings files for mods (b0.5.37): Bin\loader\blse\config\<mod>.ini,
// which players edit with a text editor.
//
//   ; a comment (also # at the start of a line)
//   [Section]
//   key = value
//
// Sections and keys are matched without regard to case; spaces around them and around values are
// ignored; a value in double quotes keeps its spaces (the quotes are removed). Nothing after a value
// is taken for a comment ("#FF0000" is a value). Keys before the first section belong to section "".
// A key that appears twice: the first one counts. Files are UTF-8 (a byte-order mark is skipped), up
// to 1 MB. Writing keeps every other line as it was (comments included).
#include <string>
#include <vector>
namespace blse {
// The folder (with a trailing backslash); created when a file is first written.
void set_ini_folder(const std::wstring& folder);
// A mod's name: 1-63 of A-Z a-z 0-9 _ - . (not starting with '.').
bool valid_ini_name(const char* mod);
// A section or key: up to 127 characters, no line breaks, ']' or '=' (keys may not be empty).
bool valid_ini_section(const char* section);
bool valid_ini_key(const char* key);
bool valid_ini_value(const char* value); // up to 4095 characters, no line breaks

// On text (tests use these directly).
bool ini_lookup(const std::string& text, const char* section, const char* key, std::string& value);
// The text with the key set (value null: removed; a section left empty stays).
std::string ini_update(const std::string& text, const char* section, const char* key, const char* value);
// The text without the section if it holds no keys (its header, the blank and comment lines up to the
// next section, and the blank line before it when it is the last section); otherwise unchanged.
std::string ini_drop_empty_section(const std::string& text, const char* section);
std::vector<std::string> ini_section_names(const std::string& text);
std::vector<std::string> ini_key_names(const std::string& text, const char* section);

// On <folder>\<mod>.ini. False if the name is invalid, the file is missing or unreadable, or the key
// is absent.
bool ini_get(const char* mod, const char* section, const char* key, std::string& value);
// Creates the folder and the file if needed (written to a temporary file, then moved over the old).
bool ini_set(const char* mod, const char* section, const char* key, const char* value);
// Removes the section when it holds no keys (true also when there is nothing to remove).
bool ini_remove_empty_section(const char* mod, const char* section);
// False if the file is missing.
bool ini_sections(const char* mod, std::vector<std::string>& out);
bool ini_keys(const char* mod, const char* section, std::vector<std::string>& out);
}
#endif
