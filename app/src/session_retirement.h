#ifndef SC_SESSION_RETIREMENT_H
#define SC_SESSION_RETIREMENT_H

#include "session.h"
#include "util/thread.h"

struct sc_retire_item {
    struct sc_session *session;
    uint64_t generation;
    uint32_t window_id;
};

struct sc_session_retirement {
    sc_thread thread;
    sc_mutex mutex;
    sc_cond wake;
    struct sc_retire_item *items;
    size_t head;
    size_t count;
    size_t cap;
    bool stopped;
};

bool sc_session_retirement_start(struct sc_session_retirement *r);
void sc_session_retirement_submit(struct sc_session_retirement *r,
                                  struct sc_session *session, uint64_t gen,
                                  uint32_t window_id);
void sc_session_retirement_stop(struct sc_session_retirement *r);

#endif
