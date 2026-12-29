#ifndef SC_TERMINAL_H
#define SC_TERMINAL_H

#include "adb_commands.h"
#include "fluent.h"

struct sc_terminal;

struct sc_terminal *
sc_terminal_create(HWND parent, struct sc_fluent_theme *theme);

void
sc_terminal_destroy(struct sc_terminal *t);

void
sc_terminal_layout(struct sc_terminal *t, int y, int width, int height);

void
sc_terminal_device(struct sc_terminal *t, const char *device);

bool
sc_terminal_send(struct sc_terminal *t, enum sc_cmd_target target,
                 const char *command);

void
sc_terminal_batch(struct sc_terminal *t, const char *text, bool start);

#endif
