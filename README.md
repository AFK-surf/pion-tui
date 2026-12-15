# pion-tui

Build interactive terminal applications in Pion on Linux, macOS and Windows. One foreground
loop reads input, handles worker notifications and draws into a reusable cell
buffer. The UI code is Pion. Native adapters handle POSIX terminals and Win32 consoles with VT processing.
The workspace uses the Pion standard library and
[pion-packages](https://github.com/AFK-surf/pion-packages).

## Run the chat example

Use the compiler revision recorded in `TOOLCHAIN`. With Git, a C compiler and
Pion on your path, run these commands from the repository root.

```sh
pionc fetch --locked
pionc build --release --locked --package chat_demo -o ./chat_demo
./chat_demo
./chat_demo --inline
```

To install the pinned compiler first, use a temporary checkout.

```sh
src=$(mktemp -d)
git init -q "$src"
git -C "$src" fetch --depth=1 https://github.com/AFK-surf/pion.git "$(cat TOOLCHAIN)"
git -C "$src" checkout --detach FETCH_HEAD
sh "$src/scripts/install.sh" --prefix "$HOME/.pion"
export PATH="$HOME/.pion/bin:$PATH"
```

The demo runs locally. Type a message, press **Ctrl+J** for a new line and
**Enter** to send. A worker streams a reply. **Tab** toggles the tool details.
Use **Ctrl+Z** and **Ctrl+Y** to undo and redo, **Ctrl+E** to open the draft in
`$EDITOR` (one executable, defaults to `vi`), **Alt+K** to copy via OSC 52,
**Alt+M** to toggle mouse reporting, **Alt+Z** to suspend and **Ctrl+C** to quit. Inline mode uses at most twelve
rows and commits finished messages to the primary screen. It starts with
mouse reporting off so the terminal can scroll.

## Packages

| Package | Responsibility |
| --- | --- |
| [app](packages/app/src) | Event loop, commands, viewport, frame budget and worker wake handle |
| [tty](packages/tty) | Raw mode, controlling terminal, resize events, worker notifications and restoration |
| [input](packages/input/src) | Streaming key, mouse, focus and paste decoder, capability probes and Esc disambiguation |
| [widgets](packages/widgets/src) | Composer, completion, text input, virtual lists, controls, layout and themes |
| [richtext](packages/richtext/src) | Structured Markdown, code spans, patch lines and revision-aware history cache |
| [tuitest](packages/tuitest/src) | Strict cell snapshots, RGB and attributes plus streaming VT100 replay |

## Use from another project

In your package's `pion.toml`, select each package by subdirectory. This
example targets the v0.1.0 release. For an unreleased checkout use the same
commit `rev` for all three TUI packages in place of the tag.

```toml
[dependencies]
app = { git = "https://github.com/AFK-surf/pion-tui.git", tag = "v0.1.0", subdir = "packages/app" }
richtext = { git = "https://github.com/AFK-surf/pion-tui.git", tag = "v0.1.0", subdir = "packages/richtext" }
input = { git = "https://github.com/AFK-surf/pion-tui.git", tag = "v0.1.0", subdir = "packages/input" }
cellbuf = { git = "https://github.com/AFK-surf/pion-packages.git", rev = "26eb28af4370a72f8cd065d2e42409527c8dd447", subdir = "packages/cellbuf" }
```

Use the **same pion-packages revision** as this workspace for every direct
dependency shared with the UI, including `cellbuf` and `json`. This keeps
their types identical across package boundaries. Run `pionc fetch` and
commit the resulting `pion.lock`.

## Write an app

The three callbacks can close over the same model. Keep state transitions
separate from the terminal so tests can feed events directly. A minimal app
using the dependencies above looks like this.

```pion
import "app"
import "cellbuf"
import "input"
import "richtext"

pub fn main(w : World) -> Int {
  let ok = app::run(w, app::Options::default(),
    fn(_handle : app::WakeHandle, _caps : app::Capabilities) -> Array[app::Cmd] { [] },
    fn(event : app::Event) -> Array[app::Cmd] {
      match event {
        Key(key, mods, kind) if kind == input::KIND_PRESS &&
          ((key == 'q'.to_int() && mods == 0) || (key == 'c'.to_int() && mods == input::MOD_CTRL)) => [app::Cmd::Quit]
        _ => []
      }
    },
    fn(screen : cellbuf::ScreenBuf) -> Unit {
      let label = richtext::span("Press q to quit", cellbuf::Style::plain())
      let _ = screen.draw(0, 0, screen.cols, label.text, label.style)
    })
  if ok { 0 } else { 1 }
}
```

- `init` receives a thread-safe `WakeHandle` and `Capabilities`. The latter
  reports color level (1 for ANSI, 2 for indexed, 3 for RGB), optional
  background RGB, Kitty keyboard support and synchronized output support.
  Send data through a channel
  before calling `handle.wake()`. Drain the channel on `Wake` because writes
  can coalesce. A retired handle returns false. See the
  [worker and event handler](examples/chat_demo/src/main.pion).
- `update` receives an initial `Resize(width, height)`, then input, resize,
  lifecycle and timer events. Mouse coordinates start at zero in the viewport.
  The `input` package exports `KEY_*`, `MOD_*` and `KIND_*` constants.
- `SetCursor(Some((col, row)))` positions the hardware cursor using zero-based
  viewport coordinates so input methods can follow the caret. The cursor
  stays hidden during painting. `SetCursor(None)` hides it between frames.
  `SetMouse(enabled)` changes mouse reporting at runtime.
- `SetDeadline(ms)` requests a single `Tick` after a relative delay.
  `ClearDeadline` cancels it. An idle loop blocks indefinitely. The default
  frame limit is 60 fps. Set `fps` to zero for uncapped drawing.
- `view` draws the whole scene into the cleared back buffer. The runner emits
  only changed cells, with no output for identical frames. Choose `AltScreen`
  or `Inline(max_rows)` in `Options.mode`. `PrintLine(text)` wraps text by
  display width and commits it to scrollback in inline mode. Mouse tracking defaults off and
  bracketed paste defaults on.
- `OpenEditor(argv)` runs an executable with inherited stdio and no shell.
  The caller owns the draft file. The loop restores terminal modes for the
  child, keeps worker notifications active and delivers `Resumed`, `Resize` and
  `EditorClosed(success)` on return. `CopyClipboard(text)` requires terminal
  support for OSC 52. `Suspend` yields to POSIX job control when a supervising
  shell is present. The background loop handles worker notifications and
  explicit timers, deferring terminal output until foreground resume.
  `Quit` ends the loop.
- `run` returns false on terminal setup or I/O failure. Only one loop can own
  the controlling terminal. Normal exit and handled termination signals
  restore the saved terminal settings. Uncatchable signals such as SIGKILL
  cannot run cleanup.

`richtext::markdown_lines` accepts a source string and an array of block nodes
as `json::Json`. For example, `[["p",[["b",["Hello"]]," world"]]]` draws a
paragraph with a bold first word. Text can also use half-open UTF-16 source
ranges. Pass `json::Json::Null` to wrap plain text.

## Verify

On Windows, run the app in Windows Terminal or a ConPTY session. The
runner uses a manual-reset event for worker notifications. Pass the borrowed
wake token to `tty::wake` only while the loop is open. External file
descriptors and job-control suspension are POSIX-only. Windows CI tests
console modes, UTF-16 input, resize and wake events in a private console.

On Linux and macOS, run `sh scripts/check.sh` with Python 3 and a C compiler with ASan and UBSan.
It checks formatting, locked dependencies, release tests, an external
consumer of the README example and repository hygiene. The POSIX suite checks termios and reset sequences across exit,
signals and job control. A real PTY drives the demo and replays its output
through `tuitest`. For a saved capture, run `tuitest COLS ROWS FILE` with
`--cells` for tab-separated cell records or `--vt100` for screen text.

## License

[MIT](LICENSE)
