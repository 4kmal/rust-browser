#!/usr/bin/env python3
"""Drives oxide-embed.exe as a host would, and checks what it answers.

It makes the pipe, starts the helper, has it draw a small page, and then clicks,
types, scrolls, resizes and closes that page. Last it ends the process of a
second page that plays, as a crash would. Every step prints PASS or FAIL. The
exit code is 0 when every step passed.

    python Fork/embed/smoke.py
    python Fork/embed/smoke.py --helper Build/release/bin/oxide-embed.exe --save frame.png

Windows only, like the helper. It uses nothing outside Python's own library.
"""

import _winapi
import argparse
import base64
import ctypes
import io
import json
import math
import mmap
import os
import secrets
import struct
import subprocess
import sys
import tempfile
import time
import urllib.parse
import wave
import zlib

from ctypes import wintypes

PIPE_TYPE_BYTE = 0x00000000
PIPE_READMODE_BYTE = 0x00000000
PIPE_REJECT_REMOTE_CLIENTS = 0x00000008
FILE_FLAG_FIRST_PIPE_INSTANCE = 0x00080000
TH32CS_SNAPPROCESS = 0x00000002
PROCESS_TERMINATE = 0x0001

# The engine's program that pages run in.
PAGE_PROCESS = "ladybird-render.exe"

PAGE = """<!doctype html>
<title>ready</title>
<body style="margin:0;background:#204080">
<input id="field" style="position:absolute;left:10px;top:10px;width:200px">
<a href="https://window.invalid/asked-for" target="_blank"
   style="position:absolute;left:300px;top:60px;width:200px;height:40px;background:#fff">a window</a>
<button id="tone" style="position:absolute;left:300px;top:140px;width:200px;height:40px">a tone</button>
<audio id="sound" loop src="data:audio/wav;base64,TONE"></audio>
<div style="height:3000px"></div>
<script>
tone.addEventListener("click", () => { if (sound.paused) sound.play(); else sound.pause(); });
addEventListener("click", (event) => { document.title = "clicked " + event.clientX + "," + event.clientY; });
field.addEventListener("input", () => { document.title = "typed " + field.value; });
addEventListener("keydown", (event) => { if (event.key === "Enter") document.title = "enter"; });
addEventListener("scroll", () => { document.title = "scrolled " + Math.round(scrollY); });
</script>
"""


def quiet_tone():
    """One second of a 440 Hz tone at a fiftieth of full volume, as a WAV file in base64."""
    rate = 8000
    samples = b"".join(
        struct.pack("<h", round(32767 * 0.02 * math.sin(2 * math.pi * 440 * n / rate))) for n in range(rate)
    )
    file = io.BytesIO()
    with wave.open(file, "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(rate)
        wav.writeframes(samples)
    return base64.b64encode(file.getvalue()).decode("ascii")


class ProcessEntry(ctypes.Structure):
    """PROCESSENTRY32W, as Windows fills it in for each process of a snapshot."""

    _fields_ = [
        ("dwSize", wintypes.DWORD),
        ("cntUsage", wintypes.DWORD),
        ("th32ProcessID", wintypes.DWORD),
        ("th32DefaultHeapID", ctypes.c_size_t),
        ("th32ModuleID", wintypes.DWORD),
        ("cntThreads", wintypes.DWORD),
        ("th32ParentProcessID", wintypes.DWORD),
        ("pcPriClassBase", wintypes.LONG),
        ("dwFlags", wintypes.DWORD),
        ("szExeFile", wintypes.WCHAR * 260),
    ]


def end_page_processes(helper):
    """Ends the processes that the helper with this process id runs pages in, and says how many.

    To the helper that is a crash of each of its pages. Only processes that this helper started are ended: a
    browser's, or another helper's, are left alone.
    """
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    kernel32.CreateToolhelp32Snapshot.argtypes = (wintypes.DWORD, wintypes.DWORD)
    kernel32.Process32FirstW.argtypes = (wintypes.HANDLE, ctypes.POINTER(ProcessEntry))
    kernel32.Process32NextW.argtypes = (wintypes.HANDLE, ctypes.POINTER(ProcessEntry))
    kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)

    snapshot = kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if snapshot in (None, ctypes.c_void_p(-1).value):
        return 0
    pages = []
    entry = ProcessEntry()
    entry.dwSize = ctypes.sizeof(ProcessEntry)
    more = kernel32.Process32FirstW(snapshot, ctypes.byref(entry))
    while more:
        if entry.th32ParentProcessID == helper and entry.szExeFile.lower() == PAGE_PROCESS:
            pages.append(entry.th32ProcessID)
        more = kernel32.Process32NextW(snapshot, ctypes.byref(entry))
    kernel32.CloseHandle(snapshot)

    ended = 0
    for page in pages:
        try:
            process = _winapi.OpenProcess(PROCESS_TERMINATE, False, page)
        except OSError:
            continue
        try:
            _winapi.TerminateProcess(process, 1)
            ended += 1
        except OSError:
            pass
        finally:
            _winapi.CloseHandle(process)
    return ended


