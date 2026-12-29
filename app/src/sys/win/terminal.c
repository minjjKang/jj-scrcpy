#define UNICODE
#define _UNICODE
#include "terminal.h"

#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "util/str.h"

#define HISTORY_SIZE 32

struct session {
    HWND tab, log;
    const wchar_t *prompt;
    int input_start;
    bool partial;
    wchar_t *history[HISTORY_SIZE], *draft;
    int count, cursor;
    HANDLE in, out, job, process, writer;
    char line[8200];
    UINT codepage;
    char tail[4];
    int pending;
    bool cr;
};

struct sc_terminal {
    HWND pane, port, baud, connect, clear, reset;
    struct sc_fluent_theme *theme;
    struct session sessions[SC_TARGET_COUNT];
    enum sc_cmd_target active;
    char device[128];
};

static void
replace(HWND log, int first, int last, const wchar_t *text) {
    SendMessageW(log, EM_SETSEL, first, last);
    SendMessageW(log, EM_REPLACESEL, FALSE, (LPARAM) text);
}

static void
clear_output(struct session *s) {
    replace(s->log, 0, s->input_start, s->prompt);
    s->input_start = wcslen(s->prompt);
    s->partial = false;
    SendMessageW(s->log, EM_SETLIMITTEXT, s->input_start + 4095, 0);
    SendMessageW(s->log, EM_SETSEL, GetWindowTextLengthW(s->log), -1);
}

// Insert output before the live prompt. The temporary newline after an
// incomplete chunk is replaced when the next part of that line arrives.
static void
append(struct session *s, const wchar_t *text) {
    if (!*text) {
        return;
    }
    HWND log = s->log;
    DWORD first, last;
    SendMessageW(log, EM_GETSEL, (WPARAM) &first, (LPARAM) &last);
    int old = s->input_start;
    int pos = old - (int) wcslen(s->prompt);
    int cut = pos > 128 * 1024 ? pos - 96000 : 0;
    if (cut) {
        replace(log, 0, cut, L"");
        pos -= cut;
    }
    int before = GetWindowTextLengthW(log);
    SendMessageW(log, EM_SETLIMITTEXT, 160000, 0);
    replace(log, pos - (s->partial ? 2 : 0), pos, text);
    s->partial = text[wcslen(text) - 1] != '\n';
    if (s->partial) {
        SendMessageW(log, EM_REPLACESEL, FALSE, (LPARAM) L"\r\n");
    }
    s->input_start += GetWindowTextLengthW(log) - before - cut;
    SendMessageW(log, EM_SETLIMITTEXT, s->input_start + 4095, 0);
    int delta = s->input_start - old;
    int start = (int) first >= old ? (int) first + delta : MAX(0, (int) first - cut);
    int end = (int) last >= old ? (int) last + delta : MAX(0, (int) last - cut);
    SendMessageW(log, EM_SETSEL, start, end);
    if (start >= s->input_start) {
        SendMessageW(log, EM_SCROLLCARET, 0, 0);
    }
}

static int
incomplete_bytes(UINT cp, const char *buf, int len) {
    if (cp != CP_UTF8) {
        int pos = 0;
        while (pos < len) {
            pos += IsDBCSLeadByteEx(cp, buf[pos]) ? 2 : 1;
        }
        return pos - len;
    }
    int i = len - 1;
    while (i > 0 && (buf[i] & 0xc0) == 0x80) {
        --i;
    }
    unsigned char lead = buf[i];
    int need = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
    return len - i < need ? len - i : 0;
}

// Keep incomplete characters and split CRLF pairs across reads.
static void
receive(struct session *s, char *buf, int len) {
    s->pending = incomplete_bytes(s->codepage, buf, len);
    len -= s->pending;
    memcpy(s->tail, buf + len, s->pending);
    wchar_t wide[8192], lines[16385];
    int n = MultiByteToWideChar(s->codepage, 0, buf, len, wide, 8192);
    int pos = 0;
    for (int i = 0; i < n; ++i) {
        wchar_t ch = wide[i];
        if (ch == '\r' || ch == '\n') {
            if (ch == '\r' || !s->cr) {
                lines[pos++] = '\r';
                lines[pos++] = '\n';
            }
        } else if (ch) {
            lines[pos++] = ch;
        }
        s->cr = ch == '\r';
    }
    lines[pos] = 0;
    append(s, lines);
}

