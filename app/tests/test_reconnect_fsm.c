#include "reconnect_fsm.h"

#include <assert.h>
#include <string.h>

#ifdef NDEBUG
#error Assertions required
#endif

int
main(void) {
    struct sc_adb_entry devices[] = {
        {.serial = "bad", .state = "offline"},
        {.serial = "one", .state = "device"},
        {.serial = "two", .state = "device"},
    };
    struct sc_adb_device_list list = {devices, 3}, empty = {0};
    struct sc_reconnect_fsm f;
    sc_reconnect_fsm_init(&f);
    sc_reconnect_fsm_devices_updated(&f, &list);
    sc_tick now = 1;
    struct sc_fsm_action a = sc_reconnect_fsm_poll(&f, now);
    assert(a.type == SC_FSM_ACTION_START && !strcmp(a.serial, "one"));
    uint64_t gen = a.generation;
    for (int i = 0; i < 100; ++i) {
        sc_reconnect_fsm_session_connected(&f, gen - 1);
        assert(f.state == SC_FSM_CONNECTING);
        sc_reconnect_fsm_session_connected(&f, gen);
        sc_reconnect_fsm_session_failed(&f, gen - 1, now);
        sc_reconnect_fsm_session_disconnected(&f, gen - 1, now);
        assert(f.state == SC_FSM_STREAMING);
        f.rooted = true;
        sc_reconnect_fsm_session_disconnected(&f, gen, now);
        assert(!f.rooted);
        a = sc_reconnect_fsm_poll(&f, now);
        assert(a.type == SC_FSM_ACTION_RETIRE && a.generation == gen);
        sc_reconnect_fsm_devices_updated(&f, &empty);
        sc_reconnect_fsm_session_retired(&f, gen - 1);
        assert(f.state == SC_FSM_RETIRING);
        sc_reconnect_fsm_session_retired(&f, gen);
        assert(f.state == SC_FSM_WAITING);
        a = sc_reconnect_fsm_poll(&f, now);
        assert(a.type == SC_FSM_ACTION_WAIT && a.wake_at == INT64_MAX);
        sc_reconnect_fsm_devices_updated(&f, &list);
        a = sc_reconnect_fsm_poll(&f, now);
        ++gen;
        assert(!f.failures && a.type == SC_FSM_ACTION_START);
        assert(a.generation == gen && !strcmp(a.serial, "one"));
    }
    // An adbd restart must not cancel the in-flight root verification.
    assert(!f.auto_root);
    f.auto_root = true;
    f.rooting = true;
    sc_reconnect_fsm_devices_updated(&f, &empty);
    assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_NONE);
    sc_reconnect_fsm_devices_updated(&f, &list);
    sc_reconnect_fsm_root_failed(&f, gen - 1);
    assert(f.rooting && !f.root_failed);
    sc_reconnect_fsm_root_failed(&f, gen);
    assert(!f.rooting && f.root_failed);
    assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_RETIRE);
    sc_reconnect_fsm_session_retired(&f, gen);
    sc_reconnect_fsm_devices_updated(&f, &list);
    assert(sc_reconnect_fsm_next_deadline(&f) == INT64_MAX);
    f.auto_root = false;
    sc_reconnect_fsm_reconnect_now(&f);
    a = sc_reconnect_fsm_poll(&f, now);
    assert(!f.root_failed && a.type == SC_FSM_ACTION_START);
    gen = a.generation;

    int delays[] = {500, 1000, 2000, 4000, 8000, 8000, 8000};
    for (size_t i = 0; i < ARRAY_LEN(delays); ++i) {
        sc_reconnect_fsm_session_failed(&f, gen, now);
        assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_RETIRE);
        sc_reconnect_fsm_session_retired(&f, gen);
        now += SC_TICK_FROM_MS(delays[i]);
        sc_reconnect_fsm_devices_updated(&f, &list);
        a = sc_reconnect_fsm_poll(&f, now - 1);
        assert(a.type == SC_FSM_ACTION_WAIT && a.wake_at == now);
        a = sc_reconnect_fsm_poll(&f, now);
        assert(a.type == SC_FSM_ACTION_START);
        gen = a.generation;
    }
    for (int i = 0; i < 2; ++i) {
        const char *target = i ? "one" : "two";
        if (i) {
            sc_reconnect_fsm_session_connected(&f, gen);
        }
        assert(sc_reconnect_fsm_select_device(&f, target, &list));
        assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_RETIRE);
        sc_reconnect_fsm_session_failed(&f, gen, now);
        sc_reconnect_fsm_session_retired(&f, gen);
        a = sc_reconnect_fsm_poll(&f, now);
        assert(a.type == SC_FSM_ACTION_START && !strcmp(a.serial, target));
        gen = a.generation;

        // Re-selecting the same connecting device must not retire or reconnect.
        assert(sc_reconnect_fsm_select_device(&f, target, &list));
        assert(f.state == SC_FSM_CONNECTING);
        assert(f.active_generation == gen);
        assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_NONE);

        // Re-selecting the same streaming device must also be a no-op.
        if (!i) {
            sc_reconnect_fsm_session_connected(&f, gen);
            assert(sc_reconnect_fsm_select_device(&f, target, &list));
            assert(f.state == SC_FSM_STREAMING);
            assert(f.active_generation == gen);
            assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_NONE);
        }
    }
    sc_reconnect_fsm_hide_to_tray(&f);
    assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_RETIRE);
    sc_reconnect_fsm_session_retired(&f, gen);
    assert(f.state == SC_FSM_HIDDEN_IN_TRAY);
    assert(sc_reconnect_fsm_poll(&f, now).wake_at == INT64_MAX);
    sc_reconnect_fsm_show_from_tray(&f);
    a = sc_reconnect_fsm_poll(&f, now);
    assert(a.type == SC_FSM_ACTION_START && !strcmp(a.serial, "one"));
    sc_reconnect_fsm_request_exit(&f);
    assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_RETIRE);
    sc_reconnect_fsm_request_exit(&f);
    assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_WAIT);
    sc_reconnect_fsm_session_retired(&f, a.generation);
    assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_EXIT);
    assert(f.state == SC_FSM_EXITING);

    sc_reconnect_fsm_init(&f);
    assert(sc_reconnect_fsm_select_device(&f, "two", &empty));
    char oversized[129];
    memset(oversized, 'x', 128);
    oversized[128] = 0;
    assert(!sc_reconnect_fsm_select_device(&f, oversized, &list));
    sc_reconnect_fsm_hide_to_tray(&f);
    sc_reconnect_fsm_devices_updated(&f, &list);
    assert(sc_reconnect_fsm_poll(&f, now).wake_at == INT64_MAX);
    sc_reconnect_fsm_show_from_tray(&f);
    a = sc_reconnect_fsm_poll(&f, now);
    assert(a.type == SC_FSM_ACTION_START && !strcmp(a.serial, "two"));
    sc_reconnect_fsm_session_failed(&f, a.generation, now);
    assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_RETIRE);
    sc_reconnect_fsm_session_retired(&f, a.generation);
    assert(sc_reconnect_fsm_next_deadline(&f) > now);
    sc_reconnect_fsm_reconnect_now(&f);
    a = sc_reconnect_fsm_poll(&f, now);
    assert(a.type == SC_FSM_ACTION_START && !f.failures);
    sc_reconnect_fsm_session_connected(&f, a.generation);
    sc_reconnect_fsm_reconnect_now(&f);
    assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_RETIRE);
    sc_reconnect_fsm_session_retired(&f, a.generation);
    assert(sc_reconnect_fsm_poll(&f, now).type == SC_FSM_ACTION_START);
    return 0;
}