class Host:
    def __init__(self, pipe_name):
        self.pipe = _winapi.CreateNamedPipe(
            pipe_name,
            _winapi.PIPE_ACCESS_DUPLEX | _winapi.FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | _winapi.PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            1,
            65536,
            65536,
            0,
            _winapi.NULL,
        )
        self.pending_read = None
        self.buffer = b""
        self.lines = []
        self.log = []

    def wait_for_helper(self, seconds):
        overlapped = _winapi.ConnectNamedPipe(self.pipe, overlapped=True)
        if _winapi.WaitForMultipleObjects([overlapped.event], False, int(seconds * 1000)) != _winapi.WAIT_OBJECT_0:
            raise TimeoutError("the helper did not open the pipe")
        overlapped.GetOverlappedResult(True)

    def say(self, **message):
        data = (json.dumps(message, separators=(",", ":")) + "\n").encode("utf-8")
        self.log.append("> " + data.decode("utf-8").rstrip())
        while data:
            overlapped, _ = _winapi.WriteFile(self.pipe, data, overlapped=True)
            _winapi.WaitForMultipleObjects([overlapped.event], False, 10000)
            written, _ = overlapped.GetOverlappedResult(True)
            data = data[written:]

    def _pump(self, milliseconds):
        """Reads what the helper has sent, waiting that long at most. False once the pipe is gone."""
        try:
            if self.pending_read is None:
                self.pending_read, _ = _winapi.ReadFile(self.pipe, 65536, overlapped=True)
            if (
                _winapi.WaitForMultipleObjects([self.pending_read.event], False, max(0, int(milliseconds)))
                != _winapi.WAIT_OBJECT_0
            ):
                return True
            self.pending_read.GetOverlappedResult(True)
            self.buffer += self.pending_read.getbuffer() or b""
            self.pending_read = None
        except OSError:
            return False
        while b"\n" in self.buffer:
            line, self.buffer = self.buffer.split(b"\n", 1)
            self.log.append("< " + line.decode("utf-8", "replace"))
            self.lines.append(json.loads(line))
        return True

    def expect(self, wanted, seconds=20.0, on_message=None):
        """The first message `wanted` says yes to. Every message goes to `on_message` first."""
        deadline = time.monotonic() + seconds
        while True:
            while self.lines:
                message = self.lines.pop(0)
                if on_message:
                    on_message(message)
                if wanted(message):
                    return message
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            if not self._pump(min(remaining * 1000, 200)):
                return None


