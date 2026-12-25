// Offline tests for the mod file layer's pure parts: game paths, load order, the file index and
// conflicts, KeyValues merging, entity text and its patches.
// Usage: mod_files_test.exe [folder ...]  -- with folders, also checks that every .txt/.res file in
// them parses as KeyValues and survives a round trip, and that every .bsp's entity lump does too
// (used on the game's files; not part of build.cmd).
#include "entity_lump.h"
#include "keyvalues_merge.h"
#include "mod_paths.h"
#include "mod_files.h"
#include "mod_folders.h"
#include <algorithm>
#include <map>
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

static int failures = 0, checks = 0;
#define CHECK(cond) do { ++checks; if (!(cond)) { ++failures; std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define SECTION(name) std::printf("[%s]\n", name)
using namespace blse;

static std::string norm(const char* p) {
    char b[max_game_path + 1];
    return normalize_game_path(p, b) ? std::string(b) : std::string("<refused>");
}

// The folders of the mods on a real disk: what is skipped, and that a folder made, renamed or removed
// while the game runs is seen by the very next lookup.
static void test_mod_folders() {
    SECTION("mod folders: which mods can have a file");
    wchar_t temp[MAX_PATH], root[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    swprintf_s(root, L"%sblse_modfolders_%lu", temp, GetCurrentProcessId());
    const std::wstring r = root;
    for (const wchar_t* d : {L"", L"\\a", L"\\a\\Materials", L"\\a\\Materials\\Models", L"\\b", L"\\b\\sound"}) CreateDirectoryW((r + d).c_str(), nullptr);
    {
        ModFolders f;
        CHECK(f.may_have(0, "materials/x.vmt")); // not started: always yes
        CHECK(f.start(r, {r + L"\\a", r + L"\\b", r + L"\\gone"}) && f.active() && f.folder_count() == 3);
        CHECK(f.may_have(0, "materials\\models/x.vmt") && f.may_have(0, "MATERIALS/x.vmt"));
        CHECK(!f.may_have(0, "materials/models/character/x.vmt") && !f.may_have(0, "sound/x.wav"));
        CHECK(!f.may_have(1, "materials/x.vmt") && f.may_have(1, "sound/x.wav"));
        CHECK(f.may_have(2, "materials/x.vmt")); // cannot be read: always yes
        CHECK(f.may_have(1, "x.txt") && f.may_have(9, "materials/x.vmt")); // the mod's own folder; no such mod
        for (const char* odd : {"c:/x/y.vmt", "../a/x.vmt", "mater~1/x.vmt", "mat\xe9rial/x.vmt", "materials./x.vmt", "/x/y"}) CHECK(f.may_have(1, odd));
        CHECK(f.may_have(1, nullptr));
        CHECK(f.rescans() == 0);
        // Made in play, used at once.
        CreateDirectoryW((r + L"\\b\\materials").c_str(), nullptr);
        CHECK(f.may_have(1, "materials/x.vmt") && f.rescans() >= 1);
        MoveFileW((r + L"\\b\\materials").c_str(), (r + L"\\b\\scripts").c_str());
        CHECK(!f.may_have(1, "materials/x.vmt") && f.may_have(1, "scripts/x.txt"));
        int late = 0;
        const unsigned before = f.rescans();
        for (int i = 0; i < 40; ++i) {
            CreateDirectoryW((r + L"\\b\\scripts\\now").c_str(), nullptr);
            if (!f.may_have(1, "scripts/now/x.txt")) ++late;
            RemoveDirectoryW((r + L"\\b\\scripts\\now").c_str());
            if (f.may_have(1, "scripts/now/x.txt")) ++late;
        }
        CHECK(late == 0 && f.rescans() > before);
        // A mod that never stops making folders: watching ends, and every answer is yes again.
        for (int i = 0; i < 300 && f.active(); ++i) {
            CreateDirectoryW((r + L"\\b\\scripts\\now").c_str(), nullptr);
            f.may_have(1, "scripts/now/x.txt");
            RemoveDirectoryW((r + L"\\b\\scripts\\now").c_str());
        }
        CHECK(!f.active() && f.may_have(0, "sound/x.wav"));
    }
    for (const wchar_t* d : {L"\\a\\Materials\\Models", L"\\a\\Materials", L"\\a", L"\\b\\scripts", L"\\b\\sound", L"\\b", L""}) RemoveDirectoryW((r + d).c_str());
    CHECK(GetFileAttributesW(root) == INVALID_FILE_ATTRIBUTES);
}

static void test_paths() {
    SECTION("game paths");
    CHECK(norm("vdata/items/Foo.TXT") == "vdata/items/foo.txt");
    CHECK(norm("vdata\\items\\foo.txt") == "vdata/items/foo.txt");
    CHECK(norm("./vdata//items/./foo.txt") == "vdata/items/foo.txt");
    CHECK(norm("maps/") == "maps");
    CHECK(norm("/abs/x") == "<refused>");
    CHECK(norm("\\\\server\\x") == "<refused>");
    CHECK(norm("c:/game/x") == "<refused>");
    CHECK(norm("a/../b") == "<refused>");
    for (const char* p : {"a/.. /b", "a/.../b", "save./quick.sav", "python /x.py", "a/NUL.txt", "a/COM1.bin", "a/b:stream", "a/\"x", "a/*.txt", "a/b\n"})
        CHECK(norm(p) == "<refused>");
    CHECK(norm("dlg/santa monica/a.dlg") == "dlg/santa monica/a.dlg");
    CHECK(norm("") == "<refused>");
    CHECK(norm(".") == "<refused>");
    std::string longp(300, 'a');
    CHECK(norm(longp.c_str()) == "<refused>");
    std::string ok(max_game_path, 'b');
    CHECK(norm(ok.c_str()) == ok);
    std::string out;
    CHECK(!normalize_game_path(std::string("a\0b", 3), out));
    CHECK(normalize_game_path(std::string("Sound/X.wav"), out) && out == "sound/x.wav");
}

static void test_order() {
    SECTION("load order");
    const std::vector<std::string> present = {"Zeta", "alpha", "Beta", "gamma", "Off"};
    ModOrder o = resolve_mod_order(present, "# my order\r\n  gamma  \nBETA # comment\n-off\nmissing\n");
    CHECK(o.order.size() == 4);
    CHECK(o.order.size() == 4 && o.order[0] == "gamma" && o.order[1] == "Beta" && o.order[2] == "alpha" && o.order[3] == "Zeta");
    CHECK(o.disabled.size() == 1 && o.disabled[0] == "Off");
    CHECK(o.unlisted.size() == 2 && o.unlisted[0] == "alpha" && o.unlisted[1] == "Zeta");
    o = resolve_mod_order(present, "");
    CHECK(o.order.size() == 5 && o.order[0] == "alpha" && o.order[1] == "Beta" && o.order[4] == "Zeta");
    o = resolve_mod_order({}, "a\nb\n");
    CHECK(o.order.empty() && o.unlisted.empty());
    o = resolve_mod_order({"a"}, "\xEF\xBB\xBF" "a\na\n"); // a BOM; a name twice counts once
    CHECK(o.order.size() == 1 && o.unlisted.empty());
}

static void test_index() {
    SECTION("file index and conflicts");
    ModFileIndex idx;
    CHECK(idx.find("x") == nullptr);
    CHECK(idx.add(1, "vdata/items/Foo.txt", ModFileKind::replace, "B:foo"));
    CHECK(idx.add(0, "vdata\\items\\foo.txt", ModFileKind::replace, "A:foo"));
    CHECK(idx.add(2, "vdata/items/foo.txt", ModFileKind::merge_keyvalues, "C:merge"));
    CHECK(idx.add(0, "sound/a.wav", ModFileKind::replace, "A:a"));
    CHECK(idx.add(1, "dlg/x.dlg", ModFileKind::append, "B:x"));
    CHECK(!idx.add(1, "../x", ModFileKind::replace, "bad"));
    CHECK(!idx.add(-1, "x", ModFileKind::replace, "bad"));
    CHECK(idx.find("sound/a.wav") == nullptr); // not finished
    idx.finish();
    CHECK(idx.size() == 3);
    const ModFileEntry* e = idx.find("vdata/items/foo.txt");
    CHECK(e && e->sources.size() == 3 && e->winner == 1 && e->sources[1].file == "B:foo" && e->needs_build());
    CHECK(e && e->sources[0].mod == 0 && e->sources[2].mod == 2);
    const ModFileEntry* a = idx.find("sound/a.wav");
    CHECK(a && a->winner == 0 && !a->needs_build());
    const ModFileEntry* d = idx.find("dlg/x.dlg");
    CHECK(d && d->winner == -1 && d->needs_build());
    CHECK(idx.find("Sound/a.wav") == nullptr); // keys are normalized by the caller
    CHECK(idx.conflicts().size() == 1 && idx.conflicts()[0].path == "vdata/items/foo.txt" &&
          idx.conflicts()[0].mods.size() == 2 && idx.conflicts()[0].mods[0] == 0 && idx.conflicts()[0].mods[1] == 1);
    std::string path; ModFileKind kind;
    merge_target("dlg/x.dlg.append", path, kind);
    CHECK(path == "dlg/x.dlg" && kind == ModFileKind::append);
    merge_target("scripts/kb_act.lst.PREPEND", path, kind);
    CHECK(path == "scripts/kb_act.lst" && kind == ModFileKind::prepend);
    merge_target("vdata/system/feats.txt", path, kind);
    CHECK(path == "vdata/system/feats.txt" && kind == ModFileKind::merge_keyvalues);
    std::string t = "a\r\nb";
    append_text(t, "c\r\n");
    CHECK(t == "a\r\nb\r\nc\r\n");
    prepend_text(t, "z");
    CHECK(t == "z\r\na\r\nb\r\nc\r\n");
    std::string empty;
    append_text(empty, "x");
    CHECK(empty == "x");
}

static const char* const quests =
    "// header comment\r\n"
    "QuestTable\r\n{\r\n"
    "\tQuest\r\n\t{\r\n\t\t\"Title\"\t\t\"Sm_Pawnshop\"\r\n\t\t\"DisplayName\"\t\"Pawn\r\nshop\"\r\n"
    "\t\tCompletionState { \"ID\" \"1\" \"Description\" \"Find it\" }\r\n\t}\r\n"
    "\tQuest\r\n\t{\r\n\t\t\"Title\"\t\"Sm_Other\"\r\n\t\t\"Flag\" \"1\" // trailing\r\n\t}\r\n"
    "}\r\n";

static void test_keyvalues() {
    SECTION("KeyValues parse, format, merge");
    std::vector<KvNode> kv;
    std::string error;
    CHECK(parse_keyvalues(quests, kv));
    CHECK(kv.size() == 1 && kv[0].key == "QuestTable" && kv[0].block && kv[0].children.size() == 2);
    CHECK(kv.size() == 1 && kv[0].children[0].children[1].value == "Pawn\r\nshop"); // a line break inside a value
    std::vector<KvNode> again;
    CHECK(parse_keyvalues(format_keyvalues(kv), again) && format_keyvalues(again) == format_keyvalues(kv));
    CHECK(!parse_keyvalues("A { \"x\" \"1\" ", kv, &error) && !error.empty());
    CHECK(!parse_keyvalues("A { } }", kv, &error));
    CHECK(!parse_keyvalues("\"key\"", kv, &error));
    CHECK(!parse_keyvalues("\"unterminated", kv, &error));
    CHECK(parse_keyvalues("", kv) && kv.empty());
    CHECK(parse_keyvalues("\xEF\xBB\xBF" "a b", kv) && kv.size() == 1 && kv[0].key == "a" && kv[0].value == "b");
    CHECK(parse_keyvalues("a//c\nb", kv) && kv.size() == 1 && kv[0].key == "a" && kv[0].value == "b"); // `a` then comment: value on the next line

    // Merging: add a quest, change one by @match, remove one, set and add plain keys.
    std::string text = quests;
    const char* merge =
        "QuestTable\n{\n"
        "  +Quest { \"Title\" \"My_Quest\" CompletionState { \"ID\" \"1\" } }\n"
        "  Quest { \"@match\" \"Title=sm_pawnshop\" \"DisplayName\" \"Pawnshop\" CompletionState { \"+Note\" \"n\" } }\n"
        "  -Quest { \"@match\" \"Title=Sm_Other\" }\n"
        "  \"Version\" \"2\"\n"
        "}\n";
    CHECK(merge_keyvalues_text(text, merge, &error));
    CHECK(parse_keyvalues(text, kv) && kv.size() == 1);
    const auto& qt = kv[0].children;
    CHECK(qt.size() == 3);
    CHECK(qt.size() == 3 && qt[0].children[0].value == "Sm_Pawnshop" && qt[0].children[1].value == "Pawnshop");
    CHECK(qt.size() == 3 && qt[0].children[2].children.size() == 3 && qt[0].children[2].children[2].key == "Note");
    CHECK(qt.size() == 3 && qt[1].key == "Quest" && qt[1].children[0].value == "My_Quest");
    CHECK(qt.size() == 3 && qt[2].key == "Version" && qt[2].value == "2");
    // A mod's quest merge file (b0.5.48: journal quests are merge files), with its
    // comments, merged into a game-style table: the game's quest stays first, the mod's is added.
    if (FILE* f = std::fopen("tests\\data\\quests_santamonica_merge.txt", "rb")) {
        std::string example;
        char chunk[4096];
        for (std::size_t n; (n = std::fread(chunk, 1, sizeof(chunk), f)) > 0;) example.append(chunk, n);
        std::fclose(f);
        text = quests;
        CHECK(merge_keyvalues_text(text, example, &error));
        CHECK(parse_keyvalues(text, kv) && kv.size() == 1 && kv[0].children.size() == 3 && kv[0].children[2].key == "Quest" &&
              kv[0].children[2].children[0].value == "GuardTalk_Pass" && kv[0].children[2].children.size() == 4);
    } else {
        CHECK(!"tests\\data\\quests_santamonica_merge.txt not found (run from the repository root)");
    }
    // A @match that finds nothing adds the block (without the @match).
    text = quests;
    CHECK(merge_keyvalues_text(text, "QuestTable { Quest { \"@match\" \"Title=New\" \"Title\" \"New\" } }", &error));
    CHECK(parse_keyvalues(text, kv) && kv[0].children.size() == 3 && kv[0].children[2].children.size() == 1 && kv[0].children[2].children[0].key == "Title");
    // Sub-paths and several conditions.
    text = quests;
    CHECK(merge_keyvalues_text(text, "QuestTable { -Quest { \"@match\" \"CompletionState/ID=1\" \"@match\" \"Title=SM_PAWNSHOP\" } }", &error));
    CHECK(parse_keyvalues(text, kv) && kv[0].children.size() == 1 && kv[0].children[0].children[0].value == "Sm_Other");
    // Removing values; "-key" "value" only those with that value.
    std::vector<KvNode> base, add;
    CHECK(parse_keyvalues("L { \"a\" \"1\" \"a\" \"2\" \"b\" \"3\" }", base));
    CHECK(parse_keyvalues("L { \"-a\" \"2\" }", add));
    merge_keyvalues(base, add);
    CHECK(base[0].children.size() == 2 && base[0].children[0].value == "1" && base[0].children[1].key == "b");
    CHECK(parse_keyvalues("L { \"-b\" \"\" \"a\" \"9\" \"c\" \"4\" }", add));
    merge_keyvalues(base, add);
    CHECK(base[0].children.size() == 2 && base[0].children[0].value == "9" && base[0].children[1].key == "c");
    // A new root block.
    CHECK(parse_keyvalues("Other { \"x\" \"1\" }", add));
    merge_keyvalues(base, add);
    CHECK(base.size() == 2 && base[1].key == "Other");
    // Ill-formed instructions are noted and skipped.
    std::vector<std::string> notes;
    CHECK(parse_keyvalues("L { Quest { \"@match\" \"nonsense\" } \"+\" \"x\" }", add));
    merge_keyvalues(base, add, &notes);
    CHECK(notes.size() == 2 && base[0].children.size() == 2);
    // A merge that does not parse leaves the text alone.
    text = quests;
    CHECK(!merge_keyvalues_text(text, "L {", &error) && text == quests && !error.empty());
    text = "not { valid";
    CHECK(!merge_keyvalues_text(text, "L { }", &error) && text == "not { valid");
}

static const char* const lump =
    "{\n\"world_maxs\" \"1 2 3\"\n\"classname\" \"worldspawn\"\n}\n"
    "{\n\"classname\" \"npc_VHuman\"\n\"targetname\" \"bum1\"\n\"origin\" \"0 0 0\"\n}\n"
    "{\n\"classname\" \"func_door\"\n\"targetname\" \"door_1\"\n\"spawnflags\" \"256\"\n\"OnOpen\" \"relay_1,Trigger,,0,-1\"\n\"OnOpen\" \"relay_x,Trigger,,0,-1\"\n}\n"
    "{\n\"classname\" \"npc_VHuman\"\n\"targetname\" \"bum2\"\n}\n";

static void test_entities() {
    SECTION("entity text and patches");
    std::vector<EntityKeys> ents;
    std::string error;
    CHECK(parse_entity_text(lump, ents) && ents.size() == 4);
    CHECK(ents.size() == 4 && ents[2].size() == 5 && *entity_value(ents[2], "TARGETNAME") == "door_1");
    CHECK(format_entity_text(ents) == lump);
    CHECK(!parse_entity_text("{ \"a\" }", ents, &error));
    CHECK(!parse_entity_text("\"a\" \"b\"", ents, &error));
    CHECK(parse_entity_text("", ents) && ents.empty());
    CHECK(wildcard_match("bum*", "BUM12") && wildcard_match("b?m1", "bum1") && !wildcard_match("bum", "bum1") && wildcard_match("*", "") &&
          wildcard_match("a*b*c", "aXXbYc") && !wildcard_match("a*b", "acd"));

    const char* patch =
        "; Stripper-style patch\n"
        "# another comment\n"
        "// and another\n"
        "filter:\n{\n\"classname\" \"npc_vhuman\"\n\"targetname\" \"bum1\"\n}\n"
        "add:\n{\n\"classname\" \"prop_dynamic\"\n\"targetname\" \"my_prop\"\n}\n{\n\"classname\" \"info_target\"\n}\n"
        "modify:\n{\n match:\n {\n \"targetname\" \"door_*\"\n }\n replace:\n {\n \"spawnflags\" \"0\"\n \"notthere\" \"1\"\n }\n"
        " delete:\n {\n \"OnOpen\" \"relay_x*\"\n }\n insert:\n {\n \"OnOpen\" \"relay_2,Trigger,,0,-1\"\n }\n}\n"
        "remove:\n{\n\"classname\" \"worldspawn\"\n}\n"; // the world is never removed
    std::vector<EntityPatch> patches;
    CHECK(parse_entity_patches(patch, patches, &error));
    CHECK(patches.size() == 5);
    CHECK(parse_entity_text(lump, ents));
    const EntityPatchCount n = apply_entity_patches(ents, patches);
    CHECK(n.removed == 1 && n.added == 2 && n.modified == 1);
    CHECK(ents.size() == 5);
    CHECK(ents.size() == 5 && *entity_value(ents[0], "classname") == "worldspawn");
    CHECK(ents.size() == 5 && *entity_value(ents[1], "targetname") == "door_1" && *entity_value(ents[1], "spawnflags") == "0" &&
          !entity_value(ents[1], "notthere"));
    CHECK(ents.size() == 5 && ents[1].size() == 5 && ents[1][3].second == "relay_1,Trigger,,0,-1" && ents[1][4].second == "relay_2,Trigger,,0,-1");
    CHECK(ents.size() == 5 && *entity_value(ents[2], "targetname") == "bum2");
    CHECK(ents.size() == 5 && *entity_value(ents[3], "targetname") == "my_prop" && *entity_value(ents[4], "classname") == "info_target");
    // Errors.
    CHECK(!parse_entity_patches("bogus:\n{ }", patches, &error) && !error.empty());
    CHECK(!parse_entity_patches("{ \"a\" \"b\" }", patches, &error));            // no section
    CHECK(!parse_entity_patches("filter:\n{\n}\n", patches, &error));             // would remove everything
    CHECK(!parse_entity_patches("modify:\n{\n replace: { \"a\" \"b\" }\n}\n", patches, &error)); // no match
    CHECK(!parse_entity_patches("modify:\n{\n match: { \"a\" \"b\" }\n bogus: { }\n}\n", patches, &error));
    CHECK(parse_entity_patches("", patches) && patches.empty());
}

// ---------------------------------------------------------------- the layer, on a fake file system
namespace fakefs {
struct File { std::string name, data; std::size_t at = 0; };
std::vector<File> files = {{"vdata/system/list.txt", "List\r\n{\r\n\t\"a\"\t\"1\"\r\n}\r\n"}, {"dlg/a.dlg", "{1}{Hello}\r\n"}};
int opened = 0, closed = 0, fault = 0;
void* open(const char* name, const char*) {
    if (fault == 1) { SetLastError(ERROR_ACCESS_DENIED); return nullptr; }
    for (auto& f : files) if (f.name == name) { ++opened; f.at = 0; return &f; }
    return nullptr;
}
unsigned size_name(const char* name) { for (auto& f : files) if (f.name == name) return static_cast<unsigned>(f.data.size()); return 0; }
bool exists(const char* name) { for (auto& f : files) if (f.name == name) return true; return false; }
unsigned size(void* h) { auto& f = *static_cast<File*>(h); return static_cast<unsigned>(f.data.size() + (fault == 4 && f.at ? 1 : 0)); }
int read(void* buffer, int n, void* h) {
    if (fault == 2) return -1;
    if (fault == 3 && n) --n;
    File& f = *static_cast<File*>(h);
    const int k = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(n), f.data.size() - f.at));
    std::memcpy(buffer, f.data.data() + f.at, static_cast<std::size_t>(k));
    f.at += static_cast<std::size_t>(k);
    return k;
}
void close(void*) { ++closed; }
const ModFsFunctions functions = {open, size_name, exists, size, read, close};
}
static bool write_file(const std::wstring& path, const std::string& data) {
    for (std::size_t i = path.find(L'\\', 3); i != std::wstring::npos; i = path.find(L'\\', i + 1)) CreateDirectoryW(path.substr(0, i).c_str(), nullptr);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    const bool ok = data.empty() || WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &n, nullptr);
    CloseHandle(f);
    return ok;
}
static bool read_file(const std::string& path, std::string& out) {
    HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    char b[4096]; DWORD n = 0;
    const bool ok = ReadFile(f, b, sizeof(b), &n, nullptr) != 0;
    CloseHandle(f);
    out.assign(b, n);
    return ok;
}
static void remove_tree(const std::wstring& dir) {
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &d);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring n = d.cFileName;
            if (n == L"." || n == L"..") continue;
            if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(dir + L"\\" + n);
            else DeleteFileW((dir + L"\\" + n).c_str());
        } while (FindNextFileW(h, &d));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}
