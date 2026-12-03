#!/usr/bin/env python3
"""How often the picture on one monitor changes, as Windows' window manager sends it there.

The frames a browser hands to Windows are not yet frames on the monitor: the window manager shows a frame only once
the GPU has finished it, and shows the newest one where several are ready. This counts what came out the other end.

Windows tells a program that asks (Desktop Duplication, the interface that screen recorders use) each time the window
manager has composed a new picture for a monitor, with the time it was presented and the area that changed. Only
those are read here. The picture itself is never copied, mapped or looked at, and nothing is kept of it.

    python Fork/bench/on-screen.py DISPLAY2             two seconds, one line of text
    python Fork/bench/on-screen.py DISPLAY2 5           five seconds
    python Fork/bench/on-screen.py DISPLAY2 --log FILE  until stopped: a line per change, for run-suite.ps1 -OnScreen

The monitor is named by the end of its device name, as for run-suite.ps1. A line of the log has the time of the
change in nanoseconds on the clock that time.perf_counter_ns() reads, how many pictures Windows made since the line
before, how many pixels changed, and how many microseconds after the change this was told of it.

Use a monitor that shows nothing but the window that is measured: every window on it counts, and so does the taskbar's
clock. The mouse pointer does not.
"""

import ctypes
import statistics
import sys
import time
import uuid

from ctypes import wintypes

DXGI_ERROR_ACCESS_LOST = 0x887A0026
DXGI_ERROR_WAIT_TIMEOUT = 0x887A0027
DXGI_ERROR_NOT_FOUND = 0x887A0002
D3D_DRIVER_TYPE_UNKNOWN = 0
D3D11_SDK_VERSION = 7


class GUID(ctypes.Structure):
    _fields_ = [
        ("Data1", ctypes.c_uint32),
        ("Data2", ctypes.c_uint16),
        ("Data3", ctypes.c_uint16),
        ("Data4", ctypes.c_ubyte * 8),
    ]


class DXGI_OUTPUT_DESC(ctypes.Structure):
    _fields_ = [
        ("DeviceName", ctypes.c_wchar * 32),
        ("DesktopCoordinates", wintypes.RECT),
        ("AttachedToDesktop", wintypes.BOOL),
        ("Rotation", ctypes.c_int),
        ("Monitor", ctypes.c_void_p),
    ]


class DXGI_OUTDUPL_FRAME_INFO(ctypes.Structure):
    _fields_ = [
        ("LastPresentTime", ctypes.c_int64),
        ("LastMouseUpdateTime", ctypes.c_int64),
        ("AccumulatedFrames", ctypes.c_uint),
        ("RectsCoalesced", wintypes.BOOL),
        ("ProtectedContentMaskedOut", wintypes.BOOL),
        ("PointerPositionX", ctypes.c_long),
        ("PointerPositionY", ctypes.c_long),
        ("PointerVisible", wintypes.BOOL),
        ("TotalMetadataBufferSize", ctypes.c_uint),
        ("PointerShapeBufferSize", ctypes.c_uint),
    ]


def guid(text):
    return GUID.from_buffer_copy(uuid.UUID(text).bytes_le)


def method(pointer, index, *argument_types):
    """The method at the index of the COM object's table, which answers an HRESULT as an unsigned number."""
    table = ctypes.cast(pointer, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    function = ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p, *argument_types)(table[index])
    return lambda *arguments: function(pointer, *arguments)


def release(pointer):
    if pointer:
        method(pointer, 2)()


def failed(result):
    return result & 0x80000000


