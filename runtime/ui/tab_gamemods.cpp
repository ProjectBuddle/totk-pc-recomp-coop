// Game modifications tab (the co-op and QoL lines) and the VR tab. The rows live in each line's own files (line_hooks.h).
#include "imgui.h"
#include "ui/menu_tabs.h"
#include "ui/option_rows.h"

extern "C" {
#include "line_hooks.h"
#include "ui_text.h"
}

// The settings coop_menu_rows shows (ui/coop_menu.cpp), for "Reset section".
static const char *const kGamemodsKeys[] = {
    "COOP_CHARACTER", "COOP_CUTSCENE_SYNC", "COOP_CUTSCENE_SKIP", "COOP_CUTSCENE_PIP", "COOP_DIALOGUE_SYNC",
    "COOP_MENU_TIMEOUT", "COOP_BATTERY_MODE", "COOP_ULTRAHAND_FX", "COOP_ULTRAHAND_BEAM",
};

int tab_gamemods_keys(const char *const **out) {
    *out = kGamemodsKeys;
    return (int)(sizeof kGamemodsKeys / sizeof *kGamemodsKeys);
}

void tab_gamemods_rows(float scale) {
    (void)scale;
    opt_group(UI_MENU_TAB_GAMEMODS);
    coop_menu_rows();   // co-op line (ui/coop_menu.cpp): who the others see this player as
    qol_menu_rows();    // QoL line (qol_menu.c): a build without qol.c (TASK-150: the public add-on) has no QoL rows
}

void tab_vr_rows(float scale) {
    (void)scale;
    opt_group(UI_MENU_TAB_VR);
    vr_menu_rows();   // VR line (vr_menu.c)
}

// C entry points to the option rows (ui/option_rows.h) for the lines' rows written in C (line_hooks.h: vr_menu.c,
// qol_menu.c); true when the row changed its setting this frame.
extern "C" int menu_opt_toggle(const char *key, UiTextId label, UiTextId desc) { return opt_toggle(key, label, desc); }
extern "C" int menu_opt_slider(const char *key, UiTextId label, float lo, float hi, UiTextId desc, float step,
                               const char *fmt) {
    return opt_slider(key, label, lo, hi, desc, step, fmt);
}
