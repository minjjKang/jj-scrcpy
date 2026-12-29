#ifndef SC_SESSION_H
#define SC_SESSION_H

#include "options.h"

struct sc_screen;
struct sc_session;

// Generation 0 uses the one-shot client events. For tray sessions, all
// SC_EVENT_SESSION_* messages carry the generation in user.data1 via
// uintptr_t (Windows x64). No event owns or borrows a session pointer.
struct sc_session *sc_session_create(uint64_t generation, uint32_t window_id,
                                     const struct scrcpy_options *options,
                                     const char *serial);
bool sc_session_start_server(struct sc_session *s, bool auto_root);
bool sc_session_start_media(struct sc_session *s, struct sc_screen *screen);
bool sc_session_bound(const struct sc_session *s);
void sc_session_request_stop(struct sc_session *s);
void sc_session_join(struct sc_session *s);
void sc_session_destroy(struct sc_session *s);

#endif
