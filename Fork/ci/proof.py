#!/usr/bin/env python3
"""Takes a picture of the browser that a Fork CI job has just built, running on that job's runner.

Oxide Operations shows the picture as proof that the build runs there (Fork/ops/README.md, "Pictures").

    python3 Fork/ci/proof.py --os linux --runner "ubuntu-24.04" --build Build --out Build/proof

It starts the browser on proof.html, with a profile of its own, and takes a picture of the screen: a virtual screen
on Linux (Xvfb), the runner's own on macOS and Windows. A picture counts only when proof.html's coloured strip is in
it, so a picture of an empty desktop never passes for one of the browser. When no such picture comes, the browser
draws the page itself, without a window (--headless=screenshot), and proof.json says which of the two it was.

Into --out go proof.png or proof.jpg, and proof.json with what is known of the job. A picture of the screen that
did not show the page goes to --debug, to tell why. Nothing here fails the job: what goes wrong is printed, and the
exit status is 0.
"""

import argparse
import datetime
import json
import os
import pathlib
import platform
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import zlib

HERE = pathlib.Path(__file__).resolve().parent
# proof.html's strip: its left half, then its right half.
STRIP = ((0xFF, 0x8A, 0x3D), (0x1F, 0xB8, 0xA6))
# Screens change colours a little on their way into a picture (colour profiles, scaling).
TOLERANCE = 28
WIDEST = 1440
PNG_SIGNATURE = bytes([137, 80, 78, 71, 13, 10, 26, 10])
NAMES = {"windows": "Windows", "macos": "macOS", "linux": "Linux"}

WINDOWS_CAPTURE = """
param([string] $Path, [int] $Widest)
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
$screen = [System.Windows.Forms.SystemInformation]::VirtualScreen
$full = New-Object System.Drawing.Bitmap $screen.Width, $screen.Height
$graphics = [System.Drawing.Graphics]::FromImage($full)
$graphics.CopyFromScreen($screen.Left, $screen.Top, 0, 0, $full.Size)
$graphics.Dispose()
$scale = [Math]::Min(1.0, $Widest / $screen.Width)
$picture = New-Object System.Drawing.Bitmap $full, ([int] ($screen.Width * $scale)), ([int] ($screen.Height * $scale))
$picture.Save($Path, [System.Drawing.Imaging.ImageFormat]::Png)
"""


def say(text):
    print(text, flush=True)


# ---- pictures ----


def png_chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))


def png_write(path, width, height, rgb):
    stride = width * 3
    lines = bytearray()
    for y in range(height):
        lines.append(0)
        lines += rgb[y * stride : (y + 1) * stride]
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    path.write_bytes(PNG_SIGNATURE + png_chunk(b"IHDR", header) + png_chunk(b"IDAT", zlib.compress(bytes(lines), 9)) + png_chunk(b"IEND", b""))


def png_read(path):
    """An 8-bit RGB or RGBA picture that is not interlaced, as (width, height, channels, pixels)."""
    data = path.read_bytes()
    if data[:8] != PNG_SIGNATURE:
        raise ValueError("not a PNG")
    position = 8
    header = None
    packed = []
    while position + 8 <= len(data):
        length, kind = struct.unpack(">I4s", data[position : position + 8])
        body = data[position + 8 : position + 8 + length]
        position += 12 + length
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            packed.append(body)
        elif kind == b"IEND":
            break
    if header is None:
        raise ValueError("a PNG without a header")
    width, height, depth, colour, _, _, interlace = header
    if depth != 8 or colour not in (2, 6) or interlace:
        raise ValueError(f"a PNG of a kind this does not read (depth {depth}, colour type {colour}, interlace {interlace})")
    channels = 3 if colour == 2 else 4
    stride = width * channels
    raw = zlib.decompress(b"".join(packed))
    if len(raw) < (stride + 1) * height:
        raise ValueError("a PNG that ends early")
    pixels = bytearray(stride * height)
    before = bytearray(stride)
    for y in range(height):
        start = y * (stride + 1)
        kind = raw[start]
        line = bytearray(raw[start + 1 : start + 1 + stride])
        if kind == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 255
        elif kind == 2:
            for i in range(stride):
                line[i] = (line[i] + before[i]) & 255
        elif kind == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + before[i]) >> 1)) & 255
        elif kind == 4:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                up = before[i]
                corner = before[i - channels] if i >= channels else 0
                guess = left + up - corner
                by_left, by_up, by_corner = abs(guess - left), abs(guess - up), abs(guess - corner)
                nearest = left if by_left <= by_up and by_left <= by_corner else up if by_up <= by_corner else corner
                line[i] = (line[i] + nearest) & 255
        elif kind != 0:
            raise ValueError(f"a PNG line with filter {kind}")
        pixels[y * stride : (y + 1) * stride] = line
        before = line
    return width, height, channels, bytes(pixels)


