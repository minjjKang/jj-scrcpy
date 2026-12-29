#ifndef SC_FLUENT_H
#define SC_FLUENT_H

#include <stdbool.h>
#include "waiting_view.h"
#include <winsock2.h>
#include <windows.h>
#include <SDL3/SDL.h>

struct sc_fluent_colors {
    COLORREF background, canvas, surface, hover, pressed, stroke;
    COLORREF text, secondary, disabled, accent, on_accent, selected;
    COLORREF success, error, error_bg;
    bool dark, high_contrast;
};

struct sc_fluent_theme {
    struct sc_fluent_colors colors;
    HFONT body, heading, caption, icon, small_icon, mono;
    UINT dpi;
};

bool sc_fluent_init(ULONG_PTR *token);
void sc_fluent_shutdown(ULONG_PTR token);
UINT sc_fluent_dpi(HWND hwnd);
struct sc_fluent_colors sc_fluent_colors(void);
void sc_fluent_apply_frame(HWND hwnd, const struct sc_fluent_colors *colors);
void sc_fluent_set_dpi(struct sc_fluent_theme *theme, UINT dpi);
void sc_fluent_destroy_fonts(struct sc_fluent_theme *theme);

HBRUSH sc_fluent_brush(HDC dc, COLORREF color);
void sc_fluent_round_rect(HDC dc, RECT rect, int radius, COLORREF fill,
                          COLORREF stroke);
void sc_fluent_text(HDC dc, HFONT font, COLORREF color, RECT rect,
                    const wchar_t *text, UINT alignment);

SDL_Texture *sc_fluent_waiting_texture(SDL_Renderer *renderer, UINT dpi,
                                       const struct sc_fluent_colors *colors,
                                       enum sc_waiting_view view);
void sc_fluent_render_waiting(SDL_Renderer *renderer, SDL_Texture *texture,
                              const SDL_Color *accent);

#endif
