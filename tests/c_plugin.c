#include "blse_api.h"
#include <stddef.h>
BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->struct_size < offsetof(BLSE_HostAPI, log) + sizeof(host->log) ||
        host->api_version != BLSE_API_VERSION || !host->log) return 0;
    /* The UI framework functions (0.8) at the end of the table compile as C too. */
    if (host->struct_size >= offsetof(BLSE_HostAPI, hud_cursor_pos) + sizeof(host->hud_cursor_pos) && host->hud_measure_text) {
        float w = 0, h = 0;
        host->hud_measure_text(host->context, "C", 20, NULL, 0, BLSE_FONT_ITALIC, 0.0f, 1.0f, &w, &h);
    }
    host->log("C plugin initialized"); return 1;
}
