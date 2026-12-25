#include "multi_window.h"

#include <string.h>

#include "adb/adb_device.h"

static bool
is_serial_used(const char *serial, const char *const *used_serials,
               size_t used_count) {
    for (size_t i = 0; i < used_count; ++i) {
        if (used_serials[i] && strcmp(used_serials[i], serial) == 0) {
            return true;
        }
    }
    return false;
}

const char *
sc_mw_pick_unclaimed_device(const struct sc_adb_device_list *devices,
                            const char *const *used_serials, size_t used_count,
                            bool select_usb, bool select_tcpip) {
    if (!devices) {
        return NULL;
    }
    for (size_t i = 0; i < devices->count; ++i) {
        const struct sc_adb_entry *d = &devices->items[i];
        if (!sc_adb_state_online(d->state)) {
            continue;
        }
        if (select_usb || select_tcpip) {
            bool is_usb =
                sc_adb_device_get_type(d->serial) == SC_ADB_DEVICE_TYPE_USB;
            if (is_usb != select_usb) {
                continue;
            }
        }
        if (is_serial_used(d->serial, used_serials, used_count)) {
            continue;
        }
        return d->serial;
    }
    return NULL;
}

enum sc_mw_close_action
sc_mw_close_action(size_t open_window_count) {
    return open_window_count > 1 ? SC_MW_CLOSE_DESTROY_WINDOW
                                 : SC_MW_CLOSE_HIDE_TO_TRAY;
}

struct sc_mw_route
sc_mw_route_ipc_launch(const struct sc_mw_window_info *windows, size_t count,
                       const char *serial) {
    if (serial && *serial) {
        for (size_t i = 0; i < count; ++i) {
            const struct sc_mw_window_info *w = &windows[i];
            if (!w->closing && w->serial && strcmp(w->serial, serial) == 0) {
                return (struct sc_mw_route) {
                    .action = SC_MW_ROUTE_FOCUS_WINDOW,
                    .target_window_id = w->id,
                };
            }
        }
        for (size_t i = 0; i < count; ++i) {
            const struct sc_mw_window_info *w = &windows[i];
            if (!w->closing && (!w->serial || !*w->serial)) {
                return (struct sc_mw_route) {
                    .action = SC_MW_ROUTE_REUSE_WINDOW,
                    .target_window_id = w->id,
                };
            }
        }
        return (struct sc_mw_route) {.action = SC_MW_ROUTE_NEW_WINDOW};
    }

    for (size_t i = 0; i < count; ++i) {
        const struct sc_mw_window_info *w = &windows[i];
        if (!w->closing && w->visible) {
            return (struct sc_mw_route) {.action = SC_MW_ROUTE_NEW_WINDOW};
        }
    }
    return (struct sc_mw_route) {.action = SC_MW_ROUTE_SHOW_ALL};
}

struct sc_mw_route
sc_mw_route_tray_device(const struct sc_mw_window_info *windows, size_t count,
                        const char *serial) {
    if (!serial || !*serial) {
        return (struct sc_mw_route) {.action = SC_MW_ROUTE_NEW_WINDOW};
    }
    size_t open_count = 0;
    const struct sc_mw_window_info *single_hidden = NULL;
    for (size_t i = 0; i < count; ++i) {
        const struct sc_mw_window_info *w = &windows[i];
        if (w->closing) {
            continue;
        }
        ++open_count;
        if (!w->visible) {
            single_hidden = w;
        }
        if (w->serial && strcmp(w->serial, serial) == 0) {
            return (struct sc_mw_route) {
                .action = SC_MW_ROUTE_FOCUS_WINDOW,
                .target_window_id = w->id,
            };
        }
    }
    for (size_t i = 0; i < count; ++i) {
        const struct sc_mw_window_info *w = &windows[i];
        if (!w->closing && (!w->serial || !*w->serial)) {
            return (struct sc_mw_route) {
                .action = SC_MW_ROUTE_REUSE_WINDOW,
                .target_window_id = w->id,
            };
        }
    }
    if (open_count == 1 && single_hidden) {
        return (struct sc_mw_route) {
            .action = SC_MW_ROUTE_REUSE_WINDOW,
            .target_window_id = single_hidden->id,
        };
    }
    return (struct sc_mw_route) {.action = SC_MW_ROUTE_NEW_WINDOW};
}