static void
stop(struct session *s) {
    if (s->job) {
        CloseHandle(s->job);
        if (s->process) {
            CloseHandle(s->process);
        }
    }
    if (s->writer) {
        while (WaitForSingleObject(s->writer, 10) == WAIT_TIMEOUT) {
            CancelSynchronousIo(s->writer);
        }
        CloseHandle(s->writer);
    }
    if (s->in && s->in != s->out) {
        CloseHandle(s->in);
    }
    if (s->out) {
        CloseHandle(s->out);
    }
    s->in = s->out = s->job = s->process = s->writer = NULL;
    s->pending = 0;
    s->cr = false;
}

static bool
open_shell(struct session *s, bool ps, const char *device) {
    HANDLE handles[2] = {0};
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    STARTUPINFOEXW si = {0};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    void *attrs = malloc(size);
    wchar_t *env = sc_adb_cmds_environment(device);
    bool ok = false;
    if (!attrs || !env || !InitializeProcThreadAttributeList(attrs, 1, 0, &size)) {
        goto done;
    }
    si.lpAttributeList = attrs;
    if (!CreatePipe(&handles[0], &s->in, &sa, 0)
            || !CreatePipe(&s->out, &handles[1], &sa, 0)
            || !SetHandleInformation(s->in, HANDLE_FLAG_INHERIT, 0)
            || !SetHandleInformation(s->out, HANDLE_FLAG_INHERIT, 0)
            || !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                          handles, sizeof(handles), NULL, NULL)) {
        goto done;
    }
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = handles[0];
    si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = handles[1];
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    s->job = CreateJobObjectW(NULL, NULL);
    wchar_t system[MAX_PATH], line[1024];
    UINT n = GetSystemDirectoryW(system, MAX_PATH);
    if (!n || n >= MAX_PATH || !s->job
            || !SetInformationJobObject(s->job, JobObjectExtendedLimitInformation,
                                         &limits, sizeof(limits))) {
        goto done;
    }
    swprintf(line, 1024, ps
        ? L"\"%ls\\cmd.exe\" /d /q /c chcp 65001>nul & "
          L"\"%ls\\WindowsPowerShell\\v1.0\\powershell.exe\" -NoLogo -NoProfile -NonInteractive -Command -"
        : L"\"%ls\\cmd.exe\" /d /q /k prompt $+", system, system);
    PROCESS_INFORMATION pi;
    DWORD flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT
                | EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED;
    if (CreateProcessW(NULL, line, NULL, NULL, TRUE, flags, env, NULL,
                       &si.StartupInfo, &pi)) {
        s->process = pi.hProcess;
        ok = AssignProcessToJobObject(s->job, pi.hProcess)
          && ResumeThread(pi.hThread) != (DWORD) -1;
        if (!ok) {
            TerminateProcess(pi.hProcess, 1);
        }
        CloseHandle(pi.hThread);
    }
done:
    if (si.lpAttributeList) {
        DeleteProcThreadAttributeList(si.lpAttributeList);
    }
    free(attrs);
    free(env);
    for (int i = 0; i < 2; ++i) {
        if (handles[i]) {
            CloseHandle(handles[i]);
        }
    }
    if (!ok) {
        stop(s);
    }
    return ok;
}

static void
serial_controls(struct sc_terminal *t) {
    bool opened = t->sessions[SC_TARGET_SERIAL].in != NULL;
    EnableWindow(t->port, !opened);
    EnableWindow(t->baud, !opened);
    SetWindowTextW(t->connect, opened ? L"Close" : L"Open");
}

