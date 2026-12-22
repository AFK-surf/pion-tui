#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ESC "\033"
#define ENTER_BASE ESC "[?25l" ESC "[?1004h"
#define PASTE_ON ESC "[?2004h"
#define MOUSE_ON ESC "[?1000h" ESC "[?1006h"
#define MOUSE_OFF ESC "[?1006l" ESC "[?1000l"
#define RESET_MODES "\030" ESC "]8;;" ESC "\\" ESC "[?2026l" ESC "[0m" ESC "[?1006l" ESC "[?1000l" ESC "[?1004l"
#define RESET_END ESC "[?2004l"
#define RESET_ALT ESC "[?1049l"
#define SHOW_CURSOR ESC "[?25h"
#define KITTY_PUSH ESC "[>1u"
#define KITTY_POP ESC "[<u"
#define GRAPHEME_ON ESC "[?2027h"
#define GRAPHEME_OFF ESC "[?2027l"

enum { EV_INPUT = 1, EV_RESIZE = 2, EV_CORE = 4 };
enum { CLOSED, RAW, SCREEN, EDITOR };
static int phase, inline_mode, mouse_enabled, paste_enabled;
static int kitty, grapheme, kitty_active, grapheme_active;
static char clear_inline[40];
static HANDLE con_in, con_out, wake_event;
static int own_in, own_out, wake_token = -1;
static DWORD saved_in, saved_out, raw_in, raw_out;
static UINT saved_in_cp, saved_out_cp;
// The foreground loop owns the terminal. Console control callbacks run on
// another thread, so serialize screen transitions with emergency cleanup.
static SRWLOCK transition = SRWLOCK_INIT;
static unsigned char read_buffer[4096];
static unsigned char *pending;
static size_t first, end, capacity;
static WCHAR high;
static int resized;

int tui_tty_write(const char *s, int n) {
    if (n < 0 || !con_out) return -1;
    while (n) {
        DWORD count;
        if (!WriteFile(con_out, s, (DWORD)n, &count, NULL) || !count) return -1;
        s += count;
        n -= (int)count;
    }
    return 0;
}

static int emit(const char *s) { return tui_tty_write(s, (int)strlen(s)); }

static int enter_screen(void) {
    if ((!inline_mode && emit(ESC "[?1049h")) || emit(ENTER_BASE) ||
        (paste_enabled && emit(PASTE_ON)) || (mouse_enabled && emit(MOUSE_ON)))
        return -1;
    if (kitty) {
        if (emit(KITTY_PUSH)) return -1;
        kitty_active = 1;
    }
    if (grapheme) {
        if (emit(GRAPHEME_ON)) return -1;
        grapheme_active = 1;
    }
    return 0;
}

static int reset_terminal(int temporary) {
    int rc = 0;
    if (phase == SCREEN) {
        rc |= emit(RESET_MODES);
        if (kitty_active) rc |= emit(KITTY_POP);
        if (grapheme_active) rc |= emit(GRAPHEME_OFF);
        rc |= emit(RESET_END);
        rc |= emit(!inline_mode ? RESET_ALT :
                   temporary && clear_inline[0] ? clear_inline : ESC "[9999;1H\r\n");
        rc |= emit(SHOW_CURSOR);
        kitty_active = grapheme_active = 0;
    }
    if (!SetConsoleMode(con_in, saved_in)) rc = -1;
    if (!SetConsoleMode(con_out, saved_out)) rc = -1;
    if (!SetConsoleCP(saved_in_cp)) rc = -1;
    if (!SetConsoleOutputCP(saved_out_cp)) rc = -1;
    return rc;
}

static BOOL WINAPI console_control(DWORD type) {
    AcquireSRWLockExclusive(&transition);
    int editor = phase == EDITOR && (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT);
    if (phase == RAW || phase == SCREEN) {
        (void)reset_terminal(0);
        phase = EDITOR;
    }
    ReleaseSRWLockExclusive(&transition);
    // The editor receives its own Ctrl+C. Otherwise continue the normal
    // termination chain without closing handles under the waiting thread.
    return editor ? TRUE : FALSE;
}

static void close_handles(void) {
    if (own_in) CloseHandle(con_in);
    if (own_out) CloseHandle(con_out);
    if (wake_event) CloseHandle(wake_event);
    own_in = own_out = 0;
    con_in = con_out = wake_event = NULL;
    wake_token = -1;
}

void tui_tty_restore(void) {
    AcquireSRWLockExclusive(&transition);
    if (phase != CLOSED) {
        SetConsoleCtrlHandler(console_control, FALSE);
        (void)reset_terminal(0);
        phase = CLOSED;
        close_handles();
        free(pending);
        pending = NULL;
        first = end = capacity = 0;
        high = 0;
        resized = 0;
    }
    ReleaseSRWLockExclusive(&transition);
}

static HANDLE console_handle(const WCHAR *name, DWORD fallback, DWORD *mode, int *owned) {
    HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        if (GetConsoleMode(h, mode)) {
            *owned = 1;
            return h;
        }
        CloseHandle(h);
    }
    h = GetStdHandle(fallback);
    return GetConsoleMode(h, mode) ? h : NULL;
}

