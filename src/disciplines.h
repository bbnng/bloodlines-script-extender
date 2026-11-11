#ifndef BLSE_DISCIPLINES_H
#define BLSE_DISCIPLINES_H
// Discipline control: blocking a Discipline or changing its blood cost.
//
// The game activates a Discipline by raising its ActiveDisciplines stat from 0
// (CVStatList_t::AddBase(active_<name>, level), from the Discipline's weapon code), and the blood
// cost is a stat action run inside that same call (CVStatAction_t::Apply -> AddBase(bloodpool, -n)).
// The stat hooks (stats.cpp) ask decide_activation() before the game's call: a refused activation
// is skipped entirely (no effect, no cost); an allowed one runs with its nested blood cost scaled.
#include "blse_api.h"
#include "message_bus.h"
#include <string>
#include <vector>
namespace blse {
// `discipline` is a stats.txt name ("potence", "*" for any); `who` is "*", "player", or a classname
// or targetname. Keys are case-insensitive, 1..63 characters.
struct DisciplineRule { Owner owner; std::string discipline, who; bool allow; float cost; };

class DisciplineRules {
public:
    // Sets the rule for (discipline, who); allow = true with cost 1 removes it. False for invalid
    // keys or a negative / non-finite cost.
    bool set(Owner owner, const char* discipline, const char* who, bool allow, float cost);
    void clear(Owner owner);
    // Every matching rule must allow; costs multiply (1 if none).
    void apply(const char* discipline, const char* owner_class, const char* owner_name, bool& allow, float& cost) const;
    std::size_t size() const { return rules_.size(); }
private:
    std::vector<DisciplineRule> rules_;
};

class DisciplineFilters {
public:
    bool add(Owner owner, BLSE_DisciplineFilterFn filter, void* user);
    void remove_owner(Owner owner);
    // Calls every filter in order; each may clear d.allow or change d.cost_factor (negative or
    // non-finite values become 0).
    void run(BLSE_Discipline& d) const;
    std::size_t size() const { return filters_.size(); }
private:
    struct Filter { Owner owner; BLSE_DisciplineFilterFn fn; void* user; };
    std::vector<Filter> filters_;
};

// Rules and filters consulted by the stat hooks (set once by the runtime; null = no control).
void set_discipline_control(DisciplineRules* rules, DisciplineFilters* filters);
bool discipline_control_active(); // any rule or filter exists

struct DisciplineRequest {
    std::string owner_class, owner_name, discipline;
    int owner_index = -1, level = 0;
};
// Decides an activation: false to block it; `cost` receives the blood cost factor.
bool decide_activation(const DisciplineRequest& request, float& cost);
// A blood cost of `amount` (negative: blood taken) scaled by `cost`, rounded half away from zero
// in blood points.
int scale_cost(int amount, float cost);
}
#endif
