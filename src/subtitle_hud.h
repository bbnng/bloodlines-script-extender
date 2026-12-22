#ifndef BLSE_SUBTITLE_HUD_H
#define BLSE_SUBTITLE_HUD_H
// The game's top-left ambient NPC subtitles (CHudChat / CHudChatLine in client.dll), for HUD
// replacements that hide the vanilla top-left lines (BLSE_HUD_PART_SUBTITLES) and draw their own
// (e.g. lower-center modern subtitles) from subtitle_state.
#include "blse_api.h"
#include <cstddef>
namespace blse {

void init_subtitle_hud(void (*log)(const char*));
void subtitle_hud_engine_restart();
// From game_hud: suppresses CHudChatLine::Paint while `hide` (installs the inline hook on first use).
void set_subtitles_hidden(bool hide);
// Main thread, window (or single) process. Reads up to 6 currently visible ambient subtitle lines.
bool read_subtitle_state(BLSE_SubtitleState& out);

}
#endif