static void
toggle_serial(struct sc_terminal *t) {
    struct session *s = &t->sessions[SC_TARGET_SERIAL];
    if (s->in) {
        stop(s);
        append(s, L"[Disconnected]\r\n");
    } else {
        wchar_t port[32] = {0}, baud[16], path[64], *end;
        GetWindowTextW(t->port, port, 32);
        GetWindowTextW(t->baud, baud, 16);
        long number = wcstol(port + 3, &end, 10);
        if (_wcsnicmp(port, L"COM", 3) || number <= 0 || *end) {
            append(s, L"[Enter a port such as COM3]\r\n");
            return;
        }
        swprintf(path, 64, L"\\\\.\\COM%ld", number);
        HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0,
                               NULL, OPEN_EXISTING, 0, NULL);
        DCB dcb = {.DCBlength = sizeof(dcb), .BaudRate = wcstoul(baud, NULL, 10),
                   .fBinary = TRUE, .ByteSize = 8, .Parity = NOPARITY,
                   .StopBits = ONESTOPBIT};
        COMMTIMEOUTS timeouts = {.ReadIntervalTimeout = MAXDWORD,
                                 .WriteTotalTimeoutConstant = 3000};
        if (h == INVALID_HANDLE_VALUE || !SetCommState(h, &dcb)
                || !SetCommTimeouts(h, &timeouts)) {
            wchar_t error[96];
            swprintf(error, 96, L"[Could not open COM%ld (error %lu)]\r\n",
                     number, GetLastError());
            append(s, error);
            if (h != INVALID_HANDLE_VALUE) {
                CloseHandle(h);
            }
            return;
        }
        s->in = s->out = h;
        append(s, L"[Connected]\r\n");
    }
    serial_controls(t);
}

static void
poll_session(struct sc_terminal *t, enum sc_cmd_target target) {
    struct session *s = &t->sessions[target];
    if (!s->out) {
        return;
    }
    if (s->writer && WaitForSingleObject(s->writer, 0) == WAIT_OBJECT_0) {
        DWORD result;
        if (!GetExitCodeThread(s->writer, &result) || result) {
            append(s, L"[Write failed]\r\n");
        }
        CloseHandle(s->writer);
        s->writer = NULL;
    }
    DWORD count, available = 0;
    bool serial = target == SC_TARGET_SERIAL;
    bool ok = serial || PeekNamedPipe(s->out, NULL, 0, NULL, &available, NULL);
    // A synchronous serial write owns the handle until it completes.
    if (serial && s->writer) {
        return;
    }
    if (ok && (serial || available)) {
        char buf[8192];
        memcpy(buf, s->tail, s->pending);
        ok = ReadFile(s->out, buf + s->pending, sizeof(buf) - s->pending,
                      &count, NULL);
        if (ok && count) {
            receive(s, buf, count + s->pending);
        }
    }
    if (!ok || (!serial && !available
            && WaitForSingleObject(s->process, 0) == WAIT_OBJECT_0)) {
        stop(s);
        append(s, L"\r\n[Session closed]\r\n");
        if (serial) {
            serial_controls(t);
        }
    }
}

static DWORD WINAPI
write_line(void *arg) {
    struct session *s = arg;
    DWORD len = strlen(s->line), written;
    return !WriteFile(s->in, s->line, len, &written, NULL) || written != len;
}

static void
select_tab(struct sc_terminal *t, enum sc_cmd_target target) {
    t->active = target;
    for (int i = 0; i < SC_TARGET_COUNT; ++i) {
        struct session *s = &t->sessions[i];
        bool active = i == (int) target;
        InvalidateRect(s->tab, NULL, FALSE);
        ShowWindow(s->log, active ? SW_SHOW : SW_HIDE);
    }
    int show = target == SC_TARGET_SERIAL ? SW_SHOW : SW_HIDE;
    ShowWindow(t->port, show);
    ShowWindow(t->baud, show);
    ShowWindow(t->connect, show);
    ShowWindow(t->reset, show ? SW_HIDE : SW_SHOW);
    RECT r;
    GetClientRect(t->pane, &r);
    int row = MulDiv(30, t->theme->dpi, 96);
    int top = row * (show ? 2 : 1);
    MoveWindow(t->sessions[target].log, 0, top, r.right,
               MAX(1, r.bottom - top), TRUE);
}