static bool upper_filter(void*, const char*, std::string& data) {
    for (char& c : data) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return true;
}
static bool map_filter(void* user, const char* map, std::string& text) {
    ++*static_cast<int*>(user);
    if (_stricmp(map, "testmap")) return false;
    text += "{\n\"classname\" \"from_filter\"\n}\n";
    return true;
}
static bool ends(const std::string& s, const char* tail) {
    const std::size_t n = std::strlen(tail);
    return s.size() >= n && _stricmp(s.c_str() + s.size() - n, tail) == 0;
}

static void test_base_read_failures() {
    SECTION("merge base absence, failures, retry and overlay precedence");
    wchar_t cwd[MAX_PATH]; GetCurrentDirectoryW(MAX_PATH, cwd);
    const std::wstring root = std::wstring(cwd) + L"\\build\\base_read_fixture\\";
    const char* key = "vdata/system/list.txt";
    const std::wstring merge = root + L"mods\\A\\blse\\merge\\vdata\\system\\list.txt";
    const auto original = fakefs::files;
    CHECK(write_file(merge, "List { b 2 }"));
    for (int fault : {1, 2, 3, 4}) {
        mod_files_test_start(root, &fakefs::functions);
        fakefs::fault = fault;
        const int opens = fakefs::opened, closes = fakefs::closed;
        CHECK(mod_files_test_resolve(key) == key);
        CHECK(fakefs::opened - opens == fakefs::closed - closes);
        fakefs::fault = 0;
        std::string text;
        const std::string target = mod_files_test_resolve(key);
        CHECK(target != key && read_file(target, text));
        CHECK(text.find("\"a\"") != std::string::npos && text.find("\"b\"") != std::string::npos);
        const int built_opens = fakefs::opened;
        CHECK(mod_files_test_resolve(key) == target && fakefs::opened == built_opens);
        mod_files_test_reset();
    }
    fakefs::files.clear(); // actual absence still creates a file from additions
    mod_files_test_start(root, &fakefs::functions);
    std::string text;
    CHECK(read_file(mod_files_test_resolve(key), text) && text.find("\"b\"") != std::string::npos);
    mod_files_test_reset();
    fakefs::files = original;
    // Failure of a merge instruction must not cache the base without that instruction.
    mod_files_test_start(root, &fakefs::functions);
    HANDLE merge_locked = CreateFileW(merge.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(merge_locked != INVALID_HANDLE_VALUE);
    CHECK(mod_files_test_resolve(key) == key);
    if (merge_locked != INVALID_HANDLE_VALUE) CloseHandle(merge_locked);
    CHECK(read_file(mod_files_test_resolve(key), text) && text.find("\"b\"") != std::string::npos);
    mod_files_test_reset();
    const std::wstring overlay = root + L"mods\\A\\vdata\\system\\list.txt";
    CHECK(write_file(overlay, "List { overlay 7 }"));
    mod_files_test_start(root, &fakefs::functions);
    // A real Windows sharing denial after scan, then retry without rescanning.
    HANDLE locked = CreateFileW(overlay.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(locked != INVALID_HANDLE_VALUE);
    CHECK(mod_files_test_resolve(key) == key);
    if (locked != INVALID_HANDLE_VALUE) CloseHandle(locked);
    CHECK(read_file(mod_files_test_resolve(key), text) && text.find("overlay") != std::string::npos && text.find("\"b\"") != std::string::npos);
    // Provided content deliberately overrides the indexed overlay.
    CHECK(mod_provide_file(key, "List { provided 8 }", 19));
    CHECK(read_file(mod_files_test_resolve(key), text) && text.find("provided") != std::string::npos);
    mod_files_test_reset();
    remove_tree(root.substr(0, root.size() - 1));
}
static void test_layer() {
    SECTION("mod folders on a fake file system");
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    const std::wstring root = std::wstring(temp) + L"blse_mod_files_test_" + std::to_wstring(GetCurrentProcessId()) + L"\\"; // per process: builds may run side by side
    remove_tree(root.substr(0, root.size() - 1));
    CHECK(write_file(root + L"mods\\Alpha\\vdata\\items\\X.txt", "alpha"));
    CHECK(write_file(root + L"mods\\Beta\\vdata\\items\\x.txt", "beta"));
    CHECK(write_file(root + L"mods\\Alpha\\readme.txt", "not a game file"));
    CHECK(write_file(root + L"mods\\Alpha\\save\\quick.sav", "never"));
    CHECK(write_file(root + L"mods\\Alpha\\blse\\merge\\vdata\\system\\list.txt", "List { \"b\" \"2\" }"));
    CHECK(write_file(root + L"mods\\Beta\\blse\\merge\\vdata\\system\\list.txt", "List { \"a\" \"9\" }"));
    CHECK(write_file(root + L"mods\\Beta\\blse\\merge\\dlg\\a.dlg.append", "{2}{World}\r\n"));
    CHECK(write_file(root + L"mods\\Beta\\blse\\maps\\TestMap.txt", "filter:\n{\n\"targetname\" \"bum1\"\n}\nadd:\n{\n\"classname\" \"info_target\"\n}\n"));
    CHECK(write_file(root + L"mods\\Off\\vdata\\items\\x.txt", "off"));
    CHECK(write_file(root + L"config\\loadorder.txt", "-Off\n")); // where 0.6 kept it: moved to mods\ (0.7)
    mod_files_test_start(root, &fakefs::functions);
    CHECK(mod_list().size() == 2 && mod_list()[0].name == "Alpha" && mod_list()[1].name == "Beta");
    std::string order;
    CHECK(read_file(std::string(temp, temp + wcslen(temp)) + "blse_mod_files_test_" + std::to_string(GetCurrentProcessId()) + "\\mods\\loadorder.txt", order) && order == "-Off\nAlpha\r\nBeta\r\n"); // the player's lines stay as written
    CHECK(GetFileAttributesW((root + L"config\\loadorder.txt").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(mod_conflict_count() == 1 && mod_conflicts().size() == 1 && mod_conflicts()[0] == "vdata/items/x.txt: Alpha < Beta");
    CHECK(mod_file_owner("VDATA\\items\\x.TXT") == "Beta" && mod_file_owner("vdata/system/list.txt") == "(merged)" && mod_file_owner("nothing").empty());
    CHECK(mod_file_owner("readme.txt").empty() && mod_file_owner("save/quick.sav").empty());
    const std::string x = mod_files_test_resolve("VData\\Items\\X.txt");
    CHECK(ends(x, "\\mods\\Beta\\vdata\\items\\x.txt"));
    CHECK(mod_files_test_resolve("other/file.txt") == "other/file.txt");
    CHECK(mod_files_test_resolve("c:/abs/vdata/items/x.txt") == "c:/abs/vdata/items/x.txt");
    // A merged file: the game's base, Alpha's merge, then Beta's.
    const std::string list = mod_files_test_resolve("vdata/system/list.txt");
    std::string text;
    CHECK(ends(list, "\\cache\\files\\vdata\\system\\list.txt") && read_file(list, text));
    CHECK(text == "\"List\"\r\n{\r\n\t\"a\"\t\"9\"\r\n\t\"b\"\t\"2\"\r\n}\r\n");
    const int opened = fakefs::opened;
    CHECK(mod_files_test_resolve("vdata/system/list.txt") == list && fakefs::opened == opened); // built once
    const std::string dlg = mod_files_test_resolve("dlg/a.dlg");
    CHECK(read_file(dlg, text) && text == "{1}{Hello}\r\n{2}{World}\r\n");
    // Scripts and plugins: a provided file, a filter.
    CHECK(mod_provide_file("scripts/new.txt", "made", 4));
    CHECK(!mod_provide_file("../x", "no", 2) && !mod_provide_file("save/x.sav", "no", 2));
    CHECK(!mod_provide_file("scripts/.. /.. /escape.txt", "no", 2));
    CHECK(read_file(mod_files_test_resolve("scripts/new.txt"), text) && text == "made");
    CHECK(mod_file_owner("scripts/new.txt") == "(provided)");
    CHECK(mod_add_file_filter(7, "dlg/*.dlg", upper_filter, nullptr));
    CHECK(read_file(mod_files_test_resolve("dlg/a.dlg"), text) && text == "{1}{HELLO}\r\n{2}{WORLD}\r\n"); // rebuilt
    CHECK(read_file(mod_files_test_resolve("vdata/items/x.txt"), text) && text == "beta"); // no filter: the mod's file itself
    mod_remove_filters(7);
    CHECK(read_file(mod_files_test_resolve("dlg/a.dlg"), text) && text == "{1}{Hello}\r\n{2}{World}\r\n");
    CHECK(mod_provide_file("scripts/new.txt", nullptr, 0) && mod_files_test_resolve("scripts/new.txt") == "scripts/new.txt");
    // an engine restart that loaded filesystem_stdio.dll again.
    {
        const void* old_fs = reinterpret_cast<const void*>(0x10000000);
        const void* new_fs = reinterpret_cast<const void*>(0x24000000);
        CHECK(!mod_files_fs_loaded_again(nullptr, new_fs, false) && !mod_files_fs_loaded_again(old_fs, old_fs, false));
        CHECK(mod_files_fs_loaded_again(old_fs, new_fs, false) && mod_files_fs_loaded_again(old_fs, nullptr, false));
        CHECK(mod_files_fs_loaded_again(old_fs, old_fs, true)); // the same address, the original code back
        CHECK(mod_provide_file("scripts/kept.txt", "kept", 4) && mod_add_file_filter(7, "dlg/*.dlg", upper_filter, nullptr));
        bool cleared = false;
        CHECK(!mod_files_reload_seen());
        CHECK(!mod_files_test_reload(old_fs, old_fs, false, &cleared) && !cleared && !mod_files_reload_seen()); // Steam: hooks in place, kept
        CHECK(mod_files_test_reload(old_fs, new_fs, false, &cleared) && cleared && mod_files_reload_seen() && !mod_files_reload_seen());
        CHECK(mod_files_test_reload(old_fs, old_fs, true, &cleared) && cleared && mod_files_reload_seen());
        // The layer's own data survives: mod files, merges, provided files and filters are served again.
        CHECK(ends(mod_files_test_resolve("vdata/items/x.txt"), "\\mods\\Beta\\vdata\\items\\x.txt"));
        CHECK(read_file(mod_files_test_resolve("scripts/kept.txt"), text) && text == "kept");
        CHECK(read_file(mod_files_test_resolve("dlg/a.dlg"), text) && text == "{1}{HELLO}\r\n{2}{WORLD}\r\n");
        CHECK(read_file(mod_files_test_resolve("vdata/system/list.txt"), text) && text == "\"List\"\r\n{\r\n\t\"a\"\t\"9\"\r\n\t\"b\"\t\"2\"\r\n}\r\n");
        mod_remove_filters(7);
        CHECK(mod_provide_file("scripts/kept.txt", nullptr, 0));
    }
    // Map entities: Beta's patch file, then a filter; other maps untouched.
    const char* lump = "{\n\"classname\" \"worldspawn\"\n}\n{\n\"classname\" \"npc_vhuman\"\n\"targetname\" \"bum1\"\n}\n";
    const char* other = mod_patch_map_entities("othermap", lump);
    CHECK(other == lump);
    int calls = 0;
    CHECK(mod_add_map_filter(7, map_filter, &calls));
    const char* patched = mod_patch_map_entities("TESTMAP", lump);
    CHECK(patched != lump && std::string(patched) == "{\n\"classname\" \"worldspawn\"\n}\n{\n\"classname\" \"info_target\"\n}\n{\n\"classname\" \"from_filter\"\n}\n");
    CHECK(mod_patch_map_entities("othermap", lump) == lump && calls == 2);
    mod_remove_filters(7);
    mod_files_test_reset();
    CHECK(mod_list().empty() && mod_patch_map_entities("testmap", lump) == lump);
    remove_tree(root.substr(0, root.size() - 1));
}

// ---------------------------------------------------------------- optional: the game's own files
static bool read_all(const std::wstring& path, std::string& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart < (512ll << 20);
    if (ok) {
        out.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD n = 0;
        ok = out.empty() || (ReadFile(f, &out[0], static_cast<DWORD>(out.size()), &n, nullptr) && n == out.size());
    }
    CloseHandle(f);
    return ok;
}
static unsigned kv_files = 0, kv_failed = 0, bsp_files = 0, bsp_failed = 0, entities_seen = 0;
static void scan(const std::wstring& dir) {
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring name = d.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring path = dir + L"\\" + name;
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { scan(path); continue; }
        const std::size_t dot = name.find_last_of(L'.');
        std::wstring ext = dot == std::wstring::npos ? L"" : name.substr(dot);
        for (wchar_t& c : ext) c = static_cast<wchar_t>(towlower(c));
        std::string text;
        if ((ext == L".txt" || ext == L".res") && read_all(path, text)) {
            std::vector<KvNode> kv, again;
            std::string error;
            ++kv_files;
            if (!parse_keyvalues(text, kv, &error)) { ++kv_failed; std::printf("  not KeyValues: %ls (%s)\n", path.c_str(), error.c_str()); continue; }
            if (!parse_keyvalues(format_keyvalues(kv), again) || format_keyvalues(again) != format_keyvalues(kv)) { ++failures; std::printf("  ROUND TRIP FAILED: %ls\n", path.c_str()); }
            if (_wcsicmp(name.c_str(), L"stats.txt") == 0) { // the game's own stats.txt must pass the size check
                const std::string why = stats_file_problem(text);
                ++checks;
                if (!why.empty()) { ++failures; std::printf("  FAILED: %ls: %s\n", path.c_str(), why.c_str()); }
                else std::printf("  stats.txt fits: %ls\n", path.c_str());
            }
        } else if (ext == L".bsp" && read_all(path, text) && text.size() > 8 + 64 * 16) {
            // Source BSP v19/20 header: ident, version, lumps[64] {offset, length, version, fourCC}; lump 0 = entities
            ++bsp_files;
            unsigned offset = 0, length = 0;
            std::memcpy(&offset, &text[8], 4);
            std::memcpy(&length, &text[12], 4);
            if (offset + static_cast<unsigned long long>(length) > text.size()) { ++bsp_failed; continue; }
            std::string ents(text, offset, length);
            const std::size_t nul = ents.find('\0');
            if (nul != std::string::npos) ents.resize(nul);
            std::vector<EntityKeys> list, again;
            std::string error;
            if (!parse_entity_text(ents, list, &error)) { ++bsp_failed; std::printf("  entity text does not parse: %ls (%s)\n", path.c_str(), error.c_str()); continue; }
            entities_seen += static_cast<unsigned>(list.size());
            if (!parse_entity_text(format_entity_text(list), again) || again != list) { ++failures; std::printf("  ENTITY ROUND TRIP FAILED: %ls\n", path.c_str()); }
        }
    } while (FindNextFileW(h, &d));
    FindClose(h);
}


// b0.5.48: .dlg line merges, mod.ini, requirements, the order of new folders, merge conflicts.
static void test_loader_b0548() {
    SECTION("line merges, mod.ini, requirements");
    // .dlg rows: one per line, "{ number }..." first.
    CHECK(dlg_row_number("{\t11\t}{\tHi\t}") == 11 && dlg_row_number("  { 7 }{ x }") == 7 && dlg_row_number("x { 1 }") == -1 &&
          dlg_row_number("{ a }{ x }") == -1 && dlg_row_number("") == -1);
    std::string base = "{ 1 }{ One }{ One }{ # }\r\n{ 2 }{ Two }{ Two }{ 0 }\r\n{ 3 }{ Three }{ Three }{ 0 }\r\n";
    std::vector<int> numbers;
    CHECK(merge_dlg_lines(base, "// a comment\n{ 2 }{ Deux }{ Deux }{ 0 }\n{ 9 }{ Nine }{ Nine }{ 0 }\n{ 3 }{ }{ }{ 0 }\n", &numbers));
    CHECK(base == "{ 1 }{ One }{ One }{ # }\r\n{ 2 }{ Deux }{ Deux }{ 0 }\r\n{ 3 }{ }{ }{ 0 }\r\n{ 9 }{ Nine }{ Nine }{ 0 }\r\n");
    CHECK(numbers.size() == 3 && numbers[0] == 2 && numbers[1] == 9 && numbers[2] == 3);
    std::string same = base;
    CHECK(!merge_dlg_lines(same, "no rows here", nullptr) && same == base);
    // Load order: a later merge of the same line wins.
    CHECK(merge_dlg_lines(base, "{ 2 }{ Later }{ Later }{ 0 }", nullptr) && base.find("Later") != std::string::npos && base.find("Deux") == std::string::npos);
    std::string path;
    ModFileKind kind;
    merge_target("dlg/Santa Monica/nurse.dlg", path, kind);
    CHECK(kind == ModFileKind::merge_lines && path == "dlg/Santa Monica/nurse.dlg");
    merge_target("dlg/x.dlg.append", path, kind);
    CHECK(kind == ModFileKind::append && path == "dlg/x.dlg");

    // mod.ini
    ModManifest m;
    std::string error;
    CHECK(parse_mod_manifest("[mod]\r\nname = Guard Talk\r\nversion = 1.2\r\nrequires_blse = b0.5.48\r\nrequires = base_mod >= 2.0, other\r\n", m, error));
    CHECK(m.present && m.name == "Guard Talk" && m.version == "1.2" && m.requires_blse == "b0.5.48" && m.requires.size() == 2 &&
          m.requires[0].name == "base_mod" && m.requires[0].min_version == "2.0" && m.requires[1].name == "other");
    CHECK(!parse_mod_manifest("[mod]\nversion = one\n", m, error) && !error.empty());
    CHECK(!parse_mod_manifest("[mod]\nrequires = bad name!\n", m, error));
    CHECK(parse_mod_manifest("[mod]\nname = Default Split\n", m, error) && m.split_aware == SplitAware::auto_detect && m.split_aware_text.empty());
    CHECK(parse_mod_manifest("[mod]\nsplit_aware = 1\n", m, error) && m.split_aware == SplitAware::both && m.split_aware_text == "both");
    CHECK(parse_mod_manifest("[mod]\nsplit_aware = both\n", m, error) && m.split_aware == SplitAware::both && m.split_aware_text == "both");
    CHECK(parse_mod_manifest("[mod]\nsplit_aware = 0\n", m, error) && m.split_aware == SplitAware::world_only && m.split_aware_text == "world");
    CHECK(parse_mod_manifest("[mod]\nsplit_aware = world\n", m, error) && m.split_aware == SplitAware::world_only && m.split_aware_text == "world");
    CHECK(parse_mod_manifest("[mod]\nsplit_aware = auto\n", m, error) && m.split_aware == SplitAware::auto_detect && m.split_aware_text.empty());
    CHECK(!parse_mod_manifest("[mod]\nsplit_aware = maybe\n", m, error) && !error.empty());

    // Requirements: a missing, too old or off mod switches the mod needing it off (and so on).
    ModManifest base_m, needs_new_base, needs_blse, needs_missing, needs_needs_missing, plain;
    base_m.version = "1.5";
    parse_mod_manifest("[mod]\nrequires = base_mod >= 2.0\n", needs_new_base, error);
    parse_mod_manifest("[mod]\nrequires_blse = b9.0\n", needs_blse, error);
    parse_mod_manifest("[mod]\nrequires = nowhere\n", needs_missing, error);
    parse_mod_manifest("[mod]\nrequires = needs_missing\n", needs_needs_missing, error);
    const std::vector<std::string> order = {"base_mod", "needs_new_base", "needs_blse", "needs_missing", "needs_needs_missing", "plain"};
    std::vector<std::string> refused, warnings;
    check_mod_requirements(order, {base_m, needs_new_base, needs_blse, needs_missing, needs_needs_missing, plain}, "b0.5.48", refused, warnings);
    CHECK(refused.size() == 6 && refused[0].empty() && refused[5].empty());
    CHECK(refused[1].find("2.0") != std::string::npos && refused[2].find("b9.0") != std::string::npos);
    CHECK(refused[3].find("nowhere") != std::string::npos && refused[4].find("which is off") != std::string::npos);
    // A required mod later in the order: a warning (its files win), not refused.
    ModManifest needs_base_ok;
    parse_mod_manifest("[mod]\nrequires = base_mod\n", needs_base_ok, error);
    check_mod_requirements({"needs_base_ok", "base_mod"}, {needs_base_ok, base_m}, "b0.5.48", refused, warnings);
    CHECK(refused[0].empty() && warnings.size() == 1 && warnings[0].find("move needs_base_ok below it") != std::string::npos);

    // New folders: the ones they need first, otherwise alphabetical.
    std::map<std::string, ModManifest> manifests;
    ModManifest needs_zeta;
    parse_mod_manifest("[mod]\nrequires = Zeta\n", needs_zeta, error);
    manifests["alpha"] = needs_zeta;
    std::vector<std::string> fresh = {"beta", "Zeta", "alpha"};
    sort_new_mods(fresh, manifests);
    CHECK(fresh.size() == 3 && fresh[0] == "Zeta" && fresh[1] == "alpha" && fresh[2] == "beta");

    // What KeyValues merges change (conflicts) and what they only add.
    std::vector<KvNode> merge;
    CHECK(parse_keyvalues("MapNames { \"sm_apartment_1\" \"x\" \"+extra\" \"y\" }\n"
                          "QuestTable { +Quest { \"Title\" \"New\" } Quest { \"@match\" \"Title=Sm_Pawnshop\" \"DisplayName\" \"P\" } -Quest { \"@match\" \"Title=Old\" } }", merge));
    const std::vector<std::string> touched = keyvalues_touched(merge);
    CHECK(touched.size() == 3 && touched[0] == "mapnames/sm_apartment_1" && touched[1] == "questtable/quest[title=old]" &&
          touched[2] == "questtable/quest[title=sm_pawnshop]/displayname");
}

// ---------------------------------------------------------------- mod files (b0.5.49)
static void test_merge_details() {
    SECTION("merge order, skipped merges, notes, provide_file, mod_info");
    // One mod's sources of one path: a fixed order of kinds, whatever order the scan found them in.
    ModFileIndex idx;
    CHECK(idx.add(0, "a/x.txt", ModFileKind::prepend, "P"));
    CHECK(idx.add(1, "a/x.txt", ModFileKind::append, "B"));
    CHECK(idx.add(0, "a/x.txt", ModFileKind::append, "A"));
    CHECK(idx.add(0, "a/x.txt", ModFileKind::merge_keyvalues, "M"));
    CHECK(idx.add(0, "a/x.txt", ModFileKind::replace, "R"));
    idx.finish();
    const ModFileEntry* e = idx.find("a/x.txt");
    CHECK(e && e->sources.size() == 5 && e->sources[0].file == "R" && e->sources[1].file == "M" && e->sources[2].file == "A" &&
          e->sources[3].file == "P" && e->sources[4].file == "B" && e->winner == 0);
    // Skipped merge instructions are reported.
    std::string text = "List { \"a\" \"1\" }";
    std::vector<std::string> notes;
    std::string error;
    CHECK(merge_keyvalues_text(text, "\"+\" \"x\"\nList { \"b\" \"2\" }", &error, &notes) && notes.size() == 1 && text.find("\"b\"") != std::string::npos);

    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    const std::wstring root = std::wstring(temp) + L"blse_mod_files_merge_" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    remove_tree(root.substr(0, root.size() - 1));
    CHECK(write_file(root + L"mods\\A\\blse\\merge\\cfg\\config.cfg.append", "bind x quit\r\n"));
    CHECK(write_file(root + L"mods\\A\\blse\\merge\\save\\quick.sav.append", "never"));
    CHECK(write_file(root + L"mods\\A\\blse\\merge\\vdata\\system\\list.txt", "List { \"b\" \"2\" }"));
    CHECK(write_file(root + L"mods\\B\\mod.ini", "[mod]\r\nname = Bee Mod\r\nversion = 2.1\r\n"));
    CHECK(write_file(root + L"mods\\B\\vdata\\items\\b.txt", "b"));
    // Notepad's "Unicode" (UTF-16 LE): read as any other, so its requirements count.
    const wchar_t unicode_ini[] = L"\xFEFF[mod]\r\nname = Se\u00e4\r\nrequires = nosuch\r\n";
    CHECK(write_file(root + L"mods\\C\\mod.ini", std::string(reinterpret_cast<const char*>(unicode_ini), sizeof(unicode_ini) - 2)));
    CHECK(text_file_utf8("\xEF\xBB\xBFx") == "x" && text_file_utf8("\xFF\xFE").empty() && text_file_utf8("ab") == "ab" && text_file_utf8("").empty());
    CHECK(text_file_utf8(std::string("\xFE\xFF\0A\0\xE4", 6)) == "A\xC3\xA4" && text_file_utf8("\xFE\xFF").empty()); // big endian
    const wchar_t unicode_order[] = L"\xFEFF" L"A\r\n-B\r\n";
    CHECK(write_file(root + L"mods\\loadorder.txt", std::string(reinterpret_cast<const char*>(unicode_order), sizeof(unicode_order) - 2)));
    mod_files_test_start(root, &fakefs::functions);
    // Merges never reach the player's settings or saves (as full files).
    CHECK(mod_file_owner("cfg/config.cfg").empty() && mod_file_owner("save/quick.sav").empty());
    CHECK(mod_files_test_resolve("cfg/config.cfg") == "cfg/config.cfg");
    CHECK(mod_file_owner("vdata/system/list.txt") == "(merged)");
    // provide_file rebuilds only its own path.
    const std::string list = mod_files_test_resolve("vdata/system/list.txt");
    CHECK(ends(list, "\\cache\\files\\vdata\\system\\list.txt"));
    const int opened = fakefs::opened;
    CHECK(mod_provide_file("scripts/other.txt", "x", 1));
    CHECK(mod_files_test_resolve("vdata/system/list.txt") == list && fakefs::opened == opened);
    std::string got;
    CHECK(read_file(mod_files_test_resolve("scripts/other.txt"), got) && got == "x");
    CHECK(mod_provide_file("scripts/other.txt", "y", 1) && read_file(mod_files_test_resolve("scripts/other.txt"), got) && got == "y");
    // mod_info of a switched-off mod still shows its mod.ini.
    std::vector<std::pair<std::string, std::string>> info;
    CHECK(mod_info("b", info));
    std::map<std::string, std::string> fields(info.begin(), info.end());
    CHECK(fields["name"] == "Bee Mod" && fields["version"] == "2.1" && fields["loaded"] == "0" && fields["folder"] == "B");
    CHECK(mod_info("c", info));
    fields = std::map<std::string, std::string>(info.begin(), info.end());
    CHECK(fields["name"] == "Se\xC3\xA4" && fields["loaded"] == "0" && fields["reason"].find("nosuch") != std::string::npos);
    mod_files_test_reset();
    remove_tree(root.substr(0, root.size() - 1));
}

// A stats.txt with `n` Stat blocks in each group (the game's sizes when n is empty).
static std::string stats_text(int attributes, int abilities, int disciplines, int active) {
    std::string t = "StatData\r\n{\r\n\tGeneral\r\n\t{\r\n\t}\r\n";
    const struct { const char* name; int n; } groups[] = {{"Attributes", attributes}, {"Abilities", abilities}, {"Disciplines", disciplines}, {"ActiveDisciplines", active}};
    for (const auto& g : groups) {
        t += std::string("\t") + g.name + "\r\n\t{\r\n\t\tCosts\r\n\t\t{\r\n\t\t}\r\n";
        for (int i = 0; i < g.n; ++i) t += "\t\tStat\r\n\t\t{\r\n\t\t\t\"InternalName\"\t\"S" + std::to_string(i) + "\"\r\n\t\t}\r\n";
        t += "\t}\r\n";
    }
    return t + "}\r\n";
}

static void test_stats_guard() {
    SECTION("stats.txt: the stat groups keep the game's sizes (before release)");
    CHECK(stats_file_problem(stats_text(35, 13, 17, 17)).empty());
    CHECK(stats_file_problem(stats_text(35, 13, 18, 17)) == "Disciplines has 18 Stat entries, the game has room for exactly 17");
    CHECK(stats_file_problem(stats_text(35, 13, 17, 16)) == "ActiveDisciplines has 16 Stat entries, the game has room for exactly 17");
    CHECK(stats_file_problem(stats_text(36, 13, 17, 17)).find("Attributes has 36") == 0);
    CHECK(stats_file_problem("Other { }") == "it has no StatData block");
    CHECK(!stats_file_problem("StatData {").empty()); // unclosed: its groups are missing

    // A mod's merge that adds an 18th Discipline: the game reads its own stats.txt; one that renames
    // a Discipline (same count) is served.
    fakefs::files.push_back({"vdata/system/stats.txt", stats_text(35, 13, 17, 17)});
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    const std::wstring root = std::wstring(temp) + L"blse_mod_files_stats_" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    remove_tree(root.substr(0, root.size() - 1));
    CHECK(write_file(root + L"mods\\Bad\\blse\\merge\\vdata\\system\\stats.txt",
                     "StatData { Disciplines { +Stat { \"InternalName\" \"New_Power\" } } ActiveDisciplines { +Stat { \"InternalName\" \"Active_New_Power\" } } }"));
    mod_files_test_start(root, &fakefs::functions);
    CHECK(mod_files_test_resolve("vdata/system/stats.txt") == "vdata/system/stats.txt"); // the game's own
    mod_files_test_reset();
    remove_tree(root.substr(0, root.size() - 1));
    CHECK(write_file(root + L"mods\\Good\\blse\\merge\\vdata\\system\\stats.txt",
                     "StatData { Disciplines { Stat { \"@match\" \"InternalName=S16\" \"InternalName\" \"Renamed\" } } }"));
    mod_files_test_start(root, &fakefs::functions);
    const std::string good = mod_files_test_resolve("vdata/system/stats.txt");
    std::string text;
    CHECK(ends(good, "\\cache\\files\\vdata\\system\\stats.txt") && read_file(good, text) && text.find("Renamed") != std::string::npos &&
          stats_file_problem(text).empty());
    mod_files_test_reset();
    remove_tree(root.substr(0, root.size() - 1));
    // A whole replacement with a wrong count is refused too.
    CHECK(write_file(root + L"mods\\Whole\\vdata\\system\\stats.txt", stats_text(35, 13, 18, 18)));
    mod_files_test_start(root, &fakefs::functions);
    CHECK(mod_files_test_resolve("vdata/system/stats.txt") == "vdata/system/stats.txt");
    mod_files_test_reset();
    remove_tree(root.substr(0, root.size() - 1));
    fakefs::files.pop_back();
}

int wmain(int argc, wchar_t** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // External fixture prepared by mod_scan_test.ps1: a linked folder is read like an ordinary one,
    // and a link back to a parent folder ends at the depth limit instead of looping.
    if (argc == 3 && !std::wcscmp(argv[1], L"--scan-fixture")) {
        mod_files_test_start(std::wstring(argv[2]) + L"\\", &fakefs::functions);
        CHECK(mod_file_owner("vdata/ordinary.txt") == "A");
        CHECK(mod_file_owner("vdata/linked/outside.txt") == "A");
        CHECK(mod_file_owner("vdata/loop/vdata/ordinary.txt") == "A"); // walked, but not forever
        mod_files_test_reset();
        return failures ? 1 : 0;
    }
    test_paths(); test_mod_folders();
    test_order();
    test_index();
    test_keyvalues();
    test_loader_b0548();
    test_entities();
    test_layer();
    test_base_read_failures();
    test_merge_details();
    test_stats_guard();
    if (argc > 1) {
        SECTION("the game's files");
        for (int i = 1; i < argc; ++i) scan(argv[i]);
        std::printf("  %u KeyValues files (%u are not KeyValues), %u maps (%u failed), %u entities\n", kv_files, kv_failed, bsp_files, bsp_failed, entities_seen);
    }
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
