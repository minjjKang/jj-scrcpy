#include "multi_window.h"

#include <assert.h>
#include <string.h>

#ifdef NDEBUG
# error Assertions required
#endif

static void
test_pick_unclaimed_device(void) {
    struct sc_adb_entry entries[] = {
        {.serial = "offline1", .state = "offline"},
        {.serial = "usb1", .state = "device"},
        {.serial = "192.168.0.10:5555", .state = "device", .is_tcpip = true},
        {.serial = "usb2", .state = "device"},
    };
    struct sc_adb_device_list list = {entries, ARRAY_LEN(entries)};

    const char *pick = sc_mw_pick_unclaimed_device(&list, NULL, 0, false, false);
    assert(pick && strcmp(pick, "usb1") == 0);

    const char *used1[] = {"usb1"};
    pick = sc_mw_pick_unclaimed_device(&list, used1, 1, false, false);
    assert(pick && strcmp(pick, "192.168.0.10:5555") == 0);

    const char *used2[] = {"usb1", "192.168.0.10:5555"};
    pick = sc_mw_pick_unclaimed_device(&list, used2, 2, false, false);
    assert(pick && strcmp(pick, "usb2") == 0);

    const char *used3[] = {"usb1", "192.168.0.10:5555", "usb2"};
    pick = sc_mw_pick_unclaimed_device(&list, used3, 3, false, false);
    assert(!pick);

    pick = sc_mw_pick_unclaimed_device(&list, used1, 1, true, false);
    assert(pick && strcmp(pick, "usb2") == 0);

    pick = sc_mw_pick_unclaimed_device(&list, NULL, 0, false, true);
    assert(pick && strcmp(pick, "192.168.0.10:5555") == 0);

    pick = sc_mw_pick_unclaimed_device(NULL, NULL, 0, false, false);
    assert(!pick);
}

static void
test_close_action(void) {
    assert(sc_mw_close_action(0) == SC_MW_CLOSE_HIDE_TO_TRAY);
    assert(sc_mw_close_action(1) == SC_MW_CLOSE_HIDE_TO_TRAY);
    assert(sc_mw_close_action(2) == SC_MW_CLOSE_DESTROY_WINDOW);
    assert(sc_mw_close_action(5) == SC_MW_CLOSE_DESTROY_WINDOW);
}

static void
test_route_ipc_launch(void) {
    struct sc_mw_window_info wins[] = {
        {.id = 1, .serial = "usb1", .visible = true, .closing = false},
        {.id = 2, .serial = "", .visible = true, .closing = false},
        {.id = 3, .serial = "usb3", .visible = true, .closing = true},
    };

    // Matching open window focuses it
    struct sc_mw_route r = sc_mw_route_ipc_launch(wins, 3, "usb1");
    assert(r.action == SC_MW_ROUTE_FOCUS_WINDOW && r.target_window_id == 1);

    // Unassigned window is reused for a new serial
    r = sc_mw_route_ipc_launch(wins, 3, "usb2");
    assert(r.action == SC_MW_ROUTE_REUSE_WINDOW && r.target_window_id == 2);

    // Closing window is ignored for matching serial
    r = sc_mw_route_ipc_launch(wins, 3, "usb3");
    assert(r.action == SC_MW_ROUTE_REUSE_WINDOW && r.target_window_id == 2);

    // When all non-closing windows are assigned, open a new window
    r = sc_mw_route_ipc_launch(wins, 1, "usb2");
    assert(r.action == SC_MW_ROUTE_NEW_WINDOW);

    // Empty serial with visible window -> new window
    r = sc_mw_route_ipc_launch(wins, 1, NULL);
    assert(r.action == SC_MW_ROUTE_NEW_WINDOW);
    r = sc_mw_route_ipc_launch(wins, 1, "");
    assert(r.action == SC_MW_ROUTE_NEW_WINDOW);

    // Empty serial with only hidden windows -> show all
    struct sc_mw_window_info hidden[] = {
        {.id = 10, .serial = "usb1", .visible = false, .closing = false},
        {.id = 11, .serial = "usb2", .visible = false, .closing = false},
    };
    r = sc_mw_route_ipc_launch(hidden, 2, NULL);
    assert(r.action == SC_MW_ROUTE_SHOW_ALL);
}

static void
test_route_tray_device(void) {
    struct sc_mw_window_info single_hidden[] = {
        {.id = 1, .serial = "usb1", .visible = false, .closing = false},
    };
    struct sc_mw_route r = sc_mw_route_tray_device(single_hidden, 1, "usb1");
    assert(r.action == SC_MW_ROUTE_FOCUS_WINDOW && r.target_window_id == 1);

    // Single hidden window can be reused for a different device
    r = sc_mw_route_tray_device(single_hidden, 1, "usb2");
    assert(r.action == SC_MW_ROUTE_REUSE_WINDOW && r.target_window_id == 1);

    // Multiple hidden windows should open a new window rather than hijack one
    struct sc_mw_window_info two_hidden[] = {
        {.id = 1, .serial = "usb1", .visible = false, .closing = false},
        {.id = 2, .serial = "usb2", .visible = false, .closing = false},
    };
    r = sc_mw_route_tray_device(two_hidden, 2, "usb3");
    assert(r.action == SC_MW_ROUTE_NEW_WINDOW);

    // Visible assigned window -> open a new window
    struct sc_mw_window_info one_visible[] = {
        {.id = 1, .serial = "usb1", .visible = true, .closing = false},
    };
    r = sc_mw_route_tray_device(one_visible, 1, "usb2");
    assert(r.action == SC_MW_ROUTE_NEW_WINDOW);

    // Unassigned window -> reuse it even if multiple windows exist
    struct sc_mw_window_info with_empty[] = {
        {.id = 1, .serial = "usb1", .visible = true, .closing = false},
        {.id = 2, .serial = "", .visible = true, .closing = false},
    };
    r = sc_mw_route_tray_device(with_empty, 2, "usb2");
    assert(r.action == SC_MW_ROUTE_REUSE_WINDOW && r.target_window_id == 2);

    // Empty serial -> new window
    r = sc_mw_route_tray_device(one_visible, 1, "");
    assert(r.action == SC_MW_ROUTE_NEW_WINDOW);
}

int
main(void) {
    test_pick_unclaimed_device();
    test_close_action();
    test_route_ipc_launch();
    test_route_tray_device();
    return 0;
}
