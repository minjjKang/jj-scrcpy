#ifndef SC_UI_SETTINGS_H
#define SC_UI_SETTINGS_H

#include "common.h"

#include <stdbool.h>

struct sc_ui_settings {
    int window_w;
    int window_h;
    bool has_window_size;
    bool panel_expanded;
    bool terminal_collapsed;
    int panel_width_dip;
    int terminal_height_dip;
};

bool
sc_ui_settings_parse(const char *text, struct sc_ui_settings *out);

char *
sc_ui_settings_serialize(const struct sc_ui_settings *s);

#ifdef _WIN32
bool
sc_ui_settings_load(struct sc_ui_settings *out);

bool
sc_ui_settings_save(const struct sc_ui_settings *s);
#endif

#endif