def xwd_read(data):
    """What Xvfb keeps of its screen (-fbdir), as (width, height, RGB pixels)."""
    if len(data) < 100:
        raise ValueError("an X window dump without a header")
    fields = struct.unpack(">25I", data[:100])
    header_size, version, kind, _, width, height, _, byte_order = fields[:8]
    bits, line_bytes = fields[11], fields[12]
    masks = fields[14:17]
    colours = fields[19]
    if version != 7 or kind != 2 or bits not in (24, 32):
        raise ValueError(f"an X window dump of a kind this does not read (version {version}, format {kind}, {bits} bits)")
    step = bits // 8
    start = header_size + colours * 12
    if len(data) < start + line_bytes * height:
        raise ValueError("an X window dump that ends early")

    def place(mask):
        byte = ((mask & -mask).bit_length() - 1) // 8
        return byte if byte_order == 0 else step - 1 - byte

    red, green, blue = (place(mask) for mask in masks)
    rgb = bytearray(width * height * 3)
    for y in range(height):
        line = data[start + y * line_bytes : start + y * line_bytes + width * step]
        out = y * width * 3
        rgb[out : out + width * 3 : 3] = line[red::step]
        rgb[out + 1 : out + width * 3 : 3] = line[green::step]
        rgb[out + 2 : out + width * 3 : 3] = line[blue::step]
    return width, height, bytes(rgb)


def near(pixels, at, colour):
    return (
        abs(pixels[at] - colour[0]) <= TOLERANCE
        and abs(pixels[at + 1] - colour[1]) <= TOLERANCE
        and abs(pixels[at + 2] - colour[2]) <= TOLERANCE
    )


def strip_is_in(width, height, channels, pixels):
    """Whether one line of the picture has a long run of the strip's first colour and a long run of its second."""
    step = 4
    need = 24
    stride = width * channels
    for y in range(height):
        longest = [0, 0]
        run = [0, 0]
        for at in range(y * stride, (y + 1) * stride - channels + 1, channels * step):
            for which in (0, 1):
                if near(pixels, at, STRIP[which]):
                    run[which] += 1
                    if run[which] > longest[which]:
                        longest[which] = run[which]
                else:
                    run[which] = 0
        if longest[0] >= need and longest[1] >= need:
            return True
    return False


# ---- processes ----


def start(command, env, log):
    options = {"env": env, "stdout": log, "stderr": subprocess.STDOUT, "stdin": subprocess.DEVNULL}
    if os.name == "nt":
        options["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP
    else:
        options["start_new_session"] = True
    return subprocess.Popen(command, **options)


def stop(process):
    if process is None or process.poll() is not None:
        return
    try:
        if os.name == "nt":
            subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"], capture_output=True, timeout=30)
        else:
            os.killpg(process.pid, signal.SIGTERM)
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid, signal.SIGKILL)
    except (OSError, subprocess.SubprocessError) as error:
        say(f"could not stop process {process.pid}: {error}")