class Page:
    """What a host keeps of a page: its surface, and the frames it copied from it."""

    def __init__(self, host, view):
        self.host = host
        self.view = view
        self.surface = None
        self.size = (0, 0, 0)
        self.pixels = b""
        self.frames = 0
        self.snapshots = []
        self.title = None
        self.history = []

    def take(self, message):
        if message.get("view") != self.view:
            return
        kind = message.get("t")
        if kind == "surface":
            width, height, stride = message["width"], message["height"], message["stride"]
            self.surface = mmap.mmap(-1, stride * height, tagname=message["name"], access=mmap.ACCESS_READ)
            self.size = (width, height, stride)
            self.host.say(t="surface_ack", view=self.view, name=message["name"])
        elif kind == "frame" and self.surface is not None:
            self.pixels = self.surface[:]
            self.frames += 1
            if "snapshot" in message:
                self.snapshots.append(message["snapshot"])
            self.host.say(t="frame_ack", view=self.view, seq=message["seq"])
        elif kind == "title":
            self.title = message["title"]
        elif kind == "history":
            self.history.append((message["back"], message["forward"]))

    def pixel(self, x, y):
        _, _, stride = self.size
        blue, green, red, alpha = self.pixels[y * stride + x * 4 : y * stride + x * 4 + 4]
        return red, green, blue, alpha

    def save(self, path):
        width, height, stride = self.size
        rows = b""
        for y in range(height):
            row = self.pixels[y * stride : y * stride + width * 4]
            rows += b"\x00" + b"".join(
                row[x + 2 : x + 3] + row[x + 1 : x + 2] + row[x : x + 1] for x in range(0, width * 4, 4)
            )

        def chunk(kind, data):
            return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

        with open(path, "wb") as file:
            file.write(
                b"\x89PNG\r\n\x1a\n"
                + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(rows))
                + chunk(b"IEND", b"")
            )


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    default_helper = os.path.normpath(os.path.join(here, "..", "..", "Build", "release", "bin", "oxide-embed.exe"))

    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--helper", default=default_helper, help="oxide-embed.exe to start")
    parser.add_argument("--profile", help="folder for the helper's profile (default: a new temporary one)")
    parser.add_argument("--save", help="write the page's last frame to this PNG")
    parser.add_argument("--log", help="write every message to this file")
    parser.add_argument("--silent", action="store_true", help="leave out the step that plays a tone")
    arguments = parser.parse_args()

    helper = os.path.abspath(arguments.helper)
    if not os.path.exists(helper):
        print(f"There is no helper at {helper}")
        return 2
    profile = arguments.profile or tempfile.mkdtemp(prefix="oxide-embed-smoke-")

    environment = dict(os.environ)
    # A build that was not installed keeps its libraries here.
    libraries = os.path.normpath(os.path.join(os.path.dirname(helper), "..", "vcpkg_installed", "x64-windows", "bin"))
    if os.path.isdir(libraries):
        environment["PATH"] = libraries + os.pathsep + environment.get("PATH", "")

    pipe_name = r"\\.\pipe\oxide-embed-smoke-" + secrets.token_hex(16)
    host = Host(pipe_name)
    # The helper is a console program, and so are the engine's processes. Started like this they share one console
    # that has no window, which is how a host that has no console of its own must start it.
    process = subprocess.Popen(
        [helper, f"--embed-pipe={pipe_name}", f"--profile-path={profile}"],
        env=environment,
        creationflags=subprocess.CREATE_NO_WINDOW,
    )

    failures = []

    def check(name, passed, detail=""):
        print(("PASS  " if passed else "FAIL  ") + name + (f"  ({detail})" if detail else ""))
        if not passed:
            failures.append(name)
        return passed

    page = Page(host, 1)

    def title_is(wanted):
        return lambda message: (
            message.get("t") == "title" and message.get("view") == 1 and wanted(message.get("title", ""))
        )

    def press_tone(view=1):
        for kind in ("move", "down", "up"):
            host.say(
                t="mouse",
                view=view,
                kind=kind,
                x=400,
                y=160,
                button="none" if kind == "move" else "left",
                buttons=1 if kind == "down" else 0,
                mods=0,
                dx=0,
                dy=0,
                clicks=0 if kind == "move" else 1,
            )

    def audible_is(wanted, view=1):
        return lambda message: (
            message.get("t") == "audible" and message.get("view") == view and message.get("audible") is wanted
        )

    try:
        host.wait_for_helper(15)
        hello = host.expect(lambda message: message.get("t") == "hello", 60)
        if not check(
            "the helper says hello",
            bool(hello) and hello.get("protocol") == 1 and hello.get("pid") == process.pid,
            json.dumps(hello),
        ):
            raise RuntimeError("no hello")
        host.say(t="hello", protocol=1)

        url = "data:text/html," + urllib.parse.quote(PAGE.replace("TONE", quiet_tone()))
        host.say(t="create", view=1, url=url, width=640, height=480, ratio=1)
        check(
            "the page is made",
            bool(
                host.expect(lambda message: message.get("t") == "created" and message.get("view") == 1, 60, page.take)
            ),
        )
        host.say(t="focus", view=1, focused=True)

        host.expect(title_is(lambda title: title == "ready"), 60, page.take)
        check("the page says its title", page.title == "ready", repr(page.title))
        check("a new page says it has nowhere to go back to", page.history[:1] == [(False, False)], repr(page.history))

        # The page's own colour arrives a frame or two after the first, blank one.
        deadline = time.monotonic() + 30
        colour = None
        while time.monotonic() < deadline:
            host.expect(lambda message: message.get("t") == "frame", 2, page.take)
            if page.pixels:
                colour = page.pixel(400, 300)
                if colour == (0x20, 0x40, 0x80, 0xFF):
                    break
        check(
            "a frame shows the page",
            colour == (0x20, 0x40, 0x80, 0xFF),
            f"{page.frames} frames, pixel {colour}, surface {page.size}",
        )

        for kind in ("move", "down", "up"):
            host.say(
                t="mouse",
                view=1,
                kind=kind,
                x=320,
                y=240,
                button="none" if kind == "move" else "left",
                buttons=1 if kind == "down" else 0,
                mods=0,
                dx=0,
                dy=0,
                clicks=0 if kind == "move" else 1,
            )
        host.expect(title_is(lambda title: title.startswith("clicked")), 15, page.take)
        check("a click reaches the page", page.title == "clicked 320,240", repr(page.title))

        abilities = (hello or {}).get("can", [])
        if arguments.silent:
            print("SKIP  sound  (--silent)")
        elif "sound" not in abilities:
            print("SKIP  sound  (this helper plays none)")
        else:

            def refuses_mute(view):
                return lambda message: (
                    message.get("t") == "error" and message.get("about") == "mute" and message.get("view") == view
                )

            press_tone()
            check("a page that plays says so", bool(host.expect(audible_is(True), 20, page.take)))
            # A helper that knows `mute` answers one it cannot use: for a page that is not there, and for one
            # that does not say whether to mute. A helper that does not know it says nothing.
            host.say(t="mute", view=99, muted=True)
            check("a mute for no page is refused", bool(host.expect(refuses_mute(99), 10, page.take)))
            host.say(t="mute", view=1)
            check("a mute that says neither is refused", bool(host.expect(refuses_mute(1), 10, page.take)))
            # A muted page goes on playing, and saying so: one that stops says it within four seconds. That
            # nothing of it is heard is for a meter to tell.
            host.say(t="mute", view=1, muted=True)
            stopped = host.expect(
                lambda message: message.get("t") in ("error", "audible") and message.get("view") == 1, 4.5, page.take
            )
            check(
                "a muted page plays on",
                "mute" in abilities and not stopped and process.poll() is None,
                json.dumps(stopped),
            )
            host.say(t="mute", view=1, muted=False)
            press_tone()
            check("a page that stops says so", bool(host.expect(audible_is(False), 20, page.take)))

        for kind in ("move", "down", "up"):
            host.say(
                t="mouse",
                view=1,
                kind=kind,
                x=40,
                y=20,
                button="none" if kind == "move" else "left",
                buttons=1 if kind == "down" else 0,
                mods=0,
                dx=0,
                dy=0,
                clicks=0 if kind == "move" else 1,
            )
        host.expect(title_is(lambda title: title.startswith("clicked")), 15, page.take)
        for key, text in ((0x48, "h"), (0x49, "i")):
            host.say(t="key", view=1, kind="down", vk=key, text=text, mods=0, repeat=False)
            host.say(t="key", view=1, kind="up", vk=key, text="", mods=0, repeat=False)
        host.expect(title_is(lambda title: title == "typed hi"), 15, page.take)
        check("keys type into the page", page.title == "typed hi", repr(page.title))

        host.say(t="key", view=1, kind="down", vk=0x08, text="", mods=0, repeat=False)
        host.say(t="key", view=1, kind="up", vk=0x08, text="", mods=0, repeat=False)
        host.expect(title_is(lambda title: title == "typed h"), 15, page.take)
        check("Backspace deletes", page.title == "typed h", repr(page.title))

        host.say(t="text", view=1, text="ello")
        host.expect(title_is(lambda title: title == "typed hello"), 15, page.take)
        check("text goes in at the caret", page.title == "typed hello", repr(page.title))

        host.say(t="key", view=1, kind="down", vk=0x0D, text="", mods=0, repeat=False)
        host.say(t="key", view=1, kind="up", vk=0x0D, text="", mods=0, repeat=False)
        host.expect(title_is(lambda title: title == "enter"), 15, page.take)
        check("Enter reaches the page", page.title == "enter", repr(page.title))

        for kind in ("move", "down", "up"):
            host.say(
                t="mouse",
                view=1,
                kind=kind,
                x=400,
                y=80,
                button="none" if kind == "move" else "left",
                buttons=1 if kind == "down" else 0,
                mods=0,
                dx=0,
                dy=0,
                clicks=0 if kind == "move" else 1,
            )
        window = host.expect(
            lambda message: message.get("t") == "new_window" and message.get("view") == 1, 15, page.take
        )
        check(
            "a link that opens a window is handed to the host",
            bool(window) and window.get("url") == "https://window.invalid/asked-for" and window.get("user") is True,
            json.dumps(window),
        )

        host.say(
            t="mouse", view=1, kind="wheel", x=320, y=240, button="none", buttons=0, mods=0, dx=0, dy=300, clicks=0
        )
        host.expect(title_is(lambda title: title.startswith("scrolled") and title != "scrolled 0"), 15, page.take)
        scrolled = page.title or ""
        check(
            "the wheel moves the page towards its end",
            scrolled.startswith("scrolled ") and int(scrolled.split()[1]) > 0,
            repr(page.title),
        )

        host.say(t="viewport", view=1, width=900, height=600, ratio=1.5)
        host.say(t="snapshot", view=1, id=7)
        host.expect(lambda message: message.get("t") == "frame" and message.get("snapshot") == 7, 20, page.take)
        check(
            "another size draws again, and the snapshot is of it",
            7 in page.snapshots and page.size[:2] == (900, 600),
            f"snapshots {page.snapshots}, surface {page.size}",
        )

        host.say(t="navigate", view=1, url="about:blank")
        host.expect(
            lambda message: message.get("t") == "address" and message.get("url") == "about:blank", 20, page.take
        )
        history = host.expect(
            lambda message: message.get("t") == "history" and message.get("back") is True, 10, page.take
        )
        check("the page has somewhere to go back to", bool(history), json.dumps(history))

        if arguments.save and page.pixels:
            page.save(arguments.save)
            print(f"      frame saved to {arguments.save}")

        host.say(t="destroy", view=1)
        check(
            "the page is closed",
            bool(
                host.expect(lambda message: message.get("t") == "destroyed" and message.get("view") == 1, 20, page.take)
            ),
        )

        # The protocol has no message that ends a page's process, so the test ends the helper's page processes
        # itself. It takes a page that plays to see what a crash does to `audible`; the page is muted.
        if arguments.silent:
            print("SKIP  a crash  (--silent)")
        elif "sound" not in abilities:
            print("SKIP  a crash  (this helper plays no sound)")
        else:
            second = Page(host, 2)

            def second_says(kind, **fields):
                return lambda message: (
                    message.get("t") == kind
                    and message.get("view") == 2
                    and all(message.get(name) is value for name, value in fields.items())
                )

            host.say(t="create", view=2, url=url, width=640, height=480, ratio=1)
            host.expect(second_says("created"), 60, second.take)
            if "mute" in abilities:
                host.say(t="mute", view=2, muted=True)
            host.expect(second_says("loading", loading=False), 60, second.take)
            press_tone(2)
            playing = host.expect(audible_is(True, 2), 20, second.take)
            ended = end_page_processes(process.pid) if playing else 0
            crash = host.expect(second_says("crash"), 20, second.take) if ended else None
            check(
                "a page whose process ended says it crashed",
                bool(crash),
                f"playing {bool(playing)}, {ended} processes ended, {json.dumps(crash)}",
            )
            # The engine goes on showing for three seconds that a page played, also when the page is gone. The
            # helper does not wait for that: its next word about the page is that it stopped.
            after = host.expect(lambda message: message.get("view") == 2, 10, second.take) if crash else None
            check(
                "a page that played says it stopped, right after the crash",
                after is not None and after.get("t") == "audible" and after.get("audible") is False,
                json.dumps(after),
            )
            # The engine loads the page again by itself. A page that plays within those three seconds is no
            # change to the engine, which then says nothing: the helper has to look by itself.
            host.expect(second_says("loading", loading=False), 30, second.take)
            press_tone(2)
            check(
                "a page that plays again after the crash says so",
                bool(host.expect(audible_is(True, 2), 20, second.take)),
            )
            host.say(t="destroy", view=2)
            host.expect(second_says("destroyed"), 20, second.take)

        host.say(t="bye")
        try:
            code = process.wait(15)
        except subprocess.TimeoutExpired:
            code = None
        check("the helper leaves with 0", code == 0, f"exit code {code}")
    except Exception as error:  # noqa: BLE001 - every failure is a failed run
        check("the run finished", False, f"{type(error).__name__}: {error}")
    finally:
        if process.poll() is None:
            process.kill()
        if arguments.log:
            with open(arguments.log, "w", encoding="utf-8") as file:
                file.write("\n".join(host.log) + "\n")

    print(f"{len(failures)} failed" if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
