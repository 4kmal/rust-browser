# The embed helper

`oxide-embed.exe` draws pages for another program. That program is the host. It shows the pages in a window of its
own: the helper opens none. The first host is EXEPERT Desktop, whose Browser cards can be drawn by Oxide in place of
WebView2.

The helper is the engine without a browser around it. It links LibWebView the way `test-web` does and uses none of Qt.
Its source is `Services/Embed/`. It is built on Windows only, because it reaches the host through a named pipe and
hands over frames through a named file mapping.

## Build and try

```powershell
.\Fork\build.ps1 -Target OxideEmbed
python Fork\embed\smoke.py
```

`smoke.py` plays the host. It makes the pipe, starts the helper, has it draw a small page, and then clicks, has the
page play a quiet tone and mutes it, types, follows a link that asks for a window, scrolls, resizes and closes that
page. Last it has a second page play, muted, and ends that page's process. Each step prints PASS or FAIL, and the
exit code is 0 when all passed. The tone is heard on the PC's speakers for a moment and then plays on muted for about
five seconds; `--silent` leaves the steps about sound out, and the crash with them. It uses a new temporary profile
unless `--profile` names one. `--save frame.png` keeps the page's last frame, and `--log` keeps every message both
ways.

The sound steps check what the helper says: that a page plays, that a muted page plays on, and that a `mute` it
cannot use is answered with `error`. They cannot tell whether anything reaches the speakers. For that, read the peak
meter of the `ladybird-audio.exe` session (Windows' volume mixer shows it) while the tone plays: above zero when the
page is not muted, zero when it is.

The protocol has no message that ends a page's process, so for the crash the test ends the page processes
(`ladybird-render.exe`) that its own helper started, and no others. It checks that the helper says `crash` and, as
its next word about the page, that the page stopped playing; and that the page the engine loads in its place says so
when it plays again at once.

## Where a host finds it

A release of Oxide holds the helper beside the browser, as `bin\oxide-embed.exe`. Installed, that is
`%LOCALAPPDATA%\Programs\Oxide\stable\app\versions\<release>\bin\oxide-embed.exe`, where `<release>` is the `id` in
`stable\current.json`. It runs on the browser's own helper processes, libraries and resources, which is why it ships in
the same folder and a host bundles none of it. A build of the browser builds the helper too, and the release tool
refuses to pack a build that lacks it (`Fork/stable/crates/oxide-core/src/package.rs`).

## How it talks to a host

[protocol.md](protocol.md) is the whole protocol. In short:

- The host makes a named pipe and starts the helper with `--embed-pipe=\\.\pipe\<name> --profile-path=<folder>`.
- The helper is a console program, as `ladybird.exe` and the engine's processes are. A host starts it with
  `CREATE_NO_WINDOW`, the way `oxide.exe` starts the browser, and they all share one console that has no window.
- Each message is one line of JSON. Both sides say `hello` first.
- The host asks for pages (`create`), sizes them, sends them the mouse and the keyboard, and closes them.
- The helper answers with the page's title, address, loading state, history, pointer and so on.
- A page's sound is played on the device Windows plays sound on, by the engine's own audio process, whether the
  page is visible or not. The host can mute a page (`mute`), and hears from the helper when a page plays (`audible`).
- A page's pixels are in a file mapping that the helper names (`surface`). After each `frame` the helper leaves the
  mapping alone until the host says it copied it (`frame_ack`). So a busy host slows a page's painting instead of
  falling behind it.

One helper draws every page of one host. The helper ends when the pipe closes, and Windows ends the engine's processes
with it: the helper puts itself in a job that is closed with its last handle.

## Where things are

| File | What it holds |
|---|---|
| `Services/Embed/main.cpp` | Reads the pipe's name, opens the pipe, starts the engine, runs the event loop. |
| `Services/Embed/Application.*` | The browser around the pages, with everything of a browser turned off. |
| `Services/Embed/Pipe.*` | The pipe: a thread reads lines and hands them to the main thread, which writes. |
| `Services/Embed/Server.*` | The protocol: which message does what. |
| `Services/Embed/View.*` | One page: its frames, its surface and what it tells the host. |
| `Services/Embed/Surface.*` | The file mapping a host reads frames from. |
| `Services/Embed/Keys.*` | Windows' key codes, the protocol's buttons and modifiers, and pointer names. |

## What version 1 leaves out

- **A volume, and a choice of device.** A page is played or muted, on the device Windows played sound on when the
  first page began to play. A change of that device is not followed, and a device that goes away while a page plays
  ends the engine's audio process, which is started again when a page next plays.
- **Downloads, permission prompts and other programs.** The helper refuses all three and says nothing of them.
- **Dialogs and pickers.** `alert`, `confirm` and `prompt` close at once: a confirmation is declined and a question
  gets no answer. A file picker, a colour picker and the list of a `<select>` choose nothing.
- **Windows and tabs.** The helper opens none. It tells the host the address (`new_window`), and the host decides.
- **`discard` and `restore`.** The helper answers both with `error` and keeps every page loaded.
- **Paste as a paste.** Text the user pastes arrives as typed text, so a page's own `paste` handler does not run.
- **A page's own pointer image.** The helper names the standard pointers only.
- **Frames on the GPU.** Frames go through CPU memory. A shared Direct3D texture can take the mapping's place later.
- **The sandbox.** The Windows build has none yet, and so the helper has none.
- **A host's own choice of light or dark.** Pages are told what Windows asks of programs, read once when the helper
  starts.

Headless mode also means that two helpers may use one profile folder at once, with nothing to stop them. A host gives
each of its helpers a folder of its own.