void
sc_terminal_layout(struct sc_terminal *t, int y, int width, int height) {
    if (!t) {
        return;
    }
    ShowWindow(t->pane, height ? SW_SHOW : SW_HIDE);
    if (!height) {
        return;
    }
    MoveWindow(t->pane, 0, y, width, height, TRUE);
    int row = MulDiv(30, t->theme->dpi, 96);
    int unit = MIN(width / 12, row);
    for (HWND h = GetWindow(t->pane, GW_CHILD); h; h = GetWindow(h, GW_HWNDNEXT)) {
        SendMessageW(h, WM_SETFONT, (WPARAM) t->theme->body, FALSE);
    }
    int x = 0;
    for (int i = 0; i < SC_TARGET_COUNT; ++i) {
        struct session *s = &t->sessions[i];
        int w = i == SC_TARGET_POWERSHELL ? 4 * unit : 2 * unit;
        MoveWindow(s->tab, x, 0, w, row, TRUE);
        x += w;
        SendMessageW(s->log, WM_SETFONT, (WPARAM) t->theme->mono, TRUE);
    }
    MoveWindow(t->clear, width - 2 * unit, 0, 2 * unit, row, TRUE);
    MoveWindow(t->reset, width - 4 * unit, 0, 2 * unit, row, TRUE);
    MoveWindow(t->port, 0, row, 3 * unit, row * 7, TRUE);
    MoveWindow(t->baud, 3 * unit, row, 4 * unit, row * 7, TRUE);
    MoveWindow(t->connect, 7 * unit, row, 3 * unit, row, TRUE);
    select_tab(t, t->active);
}

static void
echo_command(struct session *s, const char *text) {
    wchar_t *wide = sc_str_to_wchars(text);
    if (!wide) {
        return;
    }
    wchar_t line[8224];
    wcscpy(line, s->prompt);
    wchar_t *dst = line + wcslen(line);
    for (const wchar_t *p = wide; *p; ++p) {
        if (*p == '\n' && (p == wide || p[-1] != '\r')) {
            *dst++ = '\r';
        }
        *dst++ = *p;
    }
    wcscpy(dst, L"\r\n");
    append(s, line);
    free(wide);
}

void
sc_terminal_batch(struct sc_terminal *t, const char *text, bool start) {
    struct session *s = &t->sessions[SC_TARGET_CMD];
    if (start) {
        select_tab(t, SC_TARGET_CMD);
        echo_command(s, text);
    } else {
        wchar_t *wide = sc_str_to_wchars(text);
        if (wide) {
            append(s, wide);
            append(s, L"\r\n");
            free(wide);
        }
    }
}

bool
sc_terminal_send(struct sc_terminal *t, enum sc_cmd_target target,
                 const char *command) {
    select_tab(t, target);
    struct session *s = &t->sessions[target];
    poll_session(t, target);
    if (s->writer) {
        append(s, L"[Write in progress, try again]\r\n");
        return false;
    }
    if (strlen(command) > 4095) {
        append(s, L"[Command exceeds 4095 bytes]\r\n");
        return false;
    }
    bool ps = target == SC_TARGET_POWERSHELL;
    if (!s->in) {
        if (target == SC_TARGET_SERIAL) {
            append(s, L"[Open a COM port first]\r\n");
            return false;
        }
        if (!open_shell(s, ps, t->device)) {
            append(s, L"[Could not start shell]\r\n");
            return false;
        }
    }
    if (s->codepage != CP_UTF8) {
        wchar_t *wide = sc_str_to_wchars(command);
        BOOL lossy = FALSE;
        int count = wide ? WideCharToMultiByte(s->codepage, WC_NO_BEST_FIT_CHARS,
            wide, -1, s->line, sizeof(s->line) - 2, NULL, &lossy) : 0;
        free(wide);
        if (!count || lossy) {
            append(s, L"[CMD cannot encode this text. Try PowerShell.]\r\n");
            return false;
        }
        strcpy(s->line + count - 1, "\r\n");
    } else {
        char *dst = s->line;
        for (const char *p = command; *p; ++p) {
            if (*p == '\n' && (p == command || p[-1] != '\r')) {
                *dst++ = '\r';
            }
            *dst++ = *p;
        }
        strcpy(dst, ps && strchr(command, '\n') ? "\r\n\r\n" : "\r\n");
    }
    s->writer = CreateThread(NULL, 0, write_line, s, 0, NULL);
    if (!s->writer) {
        append(s, L"[Could not start write]\r\n");
        return false;
    }
    echo_command(s, command);
    return true;
}