def show_log(path, lines=25):
    try:
        text = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return
    for line in text[-lines:]:
        say(f"    {line}")


def browser_path(system, build):
    if system == "macos":
        return build / "bin" / "Ladybird.app" / "Contents" / "MacOS" / "ladybird"
    if system == "windows":
        return build / "bin" / "ladybird.exe"
    return build / "bin" / "ladybird"


def browser_environment(system, build, home):
    env = dict(os.environ)
    # Its own data and downloads folders, so that nothing of the runner's is read or written.
    for name, variable in (("data", "XDG_DATA_HOME"), ("downloads", "XDG_DOWNLOAD_DIR")):
        (home / name).mkdir(parents=True, exist_ok=True)
        env[variable] = str(home / name)
    if system == "linux":
        # The browser's sockets go under XDG_RUNTIME_DIR, which a job's container does not have. The folder sits
        # straight under /tmp, to keep the sockets' paths short.
        runtime = tempfile.mkdtemp(prefix="oxide-proof-", dir="/tmp")
        os.chmod(runtime, 0o700)
        env["XDG_RUNTIME_DIR"] = runtime
    if system == "windows":
        # The third-party libraries and Qt's plugins, where the build did not copy them next to the browser.
        triplet = build / "vcpkg_installed" / "x64-windows"
        if (triplet / "bin").is_dir():
            env["PATH"] = str(triplet / "bin") + os.pathsep + env.get("PATH", "")
        plugins = triplet / "Qt6" / "plugins"
        if plugins.is_dir() and not (build / "bin" / "platforms" / "qwindows.dll").exists():
            env["QT_PLUGIN_PATH"] = str(plugins)
    return env


def new_profile(home, name):
    """A profile that is past its first run: otherwise the welcome page opens ahead of the page asked for."""
    profile = home / name
    (profile / "config").mkdir(parents=True)
    (profile / "config" / "Settings.json").write_text(json.dumps({"firstRunComplete": True}), encoding="utf-8")
    return profile


def write_page(home, facts):
    text = (HERE / "proof.html").read_text(encoding="utf-8")
    page = home / "proof.html"
    page.write_text(text.replace("/*FACTS*/{}", json.dumps(facts)), encoding="utf-8")
    return page


# ---- the screen ----


def start_virtual_screen(home, env):
    """Xvfb on a display it picks itself, keeping its screen in a file this can read."""
    frames = home / "frames"
    frames.mkdir()
    read_end, write_end = os.pipe()
    log = open(home / "xvfb.log", "wb")
    command = ["Xvfb", "-displayfd", str(write_end), "-screen", "0", "1280x800x24", "-nolisten", "tcp", "-fbdir", str(frames)]
    xvfb = subprocess.Popen(command, pass_fds=[write_end], stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
    os.close(write_end)
    ready, _, _ = select.select([read_end], [], [], 30)
    number = os.read(read_end, 32).decode().strip() if ready else ""
    os.close(read_end)
    if not number:
        stop(xvfb)
        show_log(home / "xvfb.log")
        raise RuntimeError("Xvfb did not start")
    env["DISPLAY"] = f":{number}"
    env["QT_QPA_PLATFORM"] = "xcb"
    return xvfb, frames / "Xvfb_screen0"


def widen_screen(system):
    """Makes a hosted Windows runner's screen wide enough for the browser's window. Only ever on a runner."""
    # NB: That screen is 1024 x 768, and the window is wider, so a picture of it would cut the window off. Windows
    #     Server can change its screen's size; where it cannot, the picture shows what fits.
    if system != "windows" or os.environ.get("GITHUB_ACTIONS") != "true":
        return
    for width, height in ((1440, 900), (1600, 900), (1920, 1080)):
        resize = f"Set-DisplayResolution -Width {width} -Height {height} -Force"
        command = ["powershell", "-NoProfile", "-Command", resize]
        try:
            done = subprocess.run(command, capture_output=True, text=True, timeout=45)
        except Exception as error:  # noqa: BLE001
            say(f"could not change the screen's size: {error}")
            return
        if done.returncode == 0 and not done.stderr.strip():
            say(f"The runner's screen is now {width} x {height}")
            time.sleep(3)
            return
        answer = (done.stderr or done.stdout).strip()[:200]
        say(f"The runner's screen does not take {width} x {height}: {answer}")


def look_at_screen(system, home, frames):
    """A picture of the screen as it is now: (width, height, channels, pixels, the file it is in or None)."""
    if system == "linux":
        width, height, rgb = xwd_read(frames.read_bytes())
        return width, height, 3, rgb, None
    full = home / "screen.png"
    if system == "macos":
        raw = home / "screen-full.png"
        subprocess.run(["screencapture", "-x", "-t", "png", str(raw)], check=True, capture_output=True, timeout=60)
        subprocess.run(["sips", "-Z", str(WIDEST), str(raw), "--out", str(full)], check=True, capture_output=True, timeout=60)
    else:
        script = home / "capture.ps1"
        script.write_text(WINDOWS_CAPTURE, encoding="utf-8")
        command = ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script), "-Path", str(full), "-Widest", str(WIDEST)]
        subprocess.run(command, check=True, capture_output=True, timeout=90)
    width, height, channels, pixels = png_read(full)
    return width, height, channels, pixels, full


