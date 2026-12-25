#ifndef SC_MULTI_WINDOW_H
#define SC_MULTI_WINDOW_H

#include "common.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "adb/adb_tracker.h"

enum sc_mw_close_action {
    SC_MW_CLOSE_HIDE_TO_TRAY,
    SC_MW_CLOSE_DESTROY_WINDOW,
};

enum sc_mw_route_action {
    SC_MW_ROUTE_SHOW_ALL,
    SC_MW_ROUTE_FOCUS_WINDOW,
    SC_MW_ROUTE_REUSE_WINDOW,
    SC_MW_ROUTE_NEW_WINDOW,
};

struct sc_mw_window_info {
    uint32_t id;
    const char *serial;
    bool visible;
    bool closing;
};

struct sc_mw_route {
    enum sc_mw_route_action action;
    uint32_t target_window_id;
};

const char *
sc_mw_pick_unclaimed_device(const struct sc_adb_device_list *devices,
                            const char *const *used_serials, size_t used_count,
                            bool select_usb, bool select_tcpip);

enum sc_mw_close_action
sc_mw_close_action(size_t open_window_count);

struct sc_mw_route
sc_mw_route_ipc_launch(const struct sc_mw_window_info *windows, size_t count,
                       const char *serial);

struct sc_mw_route
sc_mw_route_tray_device(const struct sc_mw_window_info *windows, size_t count,
                        const char *serial);

#endif
