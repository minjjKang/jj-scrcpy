#ifndef SC_SESSION_RETIREMENT_H
#define SC_SESSION_RETIREMENT_H

#include "session.h"
#include "util/thread.h"

// The FSM permits exactly one outstanding retirement.
struct sc_session_retirement {
    sc_thread thread;
    sc_mutex mutex;
    sc_cond wake;
    struct sc_session *pending;
    uint64_t generation;
    bool stopped;
};

bool sc_session_retirement_start(struct sc_session_retirement *r);
void sc_session_retirement_submit(struct sc_session_retirement *r,
                                  struct sc_session *session, uint64_t gen);
void sc_session_retirement_stop(struct sc_session_retirement *r);

#endif
