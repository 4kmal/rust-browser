# Oxide embed protocol, version 1

How a program that shows Oxide's pages in a window of its own talks to the helper that draws them. The program is
the **host**. The helper is `oxide-embed.exe`, which ships in Oxide's release; a host bundles none of it. One helper
draws every page of one host.

The helper's side is `Services/Embed/`, and [README.md](README.md) says what this version of it leaves out.
`smoke.py` is a small host that tries each part. The first real host is EXEPERT Desktop, which keeps this text as
`desktop/oxide-embed-protocol.md` in its own repository: from `## Start` on the two are the same, and a change to one
is a change to the other.

## Start

The host starts the helper:

```
oxide-embed.exe --embed-pipe=\\.\pipe\<name> --profile-path=<folder>
```

- The host makes the pipe before it starts the helper: one instance, duplex,
  bytes, local clients only. `<name>` ends in 128 random bits. The helper opens
  it once for reading and writing. The host checks that the program at the other
  end is the one it started.
- The helper keeps everything it stores under `--profile-path`. It never reads
  or writes Oxide's own profile or the installed app's state.
- The helper opens no window and shows no dialog. It does not register as a
  browser, check for updates or hand URLs to another running Oxide.
- The helper is a console program, and so are the engine's processes it
  starts. The host starts it with `CREATE_NO_WINDOW`: they then share one
  console that has no window. Started without it from a program that has no
  console, a console window opens.
- Pages are told to be light or dark as Windows asks of programs at the time
  the helper starts.
- The helper ends by itself when the pipe closes or breaks, and takes its own
  processes along. The host also keeps it in a job that Windows ends with the
  host.
- Exit codes: 0 after `bye` or a closed pipe, 2 for arguments it cannot use,
  3 when it could not open the pipe within 10 s, 4 after a message it could not
  go on from.

## Messages

Each message is one JSON object in UTF-8 on one line that ends in `\n`. A line
is at most 1 MiB. Every message has a type, `"t"`. A message about a page has
`"view"`: a number of 1 or more that the host chooses and never uses twice on
one pipe.

Both sides ignore a message whose `t` they do not know, and fields they do not
know. The helper answers a message it knows but cannot use with `error`.

Positions and sizes are whole device pixels of the view, from its top left
corner, unless a row says otherwise.

### Hello

1. The helper sends `{"t":"hello","protocol":1,"product":"Oxide","version":"<release or commit>","pid":<its process id>,"can":["sound","mute"]}`.
2. The host answers `{"t":"hello","protocol":1}`.

Nothing else is sent before both. A side that reads a `protocol` it does not
speak closes the pipe.

`can` names what a helper does that the first helper to speak version 1 did
not. A helper that sends no `can` does none of it.

| In `can` | What the helper does |
|---|---|
| `sound` | The pages' sound is played, on the device Windows played sound on when the helper's first page began to play: a later change of that device is not followed. A page plays whether it is `visible` or not, as a tab in the background does. Without `sound` a page is silent and still says `audible`. |
| `mute` | The helper knows `mute`. |

### Host to helper