static int set_raw(void) {
    if (!SetConsoleCP(CP_UTF8) || !SetConsoleOutputCP(CP_UTF8) ||
        !SetConsoleMode(con_out, raw_out)) return -1;
    if (!SetConsoleMode(con_in, raw_in)) {
        raw_in &= ~ENABLE_VIRTUAL_TERMINAL_INPUT;
        if (!SetConsoleMode(con_in, raw_in)) return -1;
    }
    return 0;
}

int tui_tty_open(void) {
    static int registered;
    int rc = -1;
    AcquireSRWLockExclusive(&transition);
    if (phase != CLOSED) goto done;
    con_in = console_handle(L"CONIN$", STD_INPUT_HANDLE, &saved_in, &own_in);
    con_out = console_handle(L"CONOUT$", STD_OUTPUT_HANDLE, &saved_out, &own_out);
    saved_in_cp = GetConsoleCP();
    saved_out_cp = GetConsoleOutputCP();
    if (!con_in || !con_out || !saved_in_cp || !saved_out_cp) goto fail;
    wake_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!wake_event) goto fail;
    if (!registered) {
        if (atexit(tui_tty_restore)) goto fail;
        registered = 1;
    }
    raw_in = (saved_in & ~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT | ENABLE_PROCESSED_INPUT |
                           ENABLE_QUICK_EDIT_MODE)) |
             ENABLE_WINDOW_INPUT | ENABLE_VIRTUAL_TERMINAL_INPUT | ENABLE_EXTENDED_FLAGS;
    raw_out = saved_out | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING |
              DISABLE_NEWLINE_AUTO_RETURN;
    if (!SetConsoleCtrlHandler(console_control, TRUE)) goto fail;
    if (set_raw()) {
        (void)reset_terminal(0);
        SetConsoleCtrlHandler(console_control, FALSE);
        goto fail;
    }
    wake_token = 1;
    phase = RAW;
    clear_inline[0] = 0;
    mouse_enabled = paste_enabled = 1;
    rc = 0;
    goto done;
fail:
    close_handles();
done:
    ReleaseSRWLockExclusive(&transition);
    return rc;
}

int tui_tty_activate_mode(int enable_kitty, int enable_grapheme, int inline_requested) {
    int rc = -1;
    AcquireSRWLockExclusive(&transition);
    if (phase == RAW) {
        inline_mode = inline_requested != 0;
        kitty = enable_kitty != 0;
        grapheme = enable_grapheme != 0;
        phase = SCREEN;
        rc = enter_screen();
    }
    ReleaseSRWLockExclusive(&transition);
    return rc;
}

int tui_tty_activate(int enable_kitty, int enable_grapheme) {
    return tui_tty_activate_mode(enable_kitty, enable_grapheme, 0);
}

int tui_tty_set_mouse(int enabled) {
    int rc = 0, want = enabled != 0;
    AcquireSRWLockExclusive(&transition);
    if (mouse_enabled != want) {
        mouse_enabled = want;
        if (phase == SCREEN) rc = emit(want ? MOUSE_ON : MOUSE_OFF);
    }
    ReleaseSRWLockExclusive(&transition);
    return rc;
}

void tui_tty_paste(int enabled) { paste_enabled = enabled != 0; }

void tui_tty_inline_origin(int offset) {
    int row = offset >= 0 && offset < 65535 ? offset + 1 : 1;
    AcquireSRWLockExclusive(&transition);
    snprintf(clear_inline, sizeof clear_inline, ESC "[%d;1H" ESC "[0J", row);
    ReleaseSRWLockExclusive(&transition);
}

int tui_tty_leave(void) {
    int rc = -1;
    AcquireSRWLockExclusive(&transition);
    if (phase == SCREEN) {
        rc = reset_terminal(1);
        phase = EDITOR;
    }
    ReleaseSRWLockExclusive(&transition);
    return rc;
}

int tui_tty_reenter(void) {
    int rc = -1;
    AcquireSRWLockExclusive(&transition);
    if (phase == EDITOR) {
        if (set_raw()) {
            (void)reset_terminal(0);
        } else {
            phase = SCREEN;
            rc = enter_screen();
        }
    }
    ReleaseSRWLockExclusive(&transition);
    return rc;
}

int tui_tty_suspend(void) { return 0; }
int tui_tty_suspended(void) { return 0; }
int64_t tui_tty_now(void) { return (int64_t)GetTickCount64(); }
int tui_tty_core_wake_fd(void) { return wake_token; }

int tui_tty_wake(int fd) {
    return fd >= 0 && fd == wake_token && wake_event && SetEvent(wake_event) ? 0 : -1;
}

int tui_tty_size(void) {
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (!GetConsoleScreenBufferInfo(con_out, &info)) return 0;
    int cols = info.srWindow.Right - info.srWindow.Left + 1;
    int rows = info.srWindow.Bottom - info.srWindow.Top + 1;
    if (cols <= 0 || rows <= 0) return 0;
    return (int)(((uint32_t)rows << 16) | (uint32_t)cols);
}

