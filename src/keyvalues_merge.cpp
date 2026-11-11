#include "keyvalues_merge.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
namespace blse {
namespace {
enum class Tok { end, open, close, string, error };
struct Lexer {
    const std::string& s;
    std::size_t i = 0;
    int line = 1;
    explicit Lexer(const std::string& text) : s(text) {
        if (s.size() >= 3 && s.compare(0, 3, "\xEF\xBB\xBF") == 0) i = 3;
    }
    Tok next(std::string& out) {
        for (;;) {
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == '\0')) { if (s[i] == '\n') ++line; ++i; }
            if (i + 1 < s.size() && s[i] == '/' && s[i + 1] == '/') {
                while (i < s.size() && s[i] != '\n') ++i;
                continue;
            }
            break;
        }
        if (i >= s.size()) return Tok::end;
        const char c = s[i];
        if (c == '{') { ++i; return Tok::open; }
        if (c == '}') { ++i; return Tok::close; }
        if (c == '"') {
            const std::size_t start = ++i;
            while (i < s.size() && s[i] != '"') { // \" does not end a quoted token (the game's files use it); kept as written
                if (s[i] == '\n') ++line;
                if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == '"') ++i;
                ++i;
            }
            if (i >= s.size()) return Tok::error;
            out.assign(s, start, i - start);
            ++i;
            return Tok::string;
        }
        const std::size_t start = i;
        while (i < s.size() && s[i] != ' ' && s[i] != '\t' && s[i] != '\r' && s[i] != '\n' && s[i] != '{' && s[i] != '}' && s[i] != '"' &&
               !(s[i] == '/' && i + 1 < s.size() && s[i + 1] == '/'))
            ++i;
        out.assign(s, start, i - start);
        return Tok::string;
    }
};

bool parse_list(Lexer& lx, std::vector<KvNode>& out, bool nested, std::string* error, int depth) {
    if (depth > 64) { if (error) *error = "nested too deeply"; return false; }
    std::string key, value;
    for (;;) {
        const int line = lx.line;
        const Tok t = lx.next(key);
        if (t == Tok::end) {
            if (nested) { if (error) *error = "missing '}' at the end"; return false; }
            return true;
        }
        if (t == Tok::close) {
            if (!nested) { if (error) { char b[64]; std::snprintf(b, sizeof(b), "unexpected '}' on line %d", lx.line); *error = b; } return false; }
            return true;
        }
        if (t != Tok::string) { if (error) { char b[64]; std::snprintf(b, sizeof(b), "a key was expected on line %d", line); *error = b; } return false; }
        KvNode n;
        n.key = key;
        const Tok v = lx.next(value);
        if (v == Tok::open) {
            n.block = true;
            if (!parse_list(lx, n.children, true, error, depth + 1)) return false;
        } else if (v == Tok::string) {
            n.value = value;
        } else {
            if (error) { char b[80]; std::snprintf(b, sizeof(b), "a value or '{' was expected after '%.32s' on line %d", key.c_str(), lx.line); *error = b; }
            return false;
        }
        out.push_back(std::move(n));
    }
}

void format_list(const std::vector<KvNode>& nodes, int depth, std::string& out) {
    const std::string indent(static_cast<std::size_t>(depth), '\t');
    for (const auto& n : nodes) {
        out += indent;
        out += '"'; out += n.key; out += '"';
        if (n.block) {
            out += "\r\n"; out += indent; out += "{\r\n";
            format_list(n.children, depth + 1, out);
            out += indent; out += "}\r\n";
        } else {
            out += "\t\""; out += n.value; out += "\"\r\n";
        }
    }
}

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
bool same(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) if (lower(a[i]) != lower(b[i])) return false;
    return true;
}
bool is_match_key(const std::string& k) { return same(k, "@match"); }

// "Path=Value" against a block: Path is "Key" or "Sub/Key" (any block named Sub on the way).
bool has_path(const std::vector<KvNode>& nodes, const std::string& path, const std::string& value) {
    const std::size_t slash = path.find('/');
    if (slash == std::string::npos) {
        for (const auto& n : nodes)
            if (!n.block && same(n.key, path) && same(n.value, value)) return true;
        return false;
    }
    const std::string head = path.substr(0, slash), rest = path.substr(slash + 1);
    for (const auto& n : nodes)
        if (n.block && same(n.key, head) && has_path(n.children, rest, value)) return true;
    return false;
}
// The @match conditions of a merge block, as (path, value). False if one is ill-formed.
bool conditions(const KvNode& m, std::vector<std::pair<std::string, std::string>>& out) {
    for (const auto& c : m.children) {
        if (c.block || !is_match_key(c.key)) continue;
        const std::size_t eq = c.value.find('=');
        if (eq == std::string::npos || eq == 0) return false;
        out.emplace_back(c.value.substr(0, eq), c.value.substr(eq + 1));
    }
    return true;
}
bool matches(const KvNode& target, const std::vector<std::pair<std::string, std::string>>& conds) {
    for (const auto& c : conds)
        if (!has_path(target.children, c.first, c.second)) return false;
    return true;
}
// What "add" puts in: the merge block copied as written, as the game's own files write a block
// (b0.5.48 fix: it was merged into nothing, so a repeated key such as a quest's second
// CompletionState overwrote the first). @match entries and "-" entries (nothing to remove) are
// dropped; a "+" before a key is accepted and dropped.
KvNode fresh(const KvNode& m, const std::string& key, std::vector<std::string>* notes) {
    KvNode n;
    n.key = key;
    n.block = m.block;
    n.value = m.value;
    if (!m.block) return n;
    for (const auto& c : m.children) {
        if (is_match_key(c.key)) continue;
        if (!c.key.empty() && c.key[0] == '-') { if (notes) notes->push_back("'" + c.key + "' inside an added block (nothing to remove)"); continue; }
        const std::string k = (!c.key.empty() && c.key[0] == '+') ? c.key.substr(1) : c.key;
        if (k.empty()) { if (notes) notes->push_back("'+' without a name"); continue; }
        n.children.push_back(fresh(c, k, notes));
    }
    return n;
}
}