| `t` | Fields | What it asks for |
|---|---|---|
| `create` | `view`, `url`, `width`, `height`, `ratio` | A new page of that size (1 to 8192 each way) at `ratio` device pixels per CSS pixel (0.25 to 5, a fraction), going to `url`. It starts shown and without the keyboard. |
| `viewport` | `view`, `width`, `height`, `ratio` | Another size or ratio. |
| `navigate` | `view`, `url` | Go to `url`. |
| `back`, `forward`, `reload`, `stop` | `view` | As the buttons of a browser. |
| `mouse` | `view`, `kind`, `x`, `y`, `button`, `buttons`, `mods`, `dx`, `dy`, `clicks` | `kind` is `move`, `down`, `up`, `wheel` or `leave`. `button` is the one that went down or up: `none`, `left`, `middle`, `right`, `back` or `forward`. `buttons` are the ones held after the event, added up: left 1, right 2, middle 4, back 8, forward 16. `mods` are the modifier keys held, added up: Shift 1, Ctrl 2, Alt 4, Windows 8. `dx` and `dy` are for `wheel` only, in device pixels; a `dy` above 0 moves the page towards its end. `clicks` is for `down` and `up`: 1, 2 for a double click, 3 for a triple one. |
| `key` | `view`, `kind`, `vk`, `text`, `mods`, `repeat` | `kind` is `down` or `up`. `vk` is Windows' virtual-key code. `text` is what the press types, or `""`; on `up` it is `""`. `repeat` is true for a key that is held. |
| `text` | `view`, `text` | Text to put where the caret is that no key press typed: what an input method settled on. |
| `ime` | `view`, `kind`, `text`, `caret` | `kind` is `set` (the text being composed, with the caret's place in it counted in UTF-16 units) or `cancel`. What is settled on comes as `text`, after a `cancel`. |
| `focus` | `view`, `focused` | The page has the keyboard, or has lost it. |
| `visible` | `view`, `visible` | A page that is not shown sends no frames and may slow its scripts. |
| `mute` | `view`, `muted` | The page's sound is not played (true), or is played again (false); anything else for `muted` is answered with `error` and changes nothing. A new page is not muted. A muted page goes on playing and saying `audible`; nothing of it is heard. A window a page asked for is never heard. |
| `snapshot` | `view`, `id` | Draw all of the page once now, shown or not, and send it as a `frame` that carries `"snapshot": id`. |
| `discard` | `view` | Let the page's processes and memory go. The view stays, with its address, its title and its history. |
| `restore` | `view` | Bring a discarded page back; it loads again. |
| `destroy` | `view` | Close the page for good. |
| `surface_ack` | `view`, `name` | The host has opened the surface of that name. |
| `frame_ack` | `view`, `seq` | The host has copied that frame. |
| `bye` | | End. The helper closes every page and leaves with 0. |

### Helper to host

| `t` | Fields | What it says |
|---|---|---|
| `created` | `view` | The page exists and takes input. |
| `error` | `about`, `message`, and `view` where there is one | A message of the type `about` could not be done. An `error` about `create` means there is no such view. |
| `title` | `view`, `title` | |
| `address` | `view`, `url` | The address the page is at. |
| `loading` | `view`, `loading` | A load began (true) or ended (false). |
| `history` | `view`, `back`, `forward` | Whether there is a page to go back or forward to. Sent once for a new view, whatever it says, and then when either changes. |
| `cursor` | `view`, `cursor` | The pointer over the page, as a CSS `cursor` keyword. |
| `new_window` | `view`, `url`, `user` | The page asked for a window or a tab. The helper opens none. `user` is true where a click or a key press of the user's led to it; a host may open nothing for the rest. |
| `close` | `view` | The page asked to be closed. The helper closes nothing. |
| `audible` | `view`, `audible` | The page plays sound, or stopped. It says so muted too, and where the helper plays no sound. A page that played when its process ended says it stopped right after the `crash`. |
| `clipboard` | `view`, `text` | The user copied or cut that text in the page (a key press or a menu of the page's own, never a script by itself). The host puts it on the clipboard. What the user pastes comes from the host as `text`. |
| `surface` | `view`, `name`, `width`, `height`, `stride` | A new surface for the page's pixels (below). |
| `frame` | `view`, `seq`, `x`, `y`, `width`, `height`, and `snapshot` for an answer to one | That part of the surface has new pixels. `seq` counts up from 1 for each view. |
| `crash` | `view`, `reason` | The page's process ended. Where the page played, `audible` false follows at once. The view stays and draws nothing until `reload` or `restore`. |
| `discarded` | `view` | Answer to `discard`. |
| `destroyed` | `view` | Answer to `destroy`. Nothing more is said about the view. |

## Pixels

A surface is a named file mapping the helper makes
(`Local\oxide-embed-<helper's pid>-<view>-<count>-<64 random bits>`): `height`
rows of `stride` bytes, top row first, four bytes a pixel in the order blue,
green, red, alpha, with the colours already multiplied by alpha. `stride` is at
least `width` times 4.

- The helper sends `surface` before the first frame of a page and whenever the
  page's size in pixels changes. The host opens the mapping for reading and
  answers `surface_ack`. The helper sends no `frame` for a surface before its
  ack, and keeps the surface before it until then.
- After a `frame` the helper writes nothing to that surface until the host's
  `frame_ack` for it. The host copies the pixels and acks. So one frame is on
  its way at most, and a host that is busy slows the page's painting instead of
  falling behind it.

A shared Direct3D texture can take the place of the mapping in a later version.

## What a host may rely on

- A view's messages arrive in the order things happened.
- `created`, `discarded` and `destroyed` answer exactly one `create`, `discard`
  and `destroy`.
- The helper never acts on a page's wish for a window, a download, a
  permission or another program. In version 1 it refuses downloads, permission
  prompts and external URL handlers, and says nothing of them.
