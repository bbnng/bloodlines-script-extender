#include "disciplines.h"
#include <cmath>
#include <cstring>
namespace blse {
namespace {
DisciplineRules* active_rules = nullptr;
DisciplineFilters* active_filters = nullptr;

bool valid_key(const char* key) {
    if (!key || !*key) return false;
    std::size_t n = 0;
    while (key[n]) if (++n > 63) return false;
    return true;
}

bool matches(const std::string& key, const char* a, const char* b) {
    return key == "*" || (a && !_stricmp(key.c_str(), a)) || (b && *b && !_stricmp(key.c_str(), b));
}
}

bool DisciplineRules::set(Owner owner, const char* discipline, const char* who, bool allow, float cost) {
    if (!valid_key(discipline) || !valid_key(who) || !(cost >= 0.0f) || !std::isfinite(cost)) return false;
    const bool neutral = allow && cost == 1.0f;
    for (auto it = rules_.begin(); it != rules_.end(); ++it) {
        if (it->owner != owner || _stricmp(it->discipline.c_str(), discipline) || _stricmp(it->who.c_str(), who)) continue;
        if (neutral) rules_.erase(it);
        else { it->allow = allow; it->cost = cost; }
        return true;
    }
    if (!neutral) rules_.push_back({owner, discipline, who, allow, cost});
    return true;
}

void DisciplineRules::clear(Owner owner) {
    for (auto it = rules_.begin(); it != rules_.end();) it = it->owner == owner ? rules_.erase(it) : it + 1;
}

void DisciplineRules::apply(const char* discipline, const char* owner_class, const char* owner_name, bool& allow, float& cost) const {
    for (const auto& r : rules_) {
        if (!matches(r.discipline, discipline, nullptr) || !matches(r.who, owner_class, owner_name)) continue;
        if (!r.allow) allow = false;
        cost *= r.cost;
    }
}

bool DisciplineFilters::add(Owner owner, BLSE_DisciplineFilterFn fn, void* user) {
    if (!owner || !fn) return false;
    filters_.push_back({owner, fn, user});
    return true;
}

void DisciplineFilters::remove_owner(Owner owner) {
    for (auto it = filters_.begin(); it != filters_.end();) it = it->owner == owner ? filters_.erase(it) : it + 1;
}

void DisciplineFilters::run(BLSE_Discipline& d) const {
    const std::vector<Filter> snapshot = filters_; // a filter may add filters
    for (const auto& f : snapshot) {
        OwnerScope scope(f.owner);
        f.fn(&d, f.user);
        if (!(d.cost_factor >= 0.0f) || !std::isfinite(d.cost_factor)) d.cost_factor = 0.0f;
    }
}

void set_discipline_control(DisciplineRules* rules, DisciplineFilters* filters) {
    active_rules = rules;
    active_filters = filters;
}

bool discipline_control_active() {
    return (active_rules && active_rules->size()) || (active_filters && active_filters->size());
}

bool decide_activation(const DisciplineRequest& q, float& cost) {
    bool allow = true;
    cost = 1.0f;
    if (active_rules) active_rules->apply(q.discipline.c_str(), q.owner_class.c_str(), q.owner_name.c_str(), allow, cost);
    if (active_filters && active_filters->size()) {
        BLSE_Discipline d = {sizeof(BLSE_Discipline), q.owner_class.c_str(), q.owner_name.c_str(), q.owner_index,
                             q.discipline.c_str(), q.level, allow ? 1 : 0, cost};
        active_filters->run(d);
        allow = d.allow != 0;
        cost = d.cost_factor;
    }
    return allow;
}

int scale_cost(int amount, float cost) {
    // Individually finite rule factors can overflow when multiplied, then a zero factor
    // produces NaN. Never convert that (or 0 * infinity) to an integer stat delta.
    if (!amount || !(cost >= 0.0f)) return 0;
    const double scaled = static_cast<double>(amount) * cost;
    const double rounded = scaled < 0 ? -std::floor(-scaled + 0.5) : std::floor(scaled + 0.5);
    if (rounded > 1e6) return 1000000;
    if (rounded < -1e6) return -1000000;
    return static_cast<int>(rounded);
}
}