static wchar_t *
current_line(struct session *s) {
    int len = GetWindowTextLengthW(s->log);
    if (len < s->input_start) {
        return NULL;
    }
    wchar_t *text = malloc((len + 1) * sizeof(*text));
    if (text) {
        GetWindowTextW(s->log, text, len + 1);
        memmove(text, text + s->input_start,
                (len - s->input_start + 1) * sizeof(*text));
    }
    return text;
}

static void
recall(struct session *s, int step) {
    int next = s->cursor + step;
    if (next < 0 || next > s->count) {
        return;
    }
    if (s->cursor == s->count) {
        wchar_t *draft = current_line(s);
        if (!draft) {
            return;
        }
        free(s->draft);
        s->draft = draft;
    }
    s->cursor = next;
    replace(s->log, s->input_start, -1,
            next == s->count ? s->draft : s->history[next]);
    SendMessageW(s->log, EM_SCROLLCARET, 0, 0);
}

static void
submit(struct sc_terminal *t, enum sc_cmd_target target) {
    struct session *s = &t->sessions[target];
    wchar_t *text = current_line(s);
    if (!text) {
        return;
    }
    char *line = sc_str_from_wchars(text);
    if (line && sc_terminal_send(t, target, line)) {
        replace(s->log, s->input_start, -1, L"");
        if (*text && (!s->count || wcscmp(text, s->history[s->count - 1]))) {
            if (s->count == HISTORY_SIZE) {
                free(s->history[0]);
                --s->count;
                memmove(s->history, s->history + 1,
                        s->count * sizeof(*s->history));
            }
            s->history[s->count++] = text;
            text = NULL;
        }
        s->cursor = s->count;
        free(s->draft);
        s->draft = NULL;
    }
    free(line);
    free(text);
}

