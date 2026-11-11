#include "entity_lump.h"
#include <cstdio>
#include <cstring>
namespace blse {
namespace {
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
bool same(const std::string& a, const char* b) {
    std::size_t i = 0;
    for (; i < a.size() && b[i]; ++i) if (lower(a[i]) != lower(b[i])) return false;
    return i == a.size() && !b[i];
}

enum class Tok { end, open, close, string, label, error };
struct Lexer {
    const std::string& s;
    std::size_t i = 0;
    int line = 1;
    bool comments; // patch files: ';' and '#' comments too
    Lexer(const std::string& text, bool patch_comments) : s(text), comments(patch_comments) {
        if (s.size() >= 3 && s.compare(0, 3, "\xEF\xBB\xBF") == 0) i = 3;
    }
    bool line_start() const {
        std::size_t j = i;
        while (j > 0 && (s[j - 1] == ' ' || s[j - 1] == '\t')) --j;
        return j == 0 || s[j - 1] == '\n' || s[j - 1] == '\r';
    }
    Tok next(std::string& out) {
        for (;;) {
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == '\0')) { if (s[i] == '\n') ++line; ++i; }
            if (i >= s.size()) return Tok::end;
            const bool slashes = i + 1 < s.size() && s[i] == '/' && s[i + 1] == '/';
            if (slashes || (comments && (s[i] == ';' || s[i] == '#') && line_start())) {
                while (i < s.size() && s[i] != '\n') ++i;
                continue;
            }
            break;
        }
        const char c = s[i];
        if (c == '{') { ++i; return Tok::open; }
        if (c == '}') { ++i; return Tok::close; }
        if (c == '"') {
            const std::size_t start = ++i;
            while (i < s.size() && s[i] != '"') { // \" does not end a value (hw_warrens_1: masterRefill(\"box1 2\")); kept as written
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
        while (i < s.size() && s[i] != ' ' && s[i] != '\t' && s[i] != '\r' && s[i] != '\n' && s[i] != '{' && s[i] != '}' && s[i] != '"') ++i;
        out.assign(s, start, i - start);
        if (comments && !out.empty() && out.back() == ':') { out.pop_back(); return Tok::label; }
        return Tok::string;
    }
};
void fail(std::string* error, const char* what, int line) {
    if (!error) return;
    char b[96];
    std::snprintf(b, sizeof(b), "%s on line %d", what, line);
    *error = b;
}
// The pairs of one { } block (after its '{').
bool parse_pairs(Lexer& lx, EntityKeys& out, std::string* error) {
    std::string k, v;
    for (;;) {
        const Tok t = lx.next(k);
        if (t == Tok::close) return true;
        if (t != Tok::string) { fail(error, "a key or '}' was expected", lx.line); return false; }
        if (lx.next(v) != Tok::string) { fail(error, "a value was expected", lx.line); return false; }
        out.emplace_back(k, v);
    }
}
bool value_matches(const std::string& pattern, const std::string& value) { return wildcard_match(pattern.c_str(), value.c_str()); }
bool entity_matches(const EntityKeys& e, const EntityKeys& match) {
    for (const auto& m : match) {
        bool found = false;
        for (const auto& p : e)
            if (same(p.first, m.first.c_str()) && value_matches(m.second, p.second)) { found = true; break; }
        if (!found) return false;
    }
    return true;
}
}

bool wildcard_match(const char* p, const char* t) {
    const char* star = nullptr;
    const char* resume = nullptr;
    while (*t) {
        if (*p == '*') { star = p++; resume = t; continue; }
        if (*p && (*p == '?' || lower(*p) == lower(*t))) { ++p; ++t; continue; }
        if (star) { p = star + 1; t = ++resume; continue; }
        return false;
    }
    while (*p == '*') ++p;
    return !*p;
}

bool parse_entity_text(const std::string& text, std::vector<EntityKeys>& out, std::string* error) {
    out.clear();
    Lexer lx(text, false);
    std::string tok;
    for (;;) {
        const Tok t = lx.next(tok);
        if (t == Tok::end) return true;
        if (t != Tok::open) { fail(error, "'{' was expected", lx.line); out.clear(); return false; }
        EntityKeys e;
        if (!parse_pairs(lx, e, error)) { out.clear(); return false; }
        out.push_back(std::move(e));
    }
}

std::string format_entity_text(const std::vector<EntityKeys>& entities) {
    std::string out;
    for (const auto& e : entities) {
        out += "{\n";
        for (const auto& p : e) { out += '"'; out += p.first; out += "\" \""; out += p.second; out += "\"\n"; }
        out += "}\n";
    }
    return out;
}

const std::string* entity_value(const EntityKeys& e, const char* key) {
    for (const auto& p : e)
        if (same(p.first, key)) return &p.second;
    return nullptr;
}

bool parse_entity_patches(const std::string& text, std::vector<EntityPatch>& out, std::string* error) {
    out.clear();
    Lexer lx(text, true);
    std::string tok;
    EntityPatch::Kind kind = EntityPatch::filter;
    bool have_label = false;
    for (;;) {
        const Tok t = lx.next(tok);
        if (t == Tok::end) return true;
        if (t == Tok::label) {
            if (same(tok, "filter") || same(tok, "remove")) kind = EntityPatch::filter;
            else if (same(tok, "add")) kind = EntityPatch::add;
            else if (same(tok, "modify")) kind = EntityPatch::modify;
            else { fail(error, "unknown section (filter:, add: or modify: expected)", lx.line); out.clear(); return false; }
            have_label = true;
            continue;
        }
        if (t != Tok::open || !have_label) { fail(error, "a section (filter:, add:, modify:) or '{' was expected", lx.line); out.clear(); return false; }
        EntityPatch p;
        p.kind = kind;
        if (kind != EntityPatch::modify) {
            if (!parse_pairs(lx, kind == EntityPatch::add ? p.keys : p.match, error)) { out.clear(); return false; }
        } else {
            for (;;) {
                const Tok s = lx.next(tok);
                if (s == Tok::close) break;
                if (s != Tok::label) { fail(error, "match:, replace:, delete: or insert: expected", lx.line); out.clear(); return false; }
                EntityKeys* target = same(tok, "match") ? &p.match : same(tok, "replace") ? &p.replace
                                   : same(tok, "delete") ? &p.remove_pairs : same(tok, "insert") ? &p.insert : nullptr;
                if (!target) { fail(error, "match:, replace:, delete: or insert: expected", lx.line); out.clear(); return false; }
                if (lx.next(tok) != Tok::open) { fail(error, "'{' was expected", lx.line); out.clear(); return false; }
                if (!parse_pairs(lx, *target, error)) { out.clear(); return false; }
            }
            if (p.match.empty()) { fail(error, "modify: without match:", lx.line); out.clear(); return false; }
        }
        if (kind == EntityPatch::filter && p.match.empty()) { fail(error, "an empty filter would remove every entity", lx.line); out.clear(); return false; }
        out.push_back(std::move(p));
    }
}

EntityPatchCount apply_entity_patches(std::vector<EntityKeys>& entities, const std::vector<EntityPatch>& patches) {
    EntityPatchCount n;
    for (const auto& p : patches) {
        if (p.kind == EntityPatch::add) {
            if (!p.keys.empty()) { entities.push_back(p.keys); ++n.added; }
            continue;
        }
        for (std::size_t i = entities.size(); i-- > 0;) {
            EntityKeys& e = entities[i];
            const std::string* cls = entity_value(e, "classname");
            if (cls && same(*cls, "worldspawn")) continue; // never the world
            if (!entity_matches(e, p.match)) continue;
            if (p.kind == EntityPatch::filter) {
                entities.erase(entities.begin() + static_cast<std::ptrdiff_t>(i));
                ++n.removed;
                continue;
            }
            for (const auto& r : p.replace)
                for (auto& kv : e)
                    if (same(kv.first, r.first.c_str())) kv.second = r.second;
            for (const auto& d : p.remove_pairs)
                for (std::size_t j = e.size(); j-- > 0;)
                    if (same(e[j].first, d.first.c_str()) && value_matches(d.second, e[j].second)) e.erase(e.begin() + static_cast<std::ptrdiff_t>(j));
            for (const auto& a : p.insert) e.push_back(a);
            ++n.modified;
        }
    }
    return n;
}
}
