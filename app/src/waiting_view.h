#ifndef SC_WAITING_VIEW_H
#define SC_WAITING_VIEW_H

#include <stdbool.h>

enum sc_waiting_view {
    SC_VIEW_IDLE,
    SC_VIEW_CONNECTING,
    SC_VIEW_ROOTING,
    SC_VIEW_PUSH,
    SC_VIEW_TUNNEL,
    SC_VIEW_START,
    SC_VIEW_FIRST_FRAME,
    SC_VIEW_ROOT_FAILED,
};

static inline bool
sc_waiting_view_loading(enum sc_waiting_view view) {
    return view != SC_VIEW_IDLE && view != SC_VIEW_ROOT_FAILED;
}

#endif
