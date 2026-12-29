#include "common.h"

#include <assert.h>
#include "sys/win/fluent.h"

static void
check_waiting_view(SDL_Renderer *renderer, SDL_Surface *output, UINT dpi,
                   struct sc_fluent_colors colors, enum sc_waiting_view view) {
    SDL_Texture *texture = sc_fluent_waiting_texture(renderer, dpi, &colors,
                                                     view);
    assert(texture);
    assert(texture->w == MulDiv(300, dpi, 96));
    assert(texture->h == MulDiv(236, dpi, 96));
    SDL_FRect dst = {0, 0, texture->w, texture->h};
    assert(SDL_RenderTexture(renderer, texture, NULL, &dst));
    assert(SDL_FlushRenderer(renderer));

    // The texture edges must blend with the surrounding SDL canvas.
    Uint8 r, g, b, a;
    assert(SDL_ReadSurfacePixel(output, 0, 0, &r, &g, &b, &a));
    assert(RGB(r, g, b) == colors.canvas);
    assert(SDL_ReadSurfacePixel(output, texture->w - 1, texture->h - 1,
                                &r, &g, &b, &a));
    assert(RGB(r, g, b) == colors.canvas);
    assert(SDL_ReadSurfacePixel(output, MulDiv(125, dpi, 96),
                                MulDiv(60, dpi, 96), &r, &g, &b, &a));
    assert(RGB(r, g, b) != colors.canvas);
    SDL_DestroyTexture(texture);
}

static void
check_compact_view(enum sc_waiting_view view, int height) {
    SDL_Surface *output = SDL_CreateSurface(244, height, SDL_PIXELFORMAT_XRGB8888);
    assert(output);
    SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(output);
    assert(renderer);
    struct sc_fluent_colors colors = {
        .canvas = RGB(255, 255, 255),
        .text = RGB(0, 0, 0),
        .secondary = RGB(60, 60, 60),
        .stroke = RGB(210, 210, 210),
    };
    SDL_Texture *texture = sc_fluent_waiting_texture(renderer, 96, &colors,
                                                     view);
    assert(texture);
    assert(SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255));
    assert(SDL_RenderClear(renderer));
    bool loading = view != SC_VIEW_IDLE && view != SC_VIEW_ROOT_FAILED;
    assert(sc_waiting_view_loading(view) == loading);
    SDL_Color accent = {0, 100, 255, 255};
    sc_fluent_render_waiting(renderer, texture, loading ? &accent : NULL);
    assert(SDL_FlushRenderer(renderer));

    // A compact view contains the title and instructions without the blue art.
    bool title = false, instructions = false, bar = false;
    for (int y = 0; y < output->h; ++y) {
        for (int x = 0; x < output->w; ++x) {
            Uint8 r, g, b, a;
            assert(SDL_ReadSurfacePixel(output, x, y, &r, &g, &b, &a));
            bar |= r == 0 && g == 100 && b == 255;
            if (r < 128 && g < 128 && b < 128) {
                title |= y < output->h / 3;
                instructions |= y > output->h * 3 / 5;
            }
        }
    }
    assert(title && instructions);
    assert(bar == loading);
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(output);
}

int
main(int argc, char *argv[]) {
    (void) argc;
    (void) argv;

    ULONG_PTR token;
    assert(sc_fluent_init(&token));
    SDL_Surface *output = SDL_CreateSurface(600, 472, SDL_PIXELFORMAT_XRGB8888);
    assert(output);
    SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(output);
    assert(renderer);

    struct sc_fluent_colors colors = sc_fluent_colors();
    colors.dark = false;
    colors.canvas = RGB(247, 249, 251);
    check_waiting_view(renderer, output, 96, colors, SC_VIEW_IDLE);
    check_waiting_view(renderer, output, 120, colors, SC_VIEW_CONNECTING);
    check_waiting_view(renderer, output, 96, colors, SC_VIEW_ROOTING);
    check_waiting_view(renderer, output, 96, colors, SC_VIEW_ROOT_FAILED);
    colors.dark = true;
    colors.canvas = RGB(32, 34, 39);
    check_waiting_view(renderer, output, 144, colors, SC_VIEW_IDLE);
    check_waiting_view(renderer, output, 192, colors, SC_VIEW_CONNECTING);

    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(output);
    check_compact_view(SC_VIEW_IDLE, 89);
    check_compact_view(SC_VIEW_ROOT_FAILED, 89);
    check_compact_view(SC_VIEW_CONNECTING, 89);
    check_compact_view(SC_VIEW_ROOTING, 48);
    check_compact_view(SC_VIEW_PUSH, 48);
    check_compact_view(SC_VIEW_TUNNEL, 48);
    check_compact_view(SC_VIEW_START, 48);
    check_compact_view(SC_VIEW_FIRST_FRAME, 48);
    sc_fluent_shutdown(token);
    return 0;
}