def keep_picture(system, home, folder, name, look):
    """Writes a picture of the screen into `folder`: a JPEG on macOS, whose desktop is a photograph, else a PNG."""
    width, height, channels, pixels, file = look
    folder.mkdir(parents=True, exist_ok=True)
    if system == "macos":
        target = folder / f"{name}.jpg"
        command = ["sips", "-s", "format", "jpeg", "-s", "formatOptions", "82", str(file), "--out", str(target)]
        subprocess.run(command, check=True, capture_output=True, timeout=60)
    elif file is not None:
        target = folder / f"{name}.png"
        shutil.copyfile(file, target)
    else:
        target = folder / f"{name}.png"
        png_write(target, width, height, pixels)
    return target


def picture_of_window(system, browser, page, home, out, debug, env):
    profile = new_profile(home, "profile-window")
    command = [str(browser), "--force-cpu-painting", "--profile-path", str(profile), page.as_uri()]
    screen = None
    frames = None
    if system == "linux":
        screen, frames = start_virtual_screen(home, env)
        if shutil.which("dbus-run-session"):
            command = ["dbus-run-session", "--"] + command
    widen_screen(system)
    log_path = home / "browser.log"
    log = open(log_path, "wb")
    process = start(command, env, log)
    look = None
    try:
        time.sleep(8)
        deadline = time.monotonic() + 75
        while True:
            if process.poll() is not None:
                raise RuntimeError(f"the browser stopped by itself, with status {process.returncode}")
            look = look_at_screen(system, home, frames)
            if strip_is_in(*look[:4]):
                return keep_picture(system, home, out, "proof", look), look[0], look[1]
            if time.monotonic() > deadline:
                raise RuntimeError(f"the page did not show in a picture of the screen ({look[0]} x {look[1]}) within 75 seconds")
            time.sleep(4)
    except Exception:
        if look is not None:
            try:
                kept = keep_picture(system, home, debug, "screen", look)
                say(f"The screen as it was is in {kept}")
            except Exception as error:  # noqa: BLE001
                say(f"could not keep the picture of the screen: {error}")
        raise
    finally:
        stop(process)
        stop(screen)
        log.close()
        say("What the browser printed:")
        show_log(log_path)