int tui_tty_color_hint(void) {
    const char *term = getenv("TERM"), *color = getenv("COLORTERM");
    if (getenv("WT_SESSION") || (color && (!strcmp(color, "truecolor") || !strcmp(color, "24bit"))) ||
        (term && (strstr(term, "truecolor") || strstr(term, "direct") || strstr(term, "24bit"))))
        return 3;
    return term && strstr(term, "256color") ? 2 : 3;
}

// Console key records contain UTF-16 code units. A pair can straddle
// separate waits, and a repeated character can span several public reads.
static int append_key(WCHAR unit, WORD repeat) {
    WCHAR units[2];
    int count = 0;
    if (high) {
        units[count++] = high;
        high = 0;
    }
    if (unit >= 0xd800 && unit <= 0xdbff) {
        high = unit;
        if (!count) return 0;
    } else {
        units[count++] = unit;
    }
    char bytes[8];
    int n = WideCharToMultiByte(CP_UTF8, 0, units, count, bytes, sizeof bytes, NULL, NULL);
    if (!n) return -1;
    if (!repeat) repeat = 1;
    size_t needed = end + (size_t)n * repeat;
    if (needed > capacity) {
        size_t size = needed < 4096 ? 4096 : needed * 2;
        unsigned char *next = realloc(pending, size);
        if (!next) return -1;
        pending = next;
        capacity = size;
    }
    for (unsigned i = 0; i < repeat; ++i) {
        memcpy(pending + end, bytes, (size_t)n);
        end += (size_t)n;
    }
    return 0;
}

static int carries_text(const KEY_EVENT_RECORD *key) {
    if (!key->bKeyDown) return 0;
    if (key->uChar.UnicodeChar) return 1;
    // Ctrl+Space and Ctrl+@ type NUL. AltGr also reports Ctrl, and its dead
    // keys carry no character, so a key held with Alt is not one of them.
    DWORD state = key->dwControlKeyState;
    return (state & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) &&
           !(state & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED)) &&
           (key->wVirtualKeyCode == VK_SPACE || key->wVirtualKeyCode == '2');
}

static int drain_console(void) {
    INPUT_RECORD records[32];
    // Bound work under a continuous paste. Unread records keep the handle
    // signalled, and the next drain only starts once pending is consumed.
    while (end < sizeof read_buffer) {
        DWORD n;
        if (!PeekConsoleInputW(con_in, records, 32, &n)) return -1;
        if (!n) break;
        if (!ReadConsoleInputW(con_in, records, n, &n)) return -1;
        if (!n) break;
        for (DWORD i = 0; i < n; ++i) {
            if (records[i].EventType == WINDOW_BUFFER_SIZE_EVENT) resized = 1;
            if (records[i].EventType != KEY_EVENT) continue;
            KEY_EVENT_RECORD *key = &records[i].Event.KeyEvent;
            if (carries_text(key) &&
                append_key(key->uChar.UnicodeChar, key->wRepeatCount)) return -1;
        }
    }
    return 0;
}

int tui_tty_wait_fds(int64_t deadline, int ext_core_fd, int aux_fd) {
    // POSIX descriptors are not waitable Windows objects. Windows callers
    // use the built-in wake token and the foreground console only.
    (void)ext_core_fd;
    (void)aux_fd;
    HANDLE handles[] = {con_in, wake_event};
    if (!con_in || !wake_event) return -1;
    for (;;) {
        int events = 0;
        if (first == end && !resized) {
            DWORD timeout = INFINITE;
            if (deadline >= 0) {
                int64_t left = deadline - tui_tty_now();
                timeout = left <= 0 ? 0 : left >= INFINITE ? INFINITE - 1 : (DWORD)left;
            }
            DWORD ready = WaitForMultipleObjects(2, handles, FALSE, timeout);
            if (ready == WAIT_TIMEOUT) {
                if (deadline >= 0 && tui_tty_now() < deadline) continue;
                return 0;
            }
            if (ready == WAIT_OBJECT_0) {
                if (drain_console()) return -1;
            } else if (ready != WAIT_OBJECT_0 + 1) {
                return -1;
            }
        }
        if (first < end) events |= EV_INPUT;
        if (resized) {
            events |= EV_RESIZE;
            resized = 0;
        }
        DWORD wake = WaitForSingleObject(wake_event, 0);
        if (wake == WAIT_FAILED) return -1;
        if (wake == WAIT_OBJECT_0) {
            if (!ResetEvent(wake_event)) return -1;
            events |= EV_CORE;
        }
        if (events || (deadline >= 0 && tui_tty_now() >= deadline)) return events;
    }
}

int tui_tty_wait(int64_t deadline) { return tui_tty_wait_fds(deadline, -1, -1); }
const unsigned char *tui_tty_read_buffer(void) { return read_buffer; }

int tui_tty_read(void) {
    if (first == end && drain_console()) return -1;
    size_t n = end - first;
    if (!n) return 0;
    if (n > sizeof read_buffer) n = sizeof read_buffer;
    memcpy(read_buffer, pending + first, n);
    first += n;
    if (first == end) first = end = 0;
    return (int)n;
}
