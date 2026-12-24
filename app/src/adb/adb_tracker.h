#ifndef SC_ADB_TRACKER_H
#define SC_ADB_TRACKER_H

#include "common.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct sc_adb_entry {
    char serial[128];
    char state[32];
    char model[128];
    char device[128];
    uint64_t transport_id;
    bool is_tcpip;
};

struct sc_adb_device_list {
    struct sc_adb_entry *items;
    size_t count;
};

bool sc_adb_state_online(const char *state);
bool sc_adb_parse_track_devices(const char *payload, size_t len,
                                struct sc_adb_device_list *out);
void sc_adb_enrich_from_devices_long(const char *payload, size_t len,
                                     struct sc_adb_device_list *list);
void sc_adb_device_list_destroy(struct sc_adb_device_list *list);

// Each update transfers one immutable heap snapshot to the SDL consumer.
struct sc_adb_tracker;
struct sc_adb_tracker *sc_adb_tracker_start(void);
void sc_adb_tracker_refresh(struct sc_adb_tracker *tracker);
void sc_adb_tracker_stop(struct sc_adb_tracker *tracker);

#endif
