#include "session_retirement.h"

#include <assert.h>
#include <stdlib.h>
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
        while (!r->count && !r->stopped) {
            sc_cond_wait(&r->wake, &r->mutex);
        }
        if (!r->count) {
            break;
        }
        struct sc_retire_item item = r->items[r->head];
        r->head = (r->head + 1) % r->cap;
        --r->count;
        sc_mutex_unlock(&r->mutex);

        sc_session_join(item.session);
        while (!sc_run_on_main_thread(drain_receiver_callbacks, NULL, true)) {
            SDL_Delay(10);
        }
        sc_session_destroy(item.session);
        while (!sc_push_window_event_with_data(
                SC_EVENT_SESSION_RETIRED, item.window_id,
                (void *) (uintptr_t) item.generation)) {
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
                             struct sc_session *session, uint64_t gen,
                             uint32_t window_id) {
    assert(session);
    sc_mutex_lock(&r->mutex);
    if (r->count == r->cap) {
        size_t new_cap = r->cap ? r->cap * 2 : 8;
        struct sc_retire_item *next = malloc(new_cap * sizeof(*next));
        assert(next);
        if (next) {
            for (size_t i = 0; i < r->count; ++i) {
                next[i] = r->items[(r->head + i) % r->cap];
            }
            free(r->items);
            r->items = next;
            r->head = 0;
            r->cap = new_cap;
        }
    }
    if (r->count < r->cap) {
        size_t tail = (r->head + r->count) % r->cap;
        r->items[tail] = (struct sc_retire_item) {
            .session = session,
            .generation = gen,
            .window_id = window_id,
        };
        ++r->count;
        sc_cond_signal(&r->wake);
    }
    sc_mutex_unlock(&r->mutex);
}

void
sc_session_retirement_stop(struct sc_session_retirement *r) {
    sc_mutex_lock(&r->mutex);
    r->stopped = true;
    sc_cond_signal(&r->wake);
    sc_mutex_unlock(&r->mutex);
    sc_thread_join(&r->thread, NULL);
    free(r->items);
    r->items = NULL;
    r->head = 0;
    r->count = 0;
    r->cap = 0;
    sc_cond_destroy(&r->wake);
    sc_mutex_destroy(&r->mutex);
}
