"""Drive the foreground process through its controlling PTY, with no polling delays."""
import fcntl
import os
from pathlib import Path
import pty
import select
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import time

DEMO, SNAPSHOT = sys.argv[1:3]
END = b"\x1b[?2026l"
RESET = b"\x1b[?1006l\x1b[?1000l\x1b[?1004l\x1b[?2004l"


def controlling_terminal():
    os.setsid()
    fcntl.ioctl(0, termios.TIOCSCTTY, 0)


def check(tmp, inline):
    master, slave = pty.openpty()
    before = termios.tcgetattr(slave)
    # The master reports the slave's line discipline state. It stays valid
    # after the session leader exits, when XNU revokes the slave descriptor.
    assert termios.tcgetattr(master) == before
    editor = tmp / "edit"
    editor.write_text("#!/bin/sh\nset -eu\nstty -a | grep -Eq '(^|[ ;])icanon([ ;]|$)'\n"
                      "printf 'editor ready\\n'\nread -r answer\n"
                      "printf edited > \"$1\"\n")
    editor.chmod(0o700)
    capture = tmp / "screen.ansi"
    data = bytearray()
    cols, rows = 80, 20

    def resize():
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    resize()
    child = subprocess.Popen([DEMO] + (["--inline"] if inline else []),
                             env=dict(os.environ, TERM="xterm-256color",
                                      COLORTERM="truecolor", EDITOR=str(editor)),
                             stdin=slave, stdout=slave, stderr=slave,
                             preexec_fn=controlling_terminal)

    def send(keys):
        assert os.write(master, keys) == len(keys)

    def read_until(marker, start):
        end = time.monotonic() + 5
        while marker not in data[start:]:
            if not select.select([master], [], [], max(0, end - time.monotonic()))[0]:
                raise AssertionError((marker, child.poll(), bytes(data[-600:])))
            data.extend(os.read(master, 65536))
        return data.index(marker, start) + len(marker)

    def snapshot(mode, stop):
        capture.write_bytes(data[:stop])
        return subprocess.check_output([SNAPSHOT, str(cols), str(rows), str(capture), mode],
                                       timeout=3).decode()

    def expect(text, start):
        while True:
            stop = read_until(END, start)
            start = stop
            if text in snapshot("--vt100", stop):
                return stop

    try:
        read_until(b"\x1b[c", 0)
        send(b"\x1b[?2026;2$y\x1b[?62;4c")
        end = expect("Chat  80x12" if inline else "Chat  80x20", 0)
        assert not termios.tcgetattr(slave)[3] & (termios.ICANON | termios.ECHO)
        assert b"\x1b[?2004h" in data and (b"\x1b[?1006h" in data) != inline
        end = read_until(b"\x1b[17;2H\x1b[?25h", end)
        assert b"\x1b[?25l\x1b[?2026h" in data
        assert (b"\x1b[?1049h" in data) != inline
        cells = snapshot("--cells", end).splitlines()
        y = rows - 12 if inline else 0
        assert f"1\t{y}\t1\t{0xaab9ff}\t-1\t1\tC" in cells
        send(b"\x1bm")
        end = read_until(b"\x1b[?1006h" if inline else b"\x1b[?1000l", end)
        send(b"\x1bm")
        end = read_until(b"\x1b[?1000l" if inline else b"\x1b[?1006h", end)
        # This session leader has no supervising shell. Suspend is a no-op.
        send(b"\x1bz\t")
        end = expect("No network access required.", end)
        send(b"\x1b[200~hello\nsecond\x1b[201~")
        end = expect("second", end)
        assert "hello" in snapshot("--vt100", end)
        end = read_until(b"\x1b[18;8H\x1b[?25h", end)
        send(b"\r")
        end = expect("Reply: Local", end)
        # No input or timer drives the next frame. The worker notifies the pipe.
        if "Local stream complete." not in snapshot("--vt100", end):
            end = expect("Reply: Local stream complete.", end)
        assert data.count(b"\x1b[2J") == (0 if inline else 1)
        if inline:
            assert b"\x1b[20;1H\r\n" in data
        else:
            cols, rows = 64, 16
            data.clear()
            resize()
            end = expect("Chat  64x16", 0)
            assert "Local stream complete." in snapshot("--vt100", end)
        send(b"\x05")
        start = end
        end = read_until(b"editor ready", start)
        assert RESET in data[start:end]
        assert termios.tcgetattr(slave) == before
        assert child.pid > 0
        os.kill(child.pid, signal.SIGINT)
        os.kill(child.pid, signal.SIGQUIT)
        send(b"ok\n")
        end = expect("edited", end)
        if inline:
            assert b"\x1b[9;1H\x1b[0J" in data[start:end]
            assert data[start:end].count(b"\r\n") >= 12
            assert snapshot("--vt100", end).count("Chat  80x12") == 1
        else:
            assert b"\x1b[?1049h" in data[start:end]
        send(b"\x1bk")
        end = read_until(b"\x1b]52;c;ZWRpdGVk\x1b\\", end)
        send(b"\x03")
        tail = read_until(RESET, end)
        read_until(b"\x1b[?25h", tail)
        assert child.wait(timeout=3) == 0
        assert (b"\x1b[?1049l" in data[end:]) != inline
        assert termios.tcgetattr(master) == before
        if sys.platform != "darwin":
            assert termios.tcgetattr(slave) == before
        if inline:
            assert "Reply: Local stream complete." in snapshot("--vt100", len(data))
            assert snapshot("--cells", len(data))
        print(("inline" if inline else "alternate") + " PTY passed")
    finally:
        if child.poll() is None and child.pid > 0:
            child.kill()
            child.wait()
        os.close(slave)
        os.close(master)


