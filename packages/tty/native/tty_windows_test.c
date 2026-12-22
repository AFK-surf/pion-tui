// Use a private console so tests never change the invoking terminal.
#include "tty_windows.c"

static void check_value(const char *what, int line, long long got, long long expected) {
    if (got == expected) return;
    fprintf(stderr, "line %d: %s got=%lld expected=%lld error=%lu\n",
            line, what, got, expected, (unsigned long)GetLastError());
    exit(1);
}
#define CHECK(expr, expected) check_value(#expr, __LINE__, (expr), (expected))

static void hex(const char *label, const unsigned char *data, int n) {
    fprintf(stderr, "%s=%d bytes:", label, n);
    for (int i = 0; i < n && i < 32; ++i) fprintf(stderr, " %02x", (unsigned)data[i]);
    fputc('\n', stderr);
}

static void check_read(const char *name, const char *expected, int size) {
    int n = tui_tty_read();
    fprintf(stderr, "%s: ", name);
    hex("got", tui_tty_read_buffer(), n);
    hex("expected", (const unsigned char *)expected, size);
    CHECK(n, size);
    CHECK(memcmp(tui_tty_read_buffer(), expected, (size_t)size), 0);
}

static void inject(WORD type, WCHAR unit, WORD repeat) {
    INPUT_RECORD record = {0};
    record.EventType = type;
    if (type == KEY_EVENT) {
        record.Event.KeyEvent.bKeyDown = TRUE;
        record.Event.KeyEvent.uChar.UnicodeChar = unit;
        record.Event.KeyEvent.wRepeatCount = repeat;
    }
    DWORD n;
    CHECK(WriteConsoleInputW(con_in, &record, 1, &n), TRUE);
    CHECK(n, 1);
}

static void inject_zero_key(BOOL down, WORD vk, DWORD state) {
    INPUT_RECORD record = {0};
    record.EventType = KEY_EVENT;
    record.Event.KeyEvent.bKeyDown = down;
    record.Event.KeyEvent.wRepeatCount = 1;
    record.Event.KeyEvent.wVirtualKeyCode = vk;
    record.Event.KeyEvent.dwControlKeyState = state;
    DWORD n;
    CHECK(WriteConsoleInputW(con_in, &record, 1, &n), TRUE);
    CHECK(n, 1);
}

static void trace_queue(void) {
    INPUT_RECORD records[16];
    DWORD n;
    CHECK(PeekConsoleInputW(con_in, records, 16, &n), TRUE);
    for (DWORD i = 0; i < n; ++i) {
        fprintf(stderr, "record type=%u", (unsigned)records[i].EventType);
        if (records[i].EventType == KEY_EVENT) {
            KEY_EVENT_RECORD *key = &records[i].Event.KeyEvent;
            fprintf(stderr, " down=%d unit=%04x repeat=%u vk=%02x state=%lx", (int)key->bKeyDown,
                    (unsigned)key->uChar.UnicodeChar, (unsigned)key->wRepeatCount,
                    (unsigned)key->wVirtualKeyCode, (unsigned long)key->dwControlKeyState);
        }
        fputc('\n', stderr);
    }
}

static void check_zero_keys(void) {
    static const struct {
        const char *name;
        BOOL down;
        WORD vk;
        DWORD state;
        int size;
    } keys[] = {
        {"left Ctrl+Space", TRUE, VK_SPACE, LEFT_CTRL_PRESSED, 1},
        {"right Ctrl+Space", TRUE, VK_SPACE, RIGHT_CTRL_PRESSED, 1},
        {"left Ctrl+@", TRUE, '2', LEFT_CTRL_PRESSED | SHIFT_PRESSED, 1},
        {"right Ctrl+@", TRUE, '2', RIGHT_CTRL_PRESSED | SHIFT_PRESSED, 1},
        {"Ctrl+Space release", FALSE, VK_SPACE, LEFT_CTRL_PRESSED, 0},
        {"Ctrl+@ release", FALSE, '2', LEFT_CTRL_PRESSED | SHIFT_PRESSED, 0},
        {"Space without Ctrl", TRUE, VK_SPACE, 0, 0},
        {"Shift+2 without Ctrl", TRUE, '2', SHIFT_PRESSED, 0},
        {"Ctrl alone", TRUE, VK_CONTROL, LEFT_CTRL_PRESSED, 0},
        {"Ctrl+dead key", TRUE, VK_OEM_6, LEFT_CTRL_PRESSED, 0},
        {"AltGr+2 dead key", TRUE, '2', LEFT_CTRL_PRESSED | RIGHT_ALT_PRESSED, 0},
    };
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; ++i) {
        inject_zero_key(keys[i].down, keys[i].vk, keys[i].state);
        check_read(keys[i].name, "", keys[i].size);
    }
}

