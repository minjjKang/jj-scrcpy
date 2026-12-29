#ifndef SC_RECONNECT_FSM_H
#define SC_RECONNECT_FSM_H

#include "adb/adb_tracker.h"
#include "util/tick.h"

enum sc_fsm_state {
    SC_FSM_WAITING,
    SC_FSM_CONNECTING,
    SC_FSM_STREAMING,
    SC_FSM_RETIRING,
    SC_FSM_HIDDEN_IN_TRAY,
    SC_FSM_EXITING,
};

struct sc_fsm_action {
    enum {
        SC_FSM_ACTION_NONE,
        SC_FSM_ACTION_START,
        SC_FSM_ACTION_RETIRE,
        SC_FSM_ACTION_WAIT,
        SC_FSM_ACTION_EXIT,
    } type;
    uint64_t generation;
    const char *serial; // borrowed until next mutation
    sc_tick wake_at;
};

struct sc_reconnect_fsm {
    enum sc_fsm_state state;
    char target_serial[128];
    uint64_t active_generation;
    unsigned failures;
    sc_tick next_retry_at;
    bool auto_root;
    bool rooting;
    bool rooted;
    bool root_failed;
    bool online;
    bool hidden_in_tray;
    bool exiting;
    bool retire_pending;
    bool start_immediately_after_retire;
};

void sc_reconnect_fsm_init(struct sc_reconnect_fsm *f);
void sc_reconnect_fsm_devices_updated(struct sc_reconnect_fsm *f,
                                      const struct sc_adb_device_list *list);
bool sc_reconnect_fsm_select_device(struct sc_reconnect_fsm *f, const char *serial,
                                    const struct sc_adb_device_list *list);
void sc_reconnect_fsm_reconnect_now(struct sc_reconnect_fsm *f);
void sc_reconnect_fsm_hide_to_tray(struct sc_reconnect_fsm *f);
void sc_reconnect_fsm_show_from_tray(struct sc_reconnect_fsm *f);
void sc_reconnect_fsm_request_exit(struct sc_reconnect_fsm *f);
void sc_reconnect_fsm_root_failed(struct sc_reconnect_fsm *f, uint64_t gen);
void sc_reconnect_fsm_session_connected(struct sc_reconnect_fsm *f, uint64_t gen);
void sc_reconnect_fsm_session_failed(struct sc_reconnect_fsm *f, uint64_t gen,
                                     sc_tick now);
void sc_reconnect_fsm_session_disconnected(struct sc_reconnect_fsm *f,
                                           uint64_t gen, sc_tick now);
void sc_reconnect_fsm_session_retired(struct sc_reconnect_fsm *f, uint64_t gen);
sc_tick sc_reconnect_fsm_next_deadline(const struct sc_reconnect_fsm *f);
struct sc_fsm_action sc_reconnect_fsm_poll(struct sc_reconnect_fsm *f, sc_tick now);

#endif