def picture_without_window(system, browser, page, home, out, env):
    profile = new_profile(home, "profile-headless")
    out.mkdir(parents=True, exist_ok=True)
    target = out / "proof.png"
    command = [
        str(browser),
        "--headless=screenshot",
        "--screenshot-path",
        str(target),
        "--screenshot-delay",
        "3",
        "--window-width",
        "1280",
        "--window-height",
        "800",
        "--force-cpu-painting",
        "--profile-path",
        str(profile),
        page.as_uri(),
    ]
    log_path = home / "headless.log"
    with open(log_path, "wb") as log:
        process = start(command, env, log)
        try:
            process.wait(timeout=120)
        except subprocess.TimeoutExpired:
            say("the browser did not finish drawing the page in two minutes")
        finally:
            stop(process)
    say("What the browser printed:")
    show_log(log_path)
    if not target.is_file() or target.stat().st_size == 0:
        raise RuntimeError("the browser wrote no picture")
    width, height, channels, pixels = png_read(target)
    if not strip_is_in(width, height, channels, pixels):
        raise RuntimeError(f"the browser's picture ({width} x {height}) does not show the page")
    return target, width, height


# ---- main ----


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--os", required=True, choices=sorted(NAMES))
    parser.add_argument("--runner", default="", help="the runner's label, for the picture's facts")
    parser.add_argument("--build", required=True, help="the build folder, the one given to cmake -B")
    parser.add_argument("--out", required=True, help="where proof.png or proof.jpg, and proof.json, go")
    parser.add_argument("--debug", default="", help="where a picture of the screen without the page goes")
    parser.add_argument("--only", default="", choices=["", "headless"], help="headless: take no picture of the screen")
    arguments = parser.parse_args()

    system = arguments.os
    build = pathlib.Path(arguments.build).resolve()
    out = pathlib.Path(arguments.out).resolve()
    debug = pathlib.Path(arguments.debug).resolve() if arguments.debug else out.parent / "proof-debug"
    browser = browser_path(system, build)
    if not browser.is_file():
        say(f"::warning title=Picture::No browser at {browser}, so no picture")
        return

    home = pathlib.Path(tempfile.mkdtemp(prefix="oxide-proof-"))
    facts = {
        "os": system,
        "runner": arguments.runner,
        "arch": platform.machine(),
        "commit": os.environ.get("GITHUB_SHA", ""),
        "runNumber": os.environ.get("GITHUB_RUN_NUMBER", ""),
    }
    page = write_page(home, facts)
    env = browser_environment(system, build, home)

    mode = "window"
    why = ""
    try:
        if arguments.only == "headless":
            raise RuntimeError("not asked for")
        target, width, height = picture_of_window(system, browser, page, home, out, debug, env)
    except Exception as error:  # noqa: BLE001
        why = str(error)
        say(f"No picture of the window: {why}")
        mode = "headless"
        try:
            target, width, height = picture_without_window(system, browser, page, home, out, env)
        except Exception as second:  # noqa: BLE001
            say(f"::warning title=Picture::No picture of Oxide on {NAMES[system]}: {why}; and without a window: {second}")
            return

    facts.update(
        {
            "takenAt": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "mode": mode,
            "file": target.name,
            "width": width,
            "height": height,
            "title": f"Oxide on {NAMES[system]}",
            "system": platform.platform(),
        }
    )
    (out / "proof.json").write_text(json.dumps(facts, indent=2), encoding="utf-8")
    size = target.stat().st_size
    how = "its window on this runner's screen" if mode == "window" else f"the page drawn without a window ({why})"
    say(f"::notice title=Picture::Oxide on {NAMES[system]}: {how}. {target.name}, {width} x {height}, {size // 1024} KB")
    if size > 1_400_000:
        say(f"::warning title=Picture::{target.name} is {size // 1024} KB; Oxide Operations takes pictures up to 1,500 KB")


if __name__ == "__main__":
    try:
        main()
    except Exception as error:  # noqa: BLE001
        say(f"::warning title=Picture::{error}")
    sys.exit(0)
