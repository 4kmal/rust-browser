r"""Turns the mouse wheel over a browser window, at a steady rate, without touching the mouse.

    python wheel.py [--exe <path of the browser's program>] [--seconds 20] [--notches 10] [--delta 120]
                    [--at 0.5,0.6] [--bounce 8] [--wait 20]

Windows hands a window its wheel turns as messages that say where the pointer was. This posts such messages to the
window of the browser under test, as if the pointer were over a point of it (--at, as parts of the window's width and
height), so the turns take the way a user's do from the window on: nothing of the page is asked to scroll itself. The
pointer stays where the user has it, and no other window is sent anything.

--notches is how many turns a second, and --delta how far each goes: 120 is one notch of a wheel, and a wheel that
turns freely, or a touchpad, sends smaller ones more often. --bounce turns the other way after that many seconds, and
back again, so that a page of any length will do; 0 keeps to one way.

The window is the first visible one of a process that runs --exe: by default the development build
(Build\release\bin\ladybird.exe), never another browser on the PC. It is waited for, for --wait seconds, so
this can be started beside the browser. Prints what it sent, and from when to when by the performance counter, which
is the time of refreshes.py and of the browser's own logs.
"""
import argparse
import ctypes
import ctypes.wintypes as wintypes
import pathlib
import sys
import time

user32 = ctypes.WinDLL('user32', use_last_error=True)
kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)

WM_MOUSEWHEEL = 0x020A
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000

user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.PostMessageW.restype = wintypes.BOOL
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
kernel32.QueryFullProcessImageNameW.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR,
                                                ctypes.POINTER(wintypes.DWORD)]
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]


def program_of(process_id):
    handle = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, process_id)
    if not handle:
        return None
    try:
        buffer = ctypes.create_unicode_buffer(1024)
        size = wintypes.DWORD(len(buffer))
        if not kernel32.QueryFullProcessImageNameW(handle, 0, buffer, ctypes.byref(size)):
            return None
        return buffer.value
    finally:
        kernel32.CloseHandle(handle)


def performance_counter_ns():
    """The time that refreshes.py and the browser's own logs go by."""
    ticks, frequency = ctypes.c_int64(), ctypes.c_int64()
    kernel32.QueryPerformanceCounter(ctypes.byref(ticks))
    kernel32.QueryPerformanceFrequency(ctypes.byref(frequency))
    return ticks.value * 1_000_000_000 // frequency.value


def windows_of(program):
    wanted = str(pathlib.Path(program).resolve()).lower()
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def each(window, _):
        if not user32.IsWindowVisible(window) or user32.GetWindowTextLengthW(window) == 0:
            return True
        process_id = wintypes.DWORD()
        user32.GetWindowThreadProcessId(window, ctypes.byref(process_id))
        path = program_of(process_id.value)
        if path and str(pathlib.Path(path).resolve()).lower() == wanted:
            rect = wintypes.RECT()
            user32.GetWindowRect(window, ctypes.byref(rect))
            if rect.right - rect.left >= 200 and rect.bottom - rect.top >= 200:
                found.append((window, rect))
        return True

    user32.EnumWindows(each, 0)
    return found


def main():
    default_program = pathlib.Path(__file__).resolve().parents[2] / 'Build' / 'release' / 'bin' / 'ladybird.exe'
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', default=str(default_program))
    parser.add_argument('--seconds', type=float, default=20)
    parser.add_argument('--notches', type=float, default=10, help='turns a second')
    parser.add_argument('--delta', type=int, default=120, help='how far each turn goes; 120 is one notch')
    parser.add_argument('--at', default='0.5,0.6', help='where in the window the pointer is said to be')
    parser.add_argument('--bounce', type=float, default=8, help='seconds one way before turning round; 0 for never')
    parser.add_argument('--wait', type=float, default=20, help='seconds to wait for the window to appear')
    arguments = parser.parse_args()

    waited_since = time.perf_counter()
    windows = windows_of(arguments.exe)
    while not windows and time.perf_counter() - waited_since < arguments.wait:
        time.sleep(0.25)
        windows = windows_of(arguments.exe)
    if not windows:
        sys.exit(f'No visible window of {arguments.exe}.')
    window = windows[0][0]
    across, down = (float(part) for part in arguments.at.split(','))
    rect = wintypes.RECT()
    x = y = 0

    interval = 1.0 / arguments.notches
    began = time.perf_counter()
    began_ns = performance_counter_ns()
    sent = 0
    refused = 0
    while True:
        elapsed = time.perf_counter() - began
        if elapsed >= arguments.seconds:
            break
        towards_the_end = arguments.bounce <= 0 or int(elapsed / arguments.bounce) % 2 == 0
        # Away from the user, which a positive turn is, scrolls a page up.
        turn = -arguments.delta if towards_the_end else arguments.delta
        # The window may have been moved since the last turn, as a script that puts it on a monitor does.
        if not user32.GetWindowRect(window, ctypes.byref(rect)):
            break
        x = int(rect.left + (rect.right - rect.left) * across)
        y = int(rect.top + (rect.bottom - rect.top) * down)
        where = ((y & 0xFFFF) << 16) | (x & 0xFFFF)
        if user32.PostMessageW(window, WM_MOUSEWHEEL, (turn & 0xFFFF) << 16, where):
            sent += 1
        else:
            refused += 1
        due = began + (sent + refused) * interval
        pause = due - time.perf_counter()
        if pause > 0:
            time.sleep(pause)
    print(f'{sent} turns of {arguments.delta} in {arguments.seconds:g} s, the last at ({x}, {y}) of a window '
          f'{rect.right - rect.left} x {rect.bottom - rect.top}' + (f', {refused} refused' if refused else ''))
    print(f'from {began_ns} to {performance_counter_ns()} ns of the performance counter')


if __name__ == '__main__':
    main()
