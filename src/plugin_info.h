#ifndef BLSE_PLUGIN_INFO_H
#define BLSE_PLUGIN_INFO_H
// Plugin information and load order (b0.5.26): what a plugin declares with BLSE_PLUGIN_INFO, version
// comparison, dependency parsing and the order plugins are loaded in.
#include "blse_api.h"
#include <string>
#include <vector>
namespace blse {
struct PluginDependency { std::string name, min_version; };
struct PluginMeta {
    std::string file;           // file name without .dll
    std::string name;           // declared name, or the file name
    std::string version, author, description, requires_blse;
    std::vector<PluginDependency> dependencies;
    bool declared = false;      // has a BLSE_Plugin export
};
// Compares dotted version numbers ("1.10" > "1.9"); a leading letter prefix is ignored ("b0.5.26").
// Missing parts count as 0 ("1.2" == "1.2.0"). Returns <0, 0, >0.
int compare_versions(const char* a, const char* b);
// Version text: optional letters, then digits separated by dots ("1", "1.2.0", "b0.5.26").
bool valid_version(const char* text);
// 1-63 characters from [A-Za-z0-9_.-].
bool valid_plugin_name(const char* name);
// "a, b>=1.2; c" -> {a}, {b, 1.2}, {c}. False (with `error`) for malformed entries.
bool parse_dependencies(const char* text, std::vector<PluginDependency>& out, std::string& error);
// Copies a plugin's declared information (the strings may be in the plugin's memory; read under a
// fault guard). False with `error` if it is malformed. `file` is the DLL name without .dll.
bool read_plugin_info(const BLSE_PluginInfo* info, std::string file, PluginMeta& out, std::string& error); // file by value: callers pass out.file

// The load order for `plugins`: dependencies first, otherwise by file name. `refused[i]` receives
// the reason plugin i is not loaded ("" if it is): BLSE too old, a missing, too old or refused
// dependency, a dependency cycle, or a duplicate name. `order` lists the plugins to load.
void plan_load_order(const std::vector<PluginMeta>& plugins, const char* blse_version, std::vector<std::size_t>& order,
                     std::vector<std::string>& refused);
// Checks one plugin's own requirement on BLSE ("" if it is met).
std::string check_blse_requirement(const PluginMeta& plugin, const char* blse_version);
}
#endif
