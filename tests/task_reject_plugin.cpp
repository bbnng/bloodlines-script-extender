// Test fixture: queues a main-thread task while loading, then declines to load. BLSE
// unloads the DLL, so the task must be dropped, not run. it also adds
// a character creation clan rule and filter first; both must go with it (the filter would call
// into the unloaded DLL through a freed record). and a button sound rule.
#include "blse_api.h"
#include <cstring>
static const BLSE_HostAPI* host = nullptr;
static void BLSE_CALL task(void*) { host->publish(host->context, "task.ran", "rejected", std::strlen("rejected")); }
static void BLSE_CALL clan_filter(BLSE_ChargenClan* c, void*) { c->block = 1; }
extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* h) {
    if (!h || !BLSE_HOST_HAS(h, add_task)) return 0;
    host = h;
    h->add_task(h->context, task, nullptr);
    if (BLSE_HOST_HAS(h, add_chargen_clan_filter)) {
        h->set_chargen_clan_rule(h->context, "Brujah", nullptr);
        h->add_chargen_clan_filter(h->context, clan_filter, nullptr);
    }
    if (BLSE_HOST_HAS(h, set_button_sound)) h->set_button_sound(h->context, "game_menu", "*", "hover", "interface/mm_cursor_over.wav", 1.0f, 100);
    return 0;
}
