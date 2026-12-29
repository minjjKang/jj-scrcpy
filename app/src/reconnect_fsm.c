#include "reconnect_fsm.h"

#include <string.h>

static void
reset_retry(struct sc_reconnect_fsm *f) {
    f->root_failed = false;
    f->failures = 0;
    f->next_retry_at = 0;
}

static bool
active(const struct sc_reconnect_fsm *f) {
    return f->state == SC_FSM_CONNECTING || f->state == SC_FSM_STREAMING;
}

static void
retire(struct sc_reconnect_fsm *f) {
    if (active(f)) {
        f->rooting = false;
        f->rooted = false;
        f->state = SC_FSM_RETIRING;
        f->retire_pending = true;
    }
}

void
sc_reconnect_fsm_init(struct sc_reconnect_fsm *f) {
    *f = (struct sc_reconnect_fsm) {.state = SC_FSM_WAITING};
}

void
sc_reconnect_fsm_devices_updated(struct sc_reconnect_fsm *f,
                                 const struct sc_adb_device_list *list) {
    bool online = false;
    for (size_t i = 0; i < list->count; ++i) {
        const struct sc_adb_entry *d = &list->items[i];
        if (sc_adb_state_online(d->state)) {
            if (!*f->target_serial) {
                strcpy(f->target_serial, d->serial);
            }
            if (!strcmp(f->target_serial, d->serial)) {
                online = true;
                break;
            }
        }
    }
    if (online && !f->online) {
        reset_retry(f);
    } else if (!online && !f->rooting) {
        f->root_failed = false;
        retire(f);
    }
    f->online = online;
}

void
sc_reconnect_fsm_reconnect_now(struct sc_reconnect_fsm *f) {
    reset_retry(f);
    retire(f);
    f->start_immediately_after_retire = f->state == SC_FSM_RETIRING;
}

bool
sc_reconnect_fsm_select_device(struct sc_reconnect_fsm *f, const char *serial,
                               const struct sc_adb_device_list *list) {
    if (!serial || strlen(serial) >= sizeof(f->target_serial) || f->exiting) {
        return false;
    }
    if (strcmp(f->target_serial, serial) == 0
            && (f->state == SC_FSM_STREAMING || f->state == SC_FSM_CONNECTING)
            && !f->retire_pending) {
        return true;
    }
    memmove(f->target_serial, serial, strlen(serial) + 1);
    sc_reconnect_fsm_reconnect_now(f);
    sc_reconnect_fsm_devices_updated(f, list);
    return true;
}

void
sc_reconnect_fsm_hide_to_tray(struct sc_reconnect_fsm *f) {
    f->hidden_in_tray = true;
    retire(f);
    if (f->state == SC_FSM_WAITING) {
        f->state = SC_FSM_HIDDEN_IN_TRAY;
    }
}

void
sc_reconnect_fsm_show_from_tray(struct sc_reconnect_fsm *f) {
    if (f->hidden_in_tray) {
        f->hidden_in_tray = false;
        reset_retry(f);
        if (f->state == SC_FSM_HIDDEN_IN_TRAY) {
            f->state = SC_FSM_WAITING;
        }
    }
}

void
sc_reconnect_fsm_request_exit(struct sc_reconnect_fsm *f) {
    f->exiting = true;
    retire(f);
}

void
sc_reconnect_fsm_root_failed(struct sc_reconnect_fsm *f, uint64_t gen) {
    if (gen == f->active_generation && f->state == SC_FSM_CONNECTING) {
        f->root_failed = f->online;
        retire(f);
    }
}

void
sc_reconnect_fsm_session_connected(struct sc_reconnect_fsm *f, uint64_t gen) {
    if (gen == f->active_generation && f->state == SC_FSM_CONNECTING) {
        f->rooting = false;
        f->state = SC_FSM_STREAMING;
        reset_retry(f);
    }
}

void
sc_reconnect_fsm_session_failed(struct sc_reconnect_fsm *f, uint64_t gen,
                                sc_tick now) {
    if (gen != f->active_generation || !active(f)) {
        return;
    }
    if (f->online) {
        f->next_retry_at = now + SC_TICK_FROM_MS(500 << f->failures);
        if (f->failures < 4) {
            ++f->failures;
        }
    }
    retire(f);
}

void
sc_reconnect_fsm_session_disconnected(struct sc_reconnect_fsm *f, uint64_t gen,
                                      sc_tick now) {
    sc_reconnect_fsm_session_failed(f, gen, now);
}

void
sc_reconnect_fsm_session_retired(struct sc_reconnect_fsm *f, uint64_t gen) {
    if (gen == f->active_generation && f->state == SC_FSM_RETIRING
            && !f->retire_pending) {
        if (f->start_immediately_after_retire) {
            reset_retry(f);
            f->start_immediately_after_retire = false;
        }
        f->state = f->hidden_in_tray ? SC_FSM_HIDDEN_IN_TRAY : SC_FSM_WAITING;
    }
}

sc_tick
sc_reconnect_fsm_next_deadline(const struct sc_reconnect_fsm *f) {
    return f->state == SC_FSM_WAITING && f->online && !f->hidden_in_tray
            && !f->root_failed
         ? f->next_retry_at : INT64_MAX;
}

struct sc_fsm_action
sc_reconnect_fsm_poll(struct sc_reconnect_fsm *f, sc_tick now) {
    if (f->retire_pending) {
        f->retire_pending = false;
        return (struct sc_fsm_action) {
            .type = SC_FSM_ACTION_RETIRE, .generation = f->active_generation,
        };
    }
    if (f->exiting && f->state != SC_FSM_RETIRING) {
        f->state = SC_FSM_EXITING;
        return (struct sc_fsm_action) {.type = SC_FSM_ACTION_EXIT};
    }
    sc_tick deadline = sc_reconnect_fsm_next_deadline(f);
    if (deadline != INT64_MAX && now >= deadline) {
        f->state = SC_FSM_CONNECTING;
        return (struct sc_fsm_action) {
            .type = SC_FSM_ACTION_START,
            .generation = ++f->active_generation,
            .serial = f->target_serial,
        };
    }
    return (struct sc_fsm_action) {
        .type = active(f) ? SC_FSM_ACTION_NONE : SC_FSM_ACTION_WAIT,
        .wake_at = deadline,
    };
}
