#include "items.h"
#include "blse_api.h"
#include "game_files.h"
#include "split_bridge.h"
#include "split_link.h"
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cerrno>
namespace blse {
namespace {
const char* const supported_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr std::uint32_t rva_item_tree = 0x89d7c8;
constexpr int max_nodes = 4096;
const unsigned char* tree = nullptr;        // vampire.dll's records
const unsigned char* client_tree = nullptr; // client.dll's (its own parse of the same files)
bool client_tree_set = false;               // tests set it; else looked up in client.dll once
// Before init_items (scripts run before it, and again at an engine restart) changes are only
// remembered; for an unknown build they are refused.
enum class Binding { unknown, bound, unsupported };
Binding binding = Binding::unknown;

// The record of node i if it is a parsed item, else null. No C++ objects (SEH).
unsigned char* record_at(const unsigned char* t, int i) {
    __try {
        auto* nodes = *reinterpret_cast<unsigned char* const*>(t + 4);
        if (!nodes || i < 0 || i >= max_nodes) return nullptr;
        unsigned char* node = nodes + static_cast<std::size_t>(i) * item_node_size;
        if (*reinterpret_cast<const unsigned short*>(node) == static_cast<unsigned short>(i)) return nullptr; // free node
        unsigned char* r = node + item_record;
        if (r[0] != 1 || r[item_classname] == 0) return nullptr; // not parsed
        return r;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
// The nodes the tree has handed out (m_TotalElements, +0x16). The allocation (+8) can be larger,
// and the nodes past m_TotalElements are uninitialized memory (CUtlRBTree::NewNode, 0x1025c800).
int node_count(const unsigned char* t) {
    if (!t) return 0;
    __try {
        const int allocated = *reinterpret_cast<const int*>(t + 8);
        int n = *reinterpret_cast<const unsigned short*>(t + 0x16);
        if (n > allocated) n = allocated;
        return n < 0 ? 0 : n > max_nodes ? max_nodes : n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
// Copies a char array field (NUL-terminated within `limit`); false if unreadable.
bool copy_field(const unsigned char* r, std::size_t offset, std::size_t limit, char* out, std::size_t size) {
    out[0] = 0;
    __try {
        std::size_t i = 0;
        for (; i + 1 < size && i < limit && r[offset + i]; ++i) out[i] = static_cast<char>(r[offset + i]);
        out[i] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
        return false;
    }
}
int read_int(const unsigned char* r, std::size_t offset) {
    __try { return *reinterpret_cast<const int*>(r + offset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool write_text(unsigned char* r, std::size_t offset, std::size_t limit, const char* text) {
    __try {
        std::size_t i = 0;
        for (; i + 1 < limit && text[i]; ++i) r[offset + i] = static_cast<unsigned char>(text[i]);
        r[offset + i] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool write_int(unsigned char* r, std::size_t offset, int value) {
    __try { *reinterpret_cast<int*>(r + offset) = value; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool code_matches(const unsigned char* code, const unsigned char* expected, const unsigned char* mask, std::size_t size) {
    __try {
        for (std::size_t i = 0; i < size; ++i) if (mask[i] && code[i] != expected[i]) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
const unsigned char* read_pointer(const unsigned char* p) {
    __try { return *reinterpret_cast<const unsigned char* const*>(p); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// client.dll's GetFileWeaponInfoFromHandle (0x101a4770): handle 0xffff gives a blank record, else
// node array + handle * 0x5f324 + 0xc; the node array is read from the tree's +4, whose address is
// in the code (mov ecx,[0x1061993c]): the tree is 4 bytes before it.
constexpr std::uint32_t rva_client_lookup = 0x1a4770;
const unsigned char code_client_lookup[38] = {
    0x8B, 0x44, 0x24, 0x04, 0x66, 0x3D, 0xFF, 0xFF, 0x75, 0x06, 0xB8, 0, 0, 0, 0, 0xC3, 0x25, 0xFF, 0xFF,
    0x00, 0x00, 0x8B, 0x0D, 0, 0, 0, 0, 0x69, 0xC0, 0x24, 0xF3, 0x05, 0x00, 0x8D, 0x44, 0x08, 0x0C, 0xC3};
const unsigned char mask_client_lookup[38] = {
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
const unsigned char* find_client_tree() {
    if (client_tree_set) return client_tree;
    if (!tree || split_role() == split_world) return nullptr; // world process never loads client.dll
    HMODULE client = GetModuleHandleW(L"client.dll");
    if (!client) return nullptr; // not loaded yet: tried again later
    client_tree_set = true;
    const auto* base = reinterpret_cast<const unsigned char*>(client);
    const unsigned char* code = base + rva_client_lookup;
    if (!code_matches(code, code_client_lookup, mask_client_lookup, sizeof(code_client_lookup))) return nullptr;
    const unsigned char* nodes_at = read_pointer(code + 23);
    if (!nodes_at) return nullptr;
    client_tree = nodes_at - 4;
    return client_tree;
}

// Every parsed record of `classname` in a tree (one at most in practice).
unsigned char* find_record(const unsigned char* t, const char* classname) {
    if (!t) return nullptr;
    const int n = node_count(t);
    char text[128];
    for (int i = 0; i < n; ++i) {
        unsigned char* r = record_at(t, i);
        if (r && copy_field(r, item_classname, 128, text, sizeof(text)) && !_stricmp(text, classname)) return r;
    }
    return nullptr;
}

// ---------------------------------------------------------------- changes (b0.5.33)
struct FieldSpec { const char* name; std::size_t offset, limit; bool text; };
const FieldSpec fields[] = {
    {"name", item_printname, 128, true},
    {"description", item_description, 0x2000, true},
    {"price", item_worth, 0, false},
    {"sell_price", item_sell, 0, false},
    {"weight", item_weight, 0, false},
    // A weapon's ammunition (its first magazine): what the barter screen shows and charges for it.
    {"ammo_name", item_ammo_name, 128, true},
    {"ammo_description", item_ammo_description, 0x2000, true},
    {"ammo_price", item_ammo_worth, 0, false},
};
const FieldSpec* field_named(const char* name) {
    for (const auto& f : fields) if (name && !_stricmp(f.name, name)) return &f;
    return nullptr;
}
struct Change { Owner owner; std::string classname; const FieldSpec* field; std::string text; int number; bool from_link; };
struct Original { std::string classname; const FieldSpec* field; std::string text; int number; }; // the game's own value
std::vector<Change>& changes() { static std::vector<Change> v; return v; }
std::vector<Original>& originals() { static std::vector<Original> v; return v; }
int seen_nodes = -1;        // both trees' node counts at the last application
int seen_server_nodes = -1; // vampire.dll's, at the last look for new items
std::vector<std::string>& known_classes() { static std::vector<std::string> v; return v; }
bool items_split_wired = false;

bool same_item(const std::string& a, const std::string& b) { return !_stricmp(a.c_str(), b.c_str()); }

Original* original_of(const std::string& classname, const FieldSpec* field) {
    for (auto& o : originals()) if (o.field == field && same_item(o.classname, classname)) return &o;
    return nullptr;
}

// Writes the value into each loaded record; the first time, the game's own value is kept.
int write_value(const std::string& classname, const FieldSpec* field, const std::string& text, int number) {
    int written = 0;
    const unsigned char* trees[2] = {tree, find_client_tree()};
    for (const unsigned char* t : trees) {
        unsigned char* r = find_record(t, classname.c_str());
        if (!r) continue;
        if (!original_of(classname, field)) {
            Original o{classname, field, std::string(), 0};
            if (field->text) {
                std::string buffer(field->limit, '\0');
                copy_field(r, field->offset, field->limit, &buffer[0], buffer.size());
                o.text = buffer.c_str();
            } else {
                o.number = read_int(r, field->offset);
            }
            originals().push_back(o);
        }
        const bool ok = field->text ? write_text(r, field->offset, field->limit, text.c_str()) : write_int(r, field->offset, number);
        if (ok) ++written;
    }
    return written;
}

bool parse_number(const char* text, int& out) {
    if (!text || !*text) return false;
    char* end = nullptr;
    errno = 0;
    const long v = std::strtol(text, &end, 10);
    if (errno || *end || v < -1000000000L || v > 1000000000L) return false;
    out = static_cast<int>(v);
    return true;
}

void write_item_link(LinkWriter& w, const ItemLinkMessage& m) {
    w.u8(m.op);
    w.str(m.owner);
    w.str(m.classname);
    w.str(m.field);
    w.str(m.value);
}

bool read_item_link(LinkReader& r, ItemLinkMessage& out) {
    out = ItemLinkMessage();
    out.op = r.u8();
    out.owner = r.str();
    out.classname = r.str();
    out.field = r.str();
    out.value = r.str();
    return (out.op == item_op_set || out.op == item_op_reset) && r.at_end();
}

void send_item_msg(const ItemLinkMessage& m) {
    if (split_role() != split_world) return;
    LinkWriter w;
    write_item_link(w, m);
    split_bridge_send("item", w);
}

int set_item_impl(Owner owner, const char* classname, const char* field_name, const char* value, bool from_link) {
    const FieldSpec* field = field_named(field_name);
    if (binding == Binding::unsupported || !classname || !*classname || std::strlen(classname) >= 128 || !field || !value) return -1;
    int number = 0;
    if (field->text ? std::strlen(value) >= field->limit : !parse_number(value, number)) return -1;
    if (!field->text && number < 0) return -1; // prices and weights are not negative
    const std::string cls = classname;
    const std::string text = field->text ? value : "";
    bool known = false;
    for (auto& c : changes()) {
        if (c.field != field || !same_item(c.classname, cls)) continue;
        c.owner = owner; // the latest change wins
        c.text = text;
        c.number = number;
        c.from_link = from_link;
        known = true;
    }
    if (!known) changes().push_back({owner, cls, field, text, number, from_link});
    const int written = write_value(cls, field, text, number) ? 1 : 0;
    if (!from_link && split_role() == split_world) {
        ItemLinkMessage m;
        m.op = item_op_set;
        m.owner = split_owner_name(owner);
        m.classname = cls;
        m.field = field->name;
        m.value = field->text ? text : std::to_string(number);
        send_item_msg(m);
    }
    return written;
}

bool reset_item_impl(Owner owner, const char* classname, bool from_link) {
    if (!classname) return false;
    bool any = false;
    auto& v = changes();
    for (auto it = v.begin(); it != v.end();) {
        if (it->owner != owner || !same_item(it->classname, classname)) { ++it; continue; }
        if (const Original* o = original_of(it->classname, it->field)) write_value(o->classname, o->field, o->text, o->number);
        it = v.erase(it);
        any = true;
    }
    if (any && !from_link && split_role() == split_world) {
        ItemLinkMessage m;
        m.op = item_op_reset;
        m.owner = split_owner_name(owner);
        m.classname = classname;
        send_item_msg(m);
    }
    return any;
}

void send_all_item_changes() {
    if (split_role() != split_world) return;
    for (const auto& c : changes()) {
        ItemLinkMessage m;
        m.op = item_op_set;
        m.owner = split_owner_name(c.owner);
        m.classname = c.classname;
        m.field = c.field->name;
        m.value = c.field->text ? c.text : std::to_string(c.number);
        send_item_msg(m);
    }
}

void on_item_msg(LinkReader& r) {
    if (split_role() != split_screen) return;
    ItemLinkMessage m;
    if (!read_item_link(r, m)) return;
    const Owner owner = split_resolve_owner(m.owner);
    if (m.op == item_op_set) set_item_impl(owner, m.classname.c_str(), m.field.c_str(), m.value.c_str(), true);
    else if (m.op == item_op_reset) reset_item_impl(owner, m.classname.c_str(), true);
}

void on_item_drop() {
    if (split_role() != split_screen) return;
    auto& v = changes();
    for (auto it = v.begin(); it != v.end();) {
        if (!it->from_link) { ++it; continue; }
        if (const Original* o = original_of(it->classname, it->field)) write_value(o->classname, o->field, o->text, o->number);
        it = v.erase(it);
    }
}

void ensure_items_split() {
    if (items_split_wired) return;
    items_split_wired = true;
    split_bridge_on("item", on_item_msg);
    split_bridge_snapshot(send_all_item_changes);
    split_bridge_on_link(send_all_item_changes, nullptr);
    split_bridge_on_drop(on_item_drop);
}
}

std::string encode_item_link(const ItemLinkMessage& m) {
    LinkWriter w;
    write_item_link(w, m);
    return w.data();
}

bool decode_item_link(const void* data, std::size_t size, ItemLinkMessage& out) {
    LinkReader r(data, size);
    return read_item_link(r, out);
}

bool init_items(HMODULE vampire, const char* profile) {
    ensure_items_split();
    tree = nullptr;
    client_tree = nullptr;
    client_tree_set = false;
    seen_nodes = seen_server_nodes = -1; // remembered changes are applied at the next item_tick
    if (!vampire || !profile || std::strcmp(profile, supported_profile)) { binding = Binding::unsupported; return false; }
    tree = reinterpret_cast<const unsigned char*>(vampire) + rva_item_tree;
    binding = Binding::bound;
    return true;
}

void items_engine_restart() {
    tree = nullptr;
    client_tree = nullptr;
    client_tree_set = false;
    seen_nodes = seen_server_nodes = -1;
    binding = Binding::unknown;
}

void set_item_tree(const void* t) {
    tree = static_cast<const unsigned char*>(t);
    binding = t ? Binding::bound : Binding::unsupported;
}

void set_client_item_tree(const void* t) {
    client_tree = static_cast<const unsigned char*>(t);
    client_tree_set = true;
}

bool item_info(const char* classname, ItemInfo& out) {
    if (!tree || !classname || !*classname) return false;
    const unsigned char* r = find_record(tree, classname);
    // The split's window has no world: what it knows, item_set changes included, is in client.dll's records.
    if (!r && split_role() == split_screen) r = find_record(find_client_tree(), classname);
    if (!r) return false;
    char text[0x2000];
    copy_field(r, item_classname, 128, text, 128);
    out.classname = text;
    copy_field(r, item_printname, 128, text, 128);
    out.name = text;
    copy_field(r, item_description, 0x2000, text, sizeof(text));
    out.description = text;
    copy_field(r, item_type, 128, text, 128);
    out.type = text;
    copy_field(r, item_model, 128, text, 128);
    out.model = text;
    out.price = read_int(r, item_worth);
    out.sell_price = read_int(r, item_sell);
    out.weight = read_int(r, item_weight);
    out.flags = read_int(r, item_flags);
    return true;
}

std::vector<std::string> item_classes() {
    std::vector<std::string> out;
    if (!tree) return out;
    const int n = node_count(tree);
    char text[128];
    for (int i = 0; i < n; ++i) {
        const unsigned char* r = record_at(tree, i);
        if (r && copy_field(r, item_classname, 128, text, sizeof(text)) && text[0]) out.push_back(text);
    }
    return out;
}

int set_item(Owner owner, const char* classname, const char* field_name, const char* value) {
    ensure_items_split();
    return set_item_impl(owner, classname, field_name, value, false);
}

bool reset_item(Owner owner, const char* classname) {
    ensure_items_split();
    return reset_item_impl(owner, classname, false);
}

void reset_items_of(Owner owner) {
    std::vector<std::string> mine;
    for (const auto& c : changes()) if (c.owner == owner) mine.push_back(c.classname);
    for (const auto& cls : mine) reset_item(owner, cls.c_str());
}

void item_tick(MessageBus* bus) {
    if (!tree) return;
    // New items are parsed when they are first needed (a level, a merchant): whenever either tree
    // has handed out more nodes, the changes are applied again and new items are announced.
    const int server_nodes = node_count(tree);
    const int now = server_nodes + node_count(find_client_tree());
    if (now == seen_nodes) return;
    seen_nodes = now;
    std::vector<std::string> fresh;
    if (server_nodes != seen_server_nodes) {
        seen_server_nodes = server_nodes;
        const bool first = known_classes().empty();
        for (const auto& cls : item_classes()) {
            bool known = false;
            for (const auto& k : known_classes()) if (same_item(k, cls)) { known = true; break; }
            if (known) continue;
            known_classes().push_back(cls);
            if (!first) fresh.push_back(cls); // the first look only learns what is there
        }
    }
    for (const auto& c : changes()) write_value(c.classname, c.field, c.text, c.number);
    if (!bus) return;
    for (const auto& cls : fresh) {
        try { bus->publish(BLSE_MSG_ITEM_LOADED, cls.data(), cls.size()); } catch (...) {}
    }
}

std::size_t item_change_count() { return changes().size(); }

// ---------------------------------------------------------------- items not loaded yet (b0.5.35)
namespace {
// KeyValues text: "key" "value" pairs and "key" { ... } blocks, // comments, [$CONDITION] tags.
// Values of the outermost block are kept as "key", those of a block inside it as "block/key" (the
// first block of each name only, as the game reads its first "Magazine").
struct KvValue { std::string path, value; };
bool kv_parse(const std::string& text, std::vector<KvValue>& out) {
    std::vector<std::string> tokens;
    std::vector<bool> quoted;
    for (std::size_t i = 0; i < text.size();) {
        const char c = text[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            while (i < text.size() && text[i] != '\n') ++i;
            continue;
        }
        if (c == '{' || c == '}') { tokens.push_back(std::string(1, c)); quoted.push_back(false); ++i; continue; }
        if (c == '"') {
            const std::size_t end = text.find('"', i + 1);
            if (end == std::string::npos) return false;
            tokens.push_back(text.substr(i + 1, end - i - 1));
            quoted.push_back(true);
            i = end + 1;
            continue;
        }
        std::size_t end = i;
        while (end < text.size() && !std::strchr(" \t\r\n{}\"", text[end])) ++end;
        const std::string word = text.substr(i, end - i);
        i = end;
        if (word.size() > 2 && word.front() == '[' && word.back() == ']') continue; // a platform condition
        tokens.push_back(word);
        quoted.push_back(false);
    }
    std::vector<std::string> blocks; // open block names
    std::vector<std::string> seen_inner;
    bool skip = false;
    int skip_depth = 0;
    for (std::size_t t = 0; t < tokens.size(); ++t) {
        const bool brace = !quoted[t] && (tokens[t] == "{" || tokens[t] == "}");
        if (brace && tokens[t] == "}") {
            if (blocks.empty()) return false;
            if (skip && static_cast<int>(blocks.size()) == skip_depth) skip = false;
            blocks.pop_back();
            continue;
        }
        if (brace) return false; // a block without a name
        if (t + 1 >= tokens.size()) break;
        const std::string& key = tokens[t];
        const bool opens = !quoted[t + 1] && tokens[t + 1] == "{";
        if (opens) {
            blocks.push_back(key);
            ++t;
            if (blocks.size() == 2 && !skip) {
                bool again = false;
                for (const auto& s : seen_inner) if (!_stricmp(s.c_str(), key.c_str())) again = true;
                if (again) { skip = true; skip_depth = 2; }
                else seen_inner.push_back(key);
            }
            continue;
        }
        if (!quoted[t + 1] && tokens[t + 1] == "}") return false;
        const std::string& value = tokens[t + 1];
        ++t;
        if (skip || blocks.empty() || blocks.size() > 2) continue;
        out.push_back({blocks.size() == 1 ? key : blocks[1] + "/" + key, value});
    }
    return blocks.empty();
}
const std::string* kv_find(const std::vector<KvValue>& values, const char* path) {
    for (const auto& v : values) if (!_stricmp(v.path.c_str(), path)) return &v.value;
    return nullptr;
}
std::string kv_text(const std::vector<KvValue>& values, const char* path, const char* fallback = "") {
    const std::string* v = kv_find(values, path);
    return v ? *v : fallback;
}
int kv_int(const std::vector<KvValue>& values, const char* path, int fallback) {
    const std::string* v = kv_find(values, path);
    return v ? std::atoi(v->c_str()) : fallback; // as KeyValues::GetInt
}
bool safe_class(const char* classname) {
    if (!classname || !*classname || std::strlen(classname) > 100) return false;
    for (const char* p = classname; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) return false;
    return true;
}
}

bool item_info_from_text(const char* classname, const std::string& text, ItemInfo& out) {
    std::vector<KvValue> values;
    if (!kv_parse(text, values)) return false;
    out.classname = classname ? classname : "";
    out.name = kv_text(values, "printname");
    out.description = kv_text(values, "description");
    out.type = kv_text(values, "item_type");
    out.model = kv_text(values, "infomodel");
    out.price = kv_int(values, "item_worth", 0);
    out.sell_price = kv_int(values, "player_sell", out.price);
    out.weight = kv_int(values, "weight", 0);
    out.flags = kv_int(values, "item_flags", 0);
    return true;
}

bool item_file_info(const char* classname, ItemInfo& out) {
    if (!safe_class(classname)) return false;
    char path[160];
    sprintf_s(path, "vdata/items/%s.txt", classname); // as FileWeaponInfo_t::Parse names it
    std::string text;
    return read_game_file(path, text, 256 * 1024) && item_info_from_text(classname, text, out);
}

std::vector<std::string> item_files() {
    std::vector<std::string> names, out;
    if (!find_game_files("vdata/items/*.txt", names)) return out;
    for (auto& n : names) {
        if (n.size() <= 4 || _stricmp(n.c_str() + n.size() - 4, ".txt") != 0) continue;
        const std::string cls = n.substr(0, n.size() - 4);
        // Only names a class can have (copies such as "item_a_body_armor - hunter.txt").
        if (safe_class(cls.c_str())) out.push_back(cls);
    }
    return out;
}
}