int main(void) {
    static const char text[] = "\xf0\x9f\x98\x80\xe4\xb8\xad\xe4\xb8\xad";
    FreeConsole();
    CHECK(AllocConsole(), TRUE);
    CHECK(tui_tty_wake(-1), -1);
    CHECK(tui_tty_core_wake_fd(), -1);
    CHECK(tui_tty_open(), 0);
    CHECK(tui_tty_open(), -1);
    CHECK(tui_tty_size() != 0, 1);
    CHECK(tui_tty_activate(1, 1), 0);
    CHECK(tui_tty_leave(), 0);
    CHECK(tui_tty_leave(), -1);
    DWORD mode;
    CHECK(GetConsoleMode(con_in, &mode), TRUE);
    CHECK(mode, saved_in);
    CHECK(GetConsoleMode(con_out, &mode), TRUE);
    CHECK(mode, saved_out);
    CHECK(GetConsoleCP(), saved_in_cp);
    CHECK(GetConsoleOutputCP(), saved_out_cp);
    CHECK(tui_tty_reenter(), 0);
    CHECK(tui_tty_reenter(), -1);
    CHECK(FlushConsoleInputBuffer(con_in), TRUE);
    CHECK(tui_tty_wake(-1), -1);
    CHECK(tui_tty_wake(tui_tty_core_wake_fd()), 0);
    CHECK(tui_tty_wait(tui_tty_now() + 500) & EV_CORE, EV_CORE);

    // Exercise the decoder independently of the console host's VT translation.
    CHECK(append_key(0xd83d, 1), 0);
    CHECK(end, 0);
    CHECK(append_key(0xde00, 1), 0);
    CHECK(append_key(0x4e2d, 2), 0);
    check_read("decoder", text, 10);

    // In VT mode Conhost can turn a key record into a string before it
    // enters the queue. Send two characters as two actual keystrokes.
    inject(KEY_EVENT, 0xd83d, 1);
    trace_queue();
    CHECK(tui_tty_read(), 0);
    inject(KEY_EVENT, 0xde00, 1);
    inject(KEY_EVENT, 0x4e2d, 1);
    inject(KEY_EVENT, 0x4e2d, 1);
    inject(WINDOW_BUFFER_SIZE_EVENT, 0, 0);
    trace_queue();
    CHECK(tui_tty_wait(tui_tty_now() + 500), EV_RESIZE | EV_INPUT);
    check_read("VT input", text, 10);

    // Conhost translates the key itself here, as it does for typed input.
    inject_zero_key(TRUE, VK_SPACE, LEFT_CTRL_PRESSED);
    trace_queue();
    check_read("VT Ctrl+Space", "", 1);

    // Preserve the original INPUT_RECORD fields for repeat and focus tests.
    CHECK(SetConsoleMode(con_in, raw_in & ~ENABLE_VIRTUAL_TERMINAL_INPUT), TRUE);
    inject(FOCUS_EVENT, 0, 0);
    inject(KEY_EVENT, 0xd83d, 1);
    CHECK(tui_tty_read(), 0);
    inject(KEY_EVENT, 0xde00, 1);
    inject(KEY_EVENT, 0x4e2d, 2);
    trace_queue();
    check_read("console records", text, 10);
    check_zero_keys();
    inject(KEY_EVENT, 'x', 4100);
    CHECK(tui_tty_read(), 4096);
    CHECK(tui_tty_wake(1), 0);
    CHECK(tui_tty_wait(tui_tty_now() + 500), EV_INPUT | EV_CORE);
    check_read("remaining input", "xxxx", 4);
    CHECK(tui_tty_read(), 0);
    CHECK(tui_tty_wait(tui_tty_now()), 0);
    CHECK(SetConsoleMode(con_in, raw_in), TRUE);
    tui_tty_restore();
    tui_tty_restore();
    CHECK(tui_tty_core_wake_fd(), -1);
    CHECK(tui_tty_wake(1), -1);
    CHECK(tui_tty_open(), 0);
    CHECK(tui_tty_activate_mode(0, 0, 1), 0);
    tui_tty_inline_origin(4);
    CHECK(tui_tty_leave(), 0);
    CHECK(tui_tty_reenter(), 0);
    tui_tty_restore();
    return 0;
}
