#ifndef BLSE_PLAYER_TRAIT_H
#define BLSE_PLAYER_TRAIT_H
// The player's traits as the game works them out: value, limits and experience cost, from the world
// (vampire.dll) and the character sheet (client.dll). The game's functions are called through its own call
// instructions, so a mod that changes them (the function or that call, as hook_call does) is asked too.
#include "blse_api.h"
#include <cstdint>
namespace blse {

void init_player_trait(void (*log)(const char*));
void player_trait_engine_restart(); // client.dll goes: nothing of the old one is used again
// trait: a stat's InternalName, any case. rank: the cost is for the step from this rank up; negative: from the
// rank the player has. False outside a level, for an unknown trait or with an unknown game DLL.
bool read_player_trait(const char* trait, int rank, BLSE_PlayerTrait& out);

// What a step costs in the end. ranked: the game's price for the step from the wanted rank; now, now_ranked: the
// sheet's price for the player's next step, and the same step priced as `ranked` was. The two differ when a mod
// changes only the sheet's price: later steps then change by the same factor. -1: cannot be bought.
int step_cost(int ranked, int now, int now_ranked);

// Where the call instruction at `site` goes, null if there is none.
const unsigned char* call_target(const unsigned char* site);
}
#endif
