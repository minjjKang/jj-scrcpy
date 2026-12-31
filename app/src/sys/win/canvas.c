#include "canvas.h"

#include <commctrl.h>
#include "events.h"

// SDL checks GetForegroundWindow(), which returns the host, not its child.
// Stamp keys when SDL queues them, before focus can move to another device.
static SDL_WindowID focused_id;
static WCHAR high_surrogate;

bool SDLCALL
sc_canvas_filter_key(void *userdata, SDL_Event *event) {
    (void) userdata;
    if ((event->type == SDL_EVENT_KEY_DOWN || event->type == SDL_EVENT_KEY_UP)
            && SDL_IsMainThread() && !event->key.windowID) {
        event->key.windowID = focused_id;
        return focused_id != 0;
    }
    return true;
}

static void
release_focus(void) {
    SDL_ResetKeyboard(); // Route releases to the previous device.
    focused_id = 0;
    high_surrogate = 0;
}

static void
queue_char(WCHAR ch) {
    WCHAR high = high_surrogate;
    high_surrogate = 0;
    if (IS_HIGH_SURROGATE(ch)) {
        high_surrogate = ch;
        return;
    }
    Uint32 code = ch;
    if (IS_LOW_SURROGATE(ch)) {
        if (!high) {
            return;
        }
        code = 0x10000 + ((high - 0xd800) << 10) + (ch - 0xdc00);
    }
    if (code >= 32 && code != 127) {
        SDL_Event event = {.user = {
            .type = SC_EVENT_CANVAS_CHAR,
            .windowID = focused_id,
            .code = code,
        }};
        SDL_PushEvent(&event);
    }
}

static LRESULT CALLBACK
canvas_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id,
            DWORD_PTR data) {
    (void) id;
    SDL_Window *window = (SDL_Window *) data;
    switch (msg) {
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_XBUTTONDOWN:
            SetFocus(hwnd);
            break;
        case WM_SETFOCUS:
            focused_id = SDL_GetWindowID(window);
            break;
        case WM_KILLFOCUS:
            release_focus();
            break;
        case WM_CHAR:
            // SDL drops text without a focused top-level SDL window.
            if (GetFocus() == hwnd && SDL_TextInputActive(window)) {
                queue_char((WCHAR) wp);
            }
            return 0;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

bool
sc_canvas_attach(HWND hwnd, SDL_Window *window) {
    if (!SetWindowSubclass(hwnd, canvas_proc, 1, (DWORD_PTR) window)) {
        return false;
    }
    if (GetFocus() == hwnd) {
        focused_id = SDL_GetWindowID(window);
    }
    return true;
}

void
sc_canvas_detach(HWND hwnd) {
    if (GetFocus() == hwnd) {
        release_focus();
    }
    RemoveWindowSubclass(hwnd, canvas_proc, 1);
}
