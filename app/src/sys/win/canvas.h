#ifndef SC_WIN_CANVAS_H
#define SC_WIN_CANVAS_H

#include <winsock2.h>
#include <windows.h>

#include <SDL3/SDL.h>

bool SDLCALL
sc_canvas_filter_key(void *userdata, SDL_Event *event);

bool
sc_canvas_attach(HWND hwnd, SDL_Window *window);

void
sc_canvas_detach(HWND hwnd);

#endif