bool parse_keyvalues(const std::string& text, std::vector<KvNode>& out, std::string* error) {
    out.clear();
    Lexer lx(text);
    if (!parse_list(lx, out, false, error, 0)) { out.clear(); return false; }
    return true;
}

std::string format_keyvalues(const std::vector<KvNode>& nodes) {
    std::string out;
    format_list(nodes, 0, out);
    return out;
}

void merge_keyvalues(std::vector<KvNode>& base, const std::vector<KvNode>& merge, std::vector<std::string>* notes) {
    for (const auto& m : merge) {
        if (is_match_key(m.key)) continue; // read by the parent
        if (!m.key.empty() && m.key[0] == '+') {
            if (m.key.size() == 1) { if (notes) notes->push_back("'+' without a name"); continue; }
            base.push_back(fresh(m, m.key.substr(1), notes));
            continue;
        }
        if (!m.key.empty() && m.key[0] == '-') {
            const std::string name = m.key.substr(1);
            if (name.empty()) { if (notes) notes->push_back("'-' without a name"); continue; }
            std::vector<std::pair<std::string, std::string>> conds;
            if (m.block && !conditions(m, conds)) { if (notes) notes->push_back("ill-formed @match under -" + name); continue; }
            for (std::size_t i = base.size(); i-- > 0;) {
                const KvNode& b = base[i];
                if (!same(b.key, name)) continue;
                const bool hit = m.block ? (b.block && matches(b, conds)) : (m.value.empty() || (!b.block && b.value == m.value));
                if (hit) base.erase(base.begin() + static_cast<std::ptrdiff_t>(i));
            }
            continue;
        }
        if (!m.block) {
            bool set = false;
            for (auto& b : base)
                if (!b.block && same(b.key, m.key)) { b.value = m.value; set = true; break; }
            if (!set) base.push_back(m);
            continue;
        }
        std::vector<std::pair<std::string, std::string>> conds;
        if (!conditions(m, conds)) { if (notes) notes->push_back("ill-formed @match under " + m.key); continue; }
        KvNode* target = nullptr;
        for (auto& b : base)
            if (b.block && same(b.key, m.key) && matches(b, conds)) { target = &b; break; }
        if (target) merge_keyvalues(target->children, m.children, notes);
        else base.push_back(fresh(m, m.key, notes));
    }
}

namespace {
std::string lowered_kv(const std::string& s) {
    std::string r(s);
    for (char& c : r) c = lower(c);
    return r;
}
void touched(const std::vector<KvNode>& nodes, const std::string& prefix, std::vector<std::string>& out) {
    for (const auto& m : nodes) {
        if (is_match_key(m.key) || m.key.empty() || m.key[0] == '+') continue; // matches select; additions never conflict
        const bool remove = m.key[0] == '-';
        std::string name = lowered_kv(remove ? m.key.substr(1) : m.key);
        if (m.block) {
            std::string sel;
            for (const auto& c : m.children)
                if (is_match_key(c.key) && !c.block) sel += (sel.empty() ? "" : ",") + lowered_kv(c.value);
            if (!sel.empty()) name += "[" + sel + "]";
            if (remove) out.push_back(prefix + name);
            else touched(m.children, prefix + name + "/", out);
        } else {
            out.push_back(prefix + name);
        }
    }
}
}

std::vector<std::string> keyvalues_touched(const std::vector<KvNode>& merge) {
    std::vector<std::string> out;
    touched(merge, std::string(), out);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

bool merge_keyvalues_text(std::string& text, const std::string& merge, std::string* error, std::vector<std::string>* notes) {
    std::vector<KvNode> base, add;
    std::string e;
    if (!parse_keyvalues(text, base, &e)) { if (error) *error = "the file: " + e; return false; }
    if (!parse_keyvalues(merge, add, &e)) { if (error) *error = "the merge: " + e; return false; }
    merge_keyvalues(base, add, notes);
    text = format_keyvalues(base);
    return true;
}
}