def job_control():
    # Simulate a shell in its own session. Only this child owns the foreground
    # process group while the application is active.
    signal.signal(signal.SIGHUP, signal.SIG_IGN)
    signal.signal(signal.SIGTTOU, signal.SIG_IGN)
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSCTTY, 0)
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 20, 80, 0, 0))

    def foreground():
        os.setpgid(0, 0)
        os.tcsetpgrp(0, os.getpgrp())
        signal.signal(signal.SIGTTOU, signal.SIG_DFL)
        signal.signal(signal.SIGHUP, signal.SIG_DFL)

    child = subprocess.Popen([DEMO, "--inline"], stdin=slave, stdout=slave,
                             stderr=slave, preexec_fn=foreground)
    assert child.pid > 0

    def receive(marker):
        data = bytearray()
        deadline = time.monotonic() + 4
        while marker not in data:
            if not select.select([master], [], [], max(0, deadline - time.monotonic()))[0]:
                raise AssertionError((marker, bytes(data[-300:])))
            data.extend(os.read(master, 65536))
        return bytes(data)

    def cpu():
        stat = Path(f"/proc/{child.pid}/stat")
        if not stat.exists():
            return None
        fields = stat.read_text().rsplit(")", 1)[1].split()
        return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")

    try:
        receive(b"\x1b[c")
        os.write(master, b"\x1b[?2026;2$y\x1b[?62;4c")
        receive(END)
        os.write(master, b"x" * 90 + b"tail\r\x1bz\x1bk")
        before_stop = receive(RESET + b"\x1b[9;1H\x1b[0J\x1b[?25h")
        assert b"tail" in before_stop, "long line was clipped"
        _, status = os.waitpid(child.pid, os.WUNTRACED)
        assert os.WIFSTOPPED(status)
        os.tcsetpgrp(slave, os.getpgrp())
        os.kill(child.pid, signal.SIGCONT)
        start = cpu()
        # Cover the entire simulated stream while the shell owns the tty.
        assert not select.select([master], [], [], 0.65)[0], "background output"
        if start is not None:
            used = cpu() - start
            print(f"background CPU {used:.3f}s in 0.65s", flush=True)
            assert used < 0.1
        os.tcsetpgrp(slave, child.pid)
        os.kill(child.pid, signal.SIGCONT)
        output = receive(END)
        assert b"\x1b]52;c;\x1b\\" in output
        assert b"Reply: Local stream complete." in output
        assert output.index(b"\x1b]52;") < output.index(b"Reply: Local stream complete.")
        os.write(master, b"\x03")
        assert child.wait(timeout=3) == 0
        print("background PTY passed")
    finally:
        if child.poll() is None and child.pid > 0:
            child.kill()
            child.wait()
        os.close(slave)
        os.close(master)


if sys.argv[-1] == "--jobs":
    job_control()
else:
    with tempfile.TemporaryDirectory() as temp:
        for mode in (False, True):
            check(Path(temp), mode)
    subprocess.run([sys.executable, __file__, DEMO, SNAPSHOT, "--jobs"],
                   start_new_session=True, timeout=10, check=True)
