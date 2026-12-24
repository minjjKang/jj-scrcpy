#include "common.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "sys/win/ui_settings.h"

int
main(int argc, char *argv[]) {
    (void) argc;
    (void) argv;

    struct sc_ui_settings s = {
        .window_w = 640,
        .window_h = 900,
        .has_window_size = true,
        .panel_expanded = true,
    };
    char *data = sc_ui_settings_serialize(&s);
    assert(data != NULL);

    struct sc_ui_settings parsed;
    assert(sc_ui_settings_parse(data, &parsed));
    free(data);
    assert(parsed.has_window_size);
    assert(parsed.window_w == 640);
    assert(parsed.window_h == 900);
    assert(parsed.panel_expanded);

    // Defaults on empty input
    assert(sc_ui_settings_parse("", &parsed));
    assert(!parsed.has_window_size);
    assert(!parsed.panel_expanded);

    // Reject invalid/tiny/negative dimensions while keeping valid panel state
    assert(sc_ui_settings_parse(
        "# comment\r\nwindow_w=50\r\nwindow_h=-10\r\npanel_expanded=1\r\nunknown=foo\r\n",
        &parsed));
    assert(!parsed.has_window_size);
    assert(parsed.panel_expanded);

    // Reject huge dimensions
    assert(sc_ui_settings_parse("window_w=99999\nwindow_h=800\npanel_expanded=0\n",
                                &parsed));
    assert(!parsed.has_window_size);
    assert(!parsed.panel_expanded);

    return 0;
}
