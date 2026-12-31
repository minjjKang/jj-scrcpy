#include "common.h"

#include <assert.h>
#include "sys/win/canvas.h"
#include "events.h"
#include <SDL3/SDL.h>

int
main(int argc, char *argv[]) {
    (void) argc;
    (void) argv;
    assert(SDL_Init(SDL_INIT_VIDEO));
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW wc = {
        .style = CS_OWNDC,
        .lpfnWndProc = DefWindowProcW,
        .hInstance = instance,
        .lpszClassName = L"TestCanvas",
    };
    assert(RegisterClassW(&wc));
    HWND host = CreateWindowW(L"STATIC", NULL, WS_POPUP, 0, 0, 320, 240,
                              NULL, NULL, instance, NULL);
    HWND edit = CreateWindowW(L"EDIT", NULL, WS_CHILD | WS_VISIBLE,
                              0, 200, 320, 40, host, NULL, instance, NULL);
    HWND canvas = CreateWindowW(wc.lpszClassName, NULL, WS_CHILD | WS_VISIBLE,
                                0, 0, 320, 200, host, NULL, instance, NULL);
    assert(host && edit && canvas);
    SDL_PropertiesID props = SDL_CreateProperties();
    assert(SDL_SetPointerProperty(props,
            SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER, canvas));
    SDL_Window *window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    assert(window && SDL_StartTextInput(window));
    SDL_SetEventFilter(sc_canvas_filter_key, NULL);
    assert(sc_canvas_attach(canvas, window));

    SetFocus(edit);
    assert(GetFocus() == edit);
    SendMessageW(canvas, WM_MOUSEMOVE, 0, MAKELPARAM(10, 10));
    assert(GetFocus() == edit);
    SendMessageW(canvas, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 10));
    SendMessageW(canvas, WM_LBUTTONUP, 0, MAKELPARAM(10, 10));
    assert(GetFocus() == canvas);
    SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
    SendMessageW(GetFocus(), WM_KEYDOWN, 'A', 0x001e0001);
    SendMessageW(GetFocus(), WM_CHAR, '!', 1);
    SendMessageW(GetFocus(), WM_CHAR, '\r', 1);
    SendMessageW(GetFocus(), WM_CHAR, 0xd83d, 1);
    SendMessageW(GetFocus(), WM_CHAR, 0xde00, 1);
    SetFocus(edit);
    SendMessageW(GetFocus(), WM_CHAR, 'b', 1);
    assert(GetWindowTextLengthW(edit) == 1);
    SDL_Event event;
    assert(SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_KEY_DOWN,
                          SDL_EVENT_KEY_DOWN) == 1);
    assert(event.key.windowID == SDL_GetWindowID(window));
    assert(event.key.scancode == SDL_SCANCODE_A);
    assert(SDL_PeepEvents(&event, 1, SDL_GETEVENT, SC_EVENT_CANVAS_CHAR,
                          SC_EVENT_CANVAS_CHAR) == 1);
    assert(event.user.windowID == SDL_GetWindowID(window));
    assert(event.user.code == '!');
    assert(SDL_PeepEvents(&event, 1, SDL_GETEVENT, SC_EVENT_CANVAS_CHAR,
                          SC_EVENT_CANVAS_CHAR) == 1);
    assert(event.user.code == 0x1f600);
    assert(SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_KEY_UP,
                          SDL_EVENT_KEY_UP) == 1);
    assert(event.key.windowID == SDL_GetWindowID(window));
    assert(event.key.scancode == SDL_SCANCODE_A);
    assert(!SDL_HasEvent(SC_EVENT_CANVAS_CHAR));
    assert(!SDL_HasEvent(SDL_EVENT_TEXT_INPUT));

    // Raw keyboard modes must not also inject translated text.
    assert(SDL_StopTextInput(window));
    SetFocus(canvas);
    SendMessageW(canvas, WM_CHAR, '!', 1);
    assert(!SDL_HasEvent(SC_EVENT_CANVAS_CHAR));
    sc_canvas_detach(canvas);
    SDL_DestroyWindow(window);
    DestroyWindow(host);
    SDL_Quit();
    return 0;
}