static LRESULT CALLBACK
input_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    struct sc_terminal *t = (void *) data;
    struct session *s = &t->sessions[id];
    if (msg == WM_UNDO || msg == EM_UNDO) {
        return 0;
    }
    if (msg == WM_CHAR && wp == '\r') {
        submit(t, id);
        return 0;
    }
    if (msg == WM_KEYDOWN && (wp == VK_UP || wp == VK_DOWN)
            && GetKeyState(VK_SHIFT) >= 0 && GetKeyState(VK_CONTROL) >= 0) {
        recall(s, wp == VK_UP ? -1 : 1);
        return 0;
    }
    // Allow selection and copying anywhere, but only edit the draft.
    if (msg == WM_KEYDOWN || msg == WM_CHAR || msg == WM_PASTE
            || msg == WM_CUT || msg == WM_CLEAR || msg == WM_IME_STARTCOMPOSITION
            || msg == WM_IME_CHAR) {
        DWORD first, last;
        SendMessageW(hwnd, EM_GETSEL, (WPARAM) &first, (LPARAM) &last);
        int start = s->input_start;
        if (msg == WM_KEYDOWN && wp == VK_HOME && GetKeyState(VK_CONTROL) >= 0) {
            SendMessageW(hwnd, EM_SETSEL, start,
                         GetKeyState(VK_SHIFT) < 0 ? MAX(start, (int) last) : start);
            return 0;
        }
        if (msg == WM_KEYDOWN && wp == VK_LEFT && first == last
                && (int) first <= start && GetKeyState(VK_SHIFT) >= 0) {
            return 0;
        }
        if (msg == WM_CHAR && wp == 1) {
            SendMessageW(hwnd, EM_SETSEL, start, -1);
            return 0;
        }
        if (msg == WM_CHAR && (wp == 26 || wp == 127)) {
            return 0;
        }
        bool back = (msg == WM_CHAR || msg == WM_KEYDOWN) && wp == VK_BACK;
        bool remove = back || msg == WM_CUT || msg == WM_CLEAR
                   || (msg == WM_CHAR && wp == 24)
                   || (msg == WM_KEYDOWN && wp == VK_DELETE);
        if (remove && ((int) first < start
                || (back && first == last && (int) first == start))) {
            return 0;
        }
        bool insert = msg == WM_PASTE || msg == WM_IME_STARTCOMPOSITION
                   || msg == WM_IME_CHAR
                   || (msg == WM_CHAR && (wp >= 32 || wp == 22 || wp == '\t'));
        if (insert && (int) first < start) {
            SendMessageW(hwnd, EM_SETSEL, GetWindowTextLengthW(hwnd), -1);
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK
pane_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    (void) id;
    struct sc_terminal *t = (void *) data;
    const struct sc_fluent_colors *c = &t->theme->colors;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        FillRect(dc, &ps.rcPaint, sc_fluent_brush(dc, c->background));
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_DRAWITEM) {
        const DRAWITEMSTRUCT *di = (void *) lp;
        HWND button = di->hwndItem;
        bool selected = button == t->sessions[t->active].tab;
        COLORREF bg = (di->itemState & ODS_SELECTED) ? c->pressed
                    : selected ? c->selected : c->background;
        RECT r = di->rcItem;
        HDC dc = di->hDC;
        FillRect(dc, &r, sc_fluent_brush(dc, bg));
        wchar_t label[32];
        GetWindowTextW(button, label, 32);
        sc_fluent_text(dc, t->theme->body, c->text,
                       r, label, DT_CENTER);
        if (selected) {
            r.top = r.bottom - MulDiv(2, t->theme->dpi, 96);
            FillRect(dc, &r, sc_fluent_brush(dc, c->accent));
        }
        return TRUE;
    }
    if (msg == WM_TIMER) {
        for (int i = 0; i < SC_TARGET_COUNT; ++i) {
            poll_session(t, i);
        }
        return 0;
    }
    if (msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORSTATIC
            || msg == WM_CTLCOLORLISTBOX) {
        for (int i = 0; i < SC_TARGET_COUNT; ++i) {
            if ((HWND) lp == t->sessions[i].log) {
                SetTextColor((HDC) wp, RGB(240, 240, 240));
                SetBkColor((HDC) wp, RGB(0, 0, 0));
                return (LRESULT) GetStockObject(BLACK_BRUSH);
            }
        }
        SetTextColor((HDC) wp, c->text);
        SetBkColor((HDC) wp, c->surface);
        return (LRESULT) sc_fluent_brush((HDC) wp, c->surface);
    }
    if (msg == WM_COMMAND && HIWORD(wp) == BN_CLICKED) {
        HWND control = (HWND) lp;
        for (int i = 0; i < SC_TARGET_COUNT; ++i) {
            if (control == t->sessions[i].tab) {
                select_tab(t, i);
                SetFocus(t->sessions[i].log);
                return 0;
            }
        }
        struct session *s = &t->sessions[t->active];
        if (control == t->reset) {
            stop(s);
            append(s, L"[Shell reset]\r\n");
        } else if (control == t->clear) {
            clear_output(s);
        } else if (control == t->connect) {
            toggle_serial(t);
        }
        SetFocus(s->log);
        return 0;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

static HWND
child(struct sc_terminal *t, const wchar_t *cls, const wchar_t *label, DWORD style) {
    HWND h = CreateWindowExW(0, cls, label, WS_CHILD | WS_VISIBLE | style,
                              0, 0, 1, 1, t->pane, NULL, GetModuleHandleW(NULL), NULL);
    SendMessageW(h, WM_SETFONT, (WPARAM) t->theme->body, FALSE);
    return h;
}

struct sc_terminal *
sc_terminal_create(HWND parent, struct sc_fluent_theme *theme) {
    struct sc_terminal *t = calloc(1, sizeof(*t));
    if (!t) {
        return NULL;
    }
    t->theme = theme;
    t->pane = CreateWindowExW(0, WC_STATIC, NULL, WS_CHILD | WS_CLIPCHILDREN,
                              0, 0, 1, 1, parent, NULL, GetModuleHandleW(NULL), NULL);
    if (!t->pane || !SetWindowSubclass(t->pane, pane_proc, 1, (DWORD_PTR) t)) {
        goto fail;
    }
    const wchar_t *prompts[] = {L"> ", L"PS> ", L"Serial> "};
    const wchar_t *names[] = {L"CMD", L"PowerShell", L"Serial"};
    for (int i = 0; i < SC_TARGET_COUNT; ++i) {
        struct session *s = &t->sessions[i];
        // Redirected cmd.exe can exit on multibyte UTF-8 input (chcp 65001).
        s->codepage = i == SC_TARGET_CMD ? GetOEMCP() : CP_UTF8;
        s->tab = child(t, WC_BUTTON, names[i], BS_OWNERDRAW);
        s->prompt = prompts[i];
        s->log = child(t, WC_EDIT, s->prompt, WS_VSCROLL | ES_MULTILINE
                                            | ES_AUTOVSCROLL | ES_WANTRETURN);
        if (!s->tab || !s->log
                || !SetWindowSubclass(s->log, input_proc, i, (DWORD_PTR) t)) {
            goto fail;
        }
        s->input_start = wcslen(s->prompt);
        SendMessageW(s->log, EM_SETSEL, s->input_start, -1);
        SendMessageW(s->log, EM_SETLIMITTEXT, s->input_start + 4095, 0);
        SendMessageW(s->log, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                     MAKELPARAM(8, 8));
    }
    t->reset = child(t, WC_BUTTON, L"Reset", BS_OWNERDRAW);
    t->clear = child(t, WC_BUTTON, L"Clear", BS_OWNERDRAW);
    t->connect = child(t, WC_BUTTON, L"Open", BS_OWNERDRAW);
    t->port = child(t, WC_COMBOBOX, NULL, CBS_DROPDOWN | CBS_AUTOHSCROLL);
    t->baud = child(t, WC_COMBOBOX, NULL, CBS_DROPDOWNLIST);
    if (!t->reset || !t->clear || !t->connect || !t->port || !t->baud
            || !SetTimer(t->pane, 1, 50, NULL)) {
        goto fail;
    }
    wchar_t port[16], path[512];
    for (int i = 1; i <= 256; ++i) {
        swprintf(port, 16, L"COM%d", i);
        if (QueryDosDeviceW(port, path, 512)) {
            SendMessageW(t->port, CB_ADDSTRING, 0, (LPARAM) port);
        }
    }
    if (SendMessageW(t->port, CB_SETCURSEL, 0, 0) == CB_ERR) {
        SetWindowTextW(t->port, L"COM1");
    }
    const wchar_t *rates[] = {L"115200", L"9600", L"19200", L"38400", L"57600",
                              L"230400", L"460800", L"921600"};
    for (size_t i = 0; i < ARRAY_LEN(rates); ++i) {
        SendMessageW(t->baud, CB_ADDSTRING, 0, (LPARAM) rates[i]);
    }
    SendMessageW(t->baud, CB_SETCURSEL, 0, 0);
    return t;
fail:
    sc_terminal_destroy(t);
    return NULL;
}

void
sc_terminal_device(struct sc_terminal *t, const char *device) {
    if (strcmp(t->device, device)) {
        snprintf(t->device, sizeof(t->device), "%s", device);
        for (int i = 0; i < SC_TARGET_SERIAL; ++i) {
            struct session *s = &t->sessions[i];
            if (s->in) {
                stop(s);
                append(s, L"[Device changed, shell reset]\r\n");
            }
        }
    }
}

void
sc_terminal_destroy(struct sc_terminal *t) {
    if (t) {
        for (int i = 0; i < SC_TARGET_COUNT; ++i) {
            struct session *s = &t->sessions[i];
            stop(s);
            free(s->draft);
            for (int j = 0; j < s->count; ++j) {
                free(s->history[j]);
            }
        }
        if (t->pane) {
            DestroyWindow(t->pane);
        }
        free(t);
    }
}
