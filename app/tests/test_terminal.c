#define UNICODE
#define _UNICODE
#include "common.h"

#include <assert.h>
#include "sys/win/terminal.h"
#include <commctrl.h>

// Use an empty environment for the local cmd.exe built-in used in this test.
wchar_t *
sc_adb_cmds_environment(const char *serial) {
    (void) serial;
    return calloc(2, sizeof(wchar_t));
}

static void
type_line(HWND edit, const wchar_t *text) {
    while (*text) {
        SendMessageW(edit, WM_CHAR, *text++, 1);
    }
}

static void
expect(HWND edit, const wchar_t *expected) {
    wchar_t buf[256];
    GetWindowTextW(edit, buf, ARRAY_LEN(buf));
    assert(!wcscmp(buf, expected));
}

int
main(int argc, char *argv[]) {
    (void) argc;
    (void) argv;
    HWND parent = CreateWindowW(WC_STATIC, NULL, WS_POPUP, 0, 0, 640, 240,
                                NULL, NULL, GetModuleHandleW(NULL), NULL);
    assert(parent);
    struct sc_fluent_theme theme = {.dpi = 96};
    struct sc_terminal *t = sc_terminal_create(parent, &theme);
    assert(t);
    sc_terminal_layout(t, 0, 640, 240);
    HWND pane = GetWindow(parent, GW_CHILD);
    HWND edit = FindWindowExW(pane, NULL, WC_EDIT, L"> ");
    assert(edit);
    theme.colors.surface = RGB(255, 255, 255);
    HDC dc = CreateCompatibleDC(NULL);
    assert(dc);
    HWND log = NULL;
    for (int i = 0; i < SC_TARGET_COUNT; ++i) {
        log = FindWindowExW(pane, log, WC_EDIT, NULL);
        assert(log);
        LRESULT brush = SendMessageW(pane, WM_CTLCOLOREDIT, (WPARAM) dc,
                                     (LPARAM) log);
        assert((HBRUSH) brush == GetStockObject(BLACK_BRUSH));
        assert(GetBkColor(dc) == RGB(0, 0, 0));
        assert(GetTextColor(dc) == RGB(240, 240, 240));
    }
    DeleteDC(dc);
    type_line(edit, L"\babc");
    expect(edit, L"> abc");
    SendMessageW(edit, EM_SETSEL, 3, 3);
    sc_terminal_batch(t, "result", false);
    type_line(edit, L"X");
    expect(edit, L"result\r\n> aXbc");
    SendMessageW(edit, EM_SETSEL, 0, 9);
    SendMessageW(edit, WM_CLEAR, 0, 0);
    expect(edit, L"result\r\n> aXbc");
    SendMessageW(edit, WM_CHAR, 1, 1);
    type_line(edit, L"echo ok\r");
    expect(edit, L"result\r\n> echo ok\r\n> ");
    type_line(edit, L"draft");
    SendMessageW(edit, WM_KEYDOWN, VK_UP, 1);
    expect(edit, L"result\r\n> echo ok\r\n> echo ok");
    SendMessageW(edit, WM_KEYDOWN, VK_DOWN, 1);
    expect(edit, L"result\r\n> echo ok\r\n> draft");
    SendMessageW(FindWindowExW(pane, NULL, WC_BUTTON, L"Clear"), BM_CLICK, 0, 0);
    expect(edit, L"> draft");
    assert(!sc_terminal_send(t, SC_TARGET_SERIAL, "test"));
    expect(edit, L"> draft");
    sc_terminal_destroy(t);
    DestroyWindow(parent);
    return 0;
}