class Monitor:
    """The changes of the picture on one monitor."""

    def __init__(self, name):
        dxgi = ctypes.WinDLL("dxgi")
        d3d11 = ctypes.WinDLL("d3d11")
        dxgi.CreateDXGIFactory1.argtypes = [ctypes.POINTER(GUID), ctypes.POINTER(ctypes.c_void_p)]
        dxgi.CreateDXGIFactory1.restype = ctypes.c_ulong
        d3d11.D3D11CreateDevice.argtypes = [
            ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_uint, ctypes.c_void_p, ctypes.c_uint,
            ctypes.c_uint, ctypes.POINTER(ctypes.c_void_p), ctypes.c_void_p, ctypes.c_void_p,
        ]
        d3d11.D3D11CreateDevice.restype = ctypes.c_ulong

        factory = ctypes.c_void_p()
        if failed(dxgi.CreateDXGIFactory1(ctypes.byref(guid("770aae78-f26f-4dba-a829-253c83d1b387")), ctypes.byref(factory))):
            raise OSError("DXGI is not available.")

        self.device = ctypes.c_void_p()
        self.output = ctypes.c_void_p()
        self.duplication = ctypes.c_void_p()
        names = []
        adapter_index = 0
        while not self.output:
            adapter = ctypes.c_void_p()
            # IDXGIFactory1::EnumAdapters1
            if failed(method(factory, 12, ctypes.c_uint, ctypes.POINTER(ctypes.c_void_p))(adapter_index, ctypes.byref(adapter))):
                break
            adapter_index += 1
            output_index = 0
            while not self.output:
                output = ctypes.c_void_p()
                # IDXGIAdapter::EnumOutputs
                if failed(method(adapter, 7, ctypes.c_uint, ctypes.POINTER(ctypes.c_void_p))(output_index, ctypes.byref(output))):
                    break
                output_index += 1
                description = DXGI_OUTPUT_DESC()
                # IDXGIOutput::GetDesc
                method(output, 7, ctypes.POINTER(DXGI_OUTPUT_DESC))(ctypes.byref(description))
                names.append(description.DeviceName)
                if not description.DeviceName.upper().endswith(name.upper()):
                    release(output)
                    continue
                self.name = description.DeviceName
                rect = description.DesktopCoordinates
                self.width = rect.right - rect.left
                self.height = rect.bottom - rect.top
                output1 = ctypes.c_void_p()
                # IDXGIOutput1, which has DuplicateOutput
                result = method(output, 0, ctypes.POINTER(GUID), ctypes.POINTER(ctypes.c_void_p))(
                    ctypes.byref(guid("00cddea8-939b-4b83-a340-a685226666cc")), ctypes.byref(output1))
                release(output)
                if failed(result):
                    raise OSError("This Windows has no Desktop Duplication.")
                self.output = output1
                # A device on the adapter that the monitor is plugged into, which draws nothing.
                if failed(d3d11.D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, None, 0, None, 0, D3D11_SDK_VERSION,
                                                  ctypes.byref(self.device), None, None)):
                    raise OSError("No Direct3D 11 device could be made for the monitor's GPU.")
            release(adapter)
        release(factory)
        if not self.output:
            raise OSError(f"No monitor matches '{name}'. There are: {', '.join(names)}")
        self.duplicate()

    def duplicate(self):
        release(self.duplication)
        self.duplication = ctypes.c_void_p()
        # IDXGIOutput1::DuplicateOutput
        result = method(self.output, 22, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p))(
            self.device, ctypes.byref(self.duplication))
        if failed(result):
            self.duplication = ctypes.c_void_p()
            raise OSError(f"Windows does not tell about changes on {self.name} (error {result:#010x}).")

    def duplicate_again(self):
        """Asks anew after the monitor's mode changed, or another desktop came to the front (a lock screen, a prompt
        for rights). Windows may refuse for a while, and the next change is then asked for again.
        """
        time.sleep(0.2)
        try:
            self.duplicate()
        except OSError:
            pass

    def next_change(self, timeout_ms=100):
        """The next change of the picture: (ticks of the performance counter, pictures since, pixels changed).

        None where nothing but the mouse pointer changed in the time.
        """
        if not self.duplication:
            self.duplicate_again()
            return None
        info = DXGI_OUTDUPL_FRAME_INFO()
        resource = ctypes.c_void_p()
        # IDXGIOutputDuplication::AcquireNextFrame
        result = method(self.duplication, 8, ctypes.c_uint, ctypes.POINTER(DXGI_OUTDUPL_FRAME_INFO),
                        ctypes.POINTER(ctypes.c_void_p))(timeout_ms, ctypes.byref(info), ctypes.byref(resource))
        if result == DXGI_ERROR_WAIT_TIMEOUT:
            return None
        if result == DXGI_ERROR_ACCESS_LOST:
            self.duplicate_again()
            return None
        if failed(result):
            raise OSError(f"Windows stopped telling about changes on {self.name} (error {result:#010x}).")

        changed_pixels = 0
        if info.LastPresentTime and info.TotalMetadataBufferSize:
            rects = (wintypes.RECT * (info.TotalMetadataBufferSize // ctypes.sizeof(wintypes.RECT) + 1))()
            needed = ctypes.c_uint()
            # IDXGIOutputDuplication::GetFrameDirtyRects
            if not failed(method(self.duplication, 9, ctypes.c_uint, ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint))(
                    ctypes.sizeof(rects), rects, ctypes.byref(needed))):
                for rect in rects[:needed.value // ctypes.sizeof(wintypes.RECT)]:
                    changed_pixels += (rect.right - rect.left) * (rect.bottom - rect.top)
        # NB: The picture is handed back without being read.
        release(resource)
        # IDXGIOutputDuplication::ReleaseFrame
        method(self.duplication, 14)()
        if not info.LastPresentTime:
            return None
        return info.LastPresentTime, info.AccumulatedFrames, changed_pixels


def ticks_per_second():
    frequency = ctypes.c_int64()
    ctypes.WinDLL("kernel32").QueryPerformanceFrequency(ctypes.byref(frequency))
    return frequency.value


def main():
    arguments = [argument for argument in sys.argv[1:] if not argument.startswith("--")]
    if not arguments:
        print(__doc__)
        return 1
    try:
        monitor = Monitor(arguments[0])
    except OSError as error:
        print(error, file=sys.stderr)
        return 1
    frequency = ticks_per_second()

    if "--log" in sys.argv:
        with open(arguments[1], "w", encoding="utf-8") as log:
            log.write(f"# {monitor.name} {monitor.width} {monitor.height}\n")
            log.flush()
            while True:
                change = monitor.next_change()
                if change:
                    ticks, pictures, changed_pixels = change
                    changed_at = ticks * 1_000_000_000 // frequency
                    told_after = (time.perf_counter_ns() - changed_at) // 1000
                    log.write(f"{changed_at} {pictures} {changed_pixels} {told_after}\n")
                    log.flush()

    seconds = float(arguments[1]) if len(arguments) > 1 else 2.0
    # The first answer is the picture as it is, not a change.
    monitor.next_change(0)
    times = []
    pictures_made = 0
    start = time.perf_counter()
    while time.perf_counter() - start < seconds:
        change = monitor.next_change()
        if change:
            times.append(change[0] / frequency * 1000)
            pictures_made += change[1]
    elapsed = time.perf_counter() - start
    if len(times) < 2:
        print(f"The picture on {monitor.name} changed {pictures_made} times in {elapsed:.1f} seconds.")
        return 0
    gaps = sorted(after - before for before, after in zip(times, times[1:]))
    print(f"The picture on {monitor.name} changed {pictures_made / elapsed:.1f} times a second: "
          f"{statistics.median(gaps):.2f} ms between changes at the median, "
          f"{gaps[min(int(len(gaps) * 0.99), len(gaps) - 1)]:.2f} ms at 99%, {gaps[-1]:.2f} ms at the longest"
          + (f"; {pictures_made - len(times)} changes came too close together to be timed." if pictures_made > len(times) else "."))
    return 0


if __name__ == "__main__":
    sys.exit(main())
