#include "session_retirement.h"

#include <assert.h>
#include <SDL3/SDL_timer.h>
#include "events.h"

static void
drain_receiver_callbacks(void *userdata) {
    // FIFO barrier behind UHID callbacks from the joined receiver.
    (void) userdata;
}

static int
run_retirement(void *userdata) {
    struct sc_session_retirement *r = userdata;
    sc_mutex_lock(&r->mutex);
    for (;;) {
        while (!r->pending && !r->stopped) {
            sc_cond_wait(&r->wake, &r->mutex);
        }
        if (!r->pending) {
            break;
        }
        struct sc_session *session = r->pending;
        uint64_t gen = r->generation;
        r->pending = NULL;
        sc_mutex_unlock(&r->mutex);

        sc_session_join(session);
        while (!sc_run_on_main_thread(drain_receiver_callbacks, NULL, true)) {
            SDL_Delay(10);
        }
        sc_session_destroy(session);
        while (!sc_push_event_with_data(SC_EVENT_SESSION_RETIRED,
                                        (void *) (uintptr_t) gen)) {
            SDL_Delay(10);
        }
        sc_mutex_lock(&r->mutex);
    }
    sc_mutex_unlock(&r->mutex);
    return 0;
}

bool
sc_session_retirement_start(struct sc_session_retirement *r) {
    *r = (struct sc_session_retirement) {0};
    if (!sc_mutex_init(&r->mutex)) {
        return false;
    }
    if (sc_cond_init(&r->wake)) {
        if (sc_thread_create(&r->thread, run_retirement, "retire", r)) {
            return true;
        }
        sc_cond_destroy(&r->wake);
    }
    sc_mutex_destroy(&r->mutex);
    return false;
}

void
sc_session_retirement_submit(struct sc_session_retirement *r,
                             struct sc_session *session, uint64_t gen) {
    sc_mutex_lock(&r->mutex);
    assert(session && !r->pending);
    r->pending = session;
    r->generation = gen;
    sc_cond_signal(&r->wake);
    sc_mutex_unlock(&r->mutex);
}

void
sc_session_retirement_stop(struct sc_session_retirement *r) {
    sc_mutex_lock(&r->mutex);
    r->stopped = true;
    sc_cond_signal(&r->wake);
    sc_mutex_unlock(&r->mutex);
    sc_thread_join(&r->thread, NULL);
    sc_cond_destroy(&r->wake);
    sc_mutex_destroy(&r->mutex);
}
