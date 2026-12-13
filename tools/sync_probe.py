"""AV sync probe: PotPlayer window luma via PrintWindow plus WASAPI loopback.

Both signals share one perf_counter clock, so flash/beep onsets can be compared
without a screen recorder or a quiet desktop. Requires the `soundcard` package.

Usage:
    python tools/sync_probe.py SECONDS "5:R,9:L,13:P" OUT.json

Actions: R right seek, L left seek, P toggle pause. Windows whose title contains
"PotPlayer" are located automatically.
"""
import ctypes
import json
import sys
import threading
import time
from ctypes import wintypes

import numpy as np

sys.path.insert(0, "build-samples")
import soundcard as sc

user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [("biSize", wintypes.DWORD), ("biWidth", wintypes.LONG), ("biHeight", wintypes.LONG),
                ("biPlanes", wintypes.WORD), ("biBitCount", wintypes.WORD),
                ("biCompression", wintypes.DWORD), ("biSizeImage", wintypes.DWORD),
                ("biXPelsPerMeter", wintypes.LONG), ("biYPelsPerMeter", wintypes.LONG),
                ("biClrUsed", wintypes.DWORD), ("biClrImportant", wintypes.DWORD)]


class BITMAPINFO(ctypes.Structure):
    _fields_ = [("bmiHeader", BITMAPINFOHEADER), ("bmiColors", wintypes.DWORD * 3)]


user32.PrintWindow.argtypes = [wintypes.HWND, wintypes.HDC, wintypes.UINT]
user32.PrintWindow.restype = wintypes.BOOL
user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


def find_window(needle="PotPlayer"):
    found = []

    def callback(hwnd, _):
        length = user32.GetWindowTextLengthW(hwnd)
        if length:
            buffer = ctypes.create_unicode_buffer(length + 1)
            user32.GetWindowTextW(hwnd, buffer, length + 1)
            if needle.lower() in buffer.value.lower():
                found.append(hwnd)
        return True

    user32.EnumWindows(WNDENUMPROC(callback), 0)
    return found[0] if found else None


def send_key(vk):
    user32.keybd_event(vk, 0, 0, 0)
    time.sleep(0.05)
    user32.keybd_event(vk, 0, 2, 0)


def main():
    args = list(sys.argv[1:])
    output = "sync_probe.json"
    if args and args[-1].endswith(".json"):
        output = args.pop()
    seconds = float(args[0]) if args else 20.0
    schedule = []
    if len(args) > 1 and args[1]:
        for item in args[1].split(","):
            when, action = item.split(":")
            schedule.append((float(when), action.upper()))

    hwnd = find_window()
    if not hwnd:
        print("potplayer window not found")
        return 1
    rect = wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(rect))
    width, height = rect.right - rect.left, rect.bottom - rect.top
    screen = user32.GetDC(hwnd)
    dc = gdi32.CreateCompatibleDC(screen)
    bmp = gdi32.CreateCompatibleBitmap(screen, width, height)
    info = BITMAPINFO()
    info.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    info.bmiHeader.biWidth = width
    info.bmiHeader.biHeight = -height
    info.bmiHeader.biPlanes = 1
    info.bmiHeader.biBitCount = 32
    info.bmiHeader.biCompression = 0
    buffer = ctypes.create_string_buffer(width * height * 4)

    speaker = sc.default_speaker()
    mic = sc.get_microphone(id=str(speaker.name), include_loopback=True)
    audio = {"t0": 0.0, "block": 0.01, "rms": []}
    stop = threading.Event()

    def record():
        with mic.recorder(samplerate=48000, channels=2) as recorder:
            audio["t0"] = time.perf_counter()
            while not stop.is_set():
                data = recorder.record(numframes=480)
                audio["rms"].append(float(np.sqrt(np.mean(data.astype(np.float64) ** 2))))

    thread = threading.Thread(target=record)
    thread.start()
    time.sleep(0.2)

    luma = []
    started = time.perf_counter()
    pending = list(schedule)
    next_frame = started
    while True:
        now = time.perf_counter()
        if now - started >= seconds:
            break
        while pending and now - started >= pending[0][0]:
            action = pending.pop(0)[1]
            user32.SetForegroundWindow(hwnd)
            send_key({"R": 0x27, "L": 0x25, "P": 0x20}.get(action, 0x27))
        gdi32.SelectObject(dc, bmp)
        if user32.PrintWindow(hwnd, dc, 2):
            if gdi32.GetDIBits(dc, bmp, 0, height, buffer, ctypes.byref(info), 0):
                frame = np.frombuffer(buffer, dtype=np.uint8).reshape(height, width, 4)
                luma.append([now - started, float(frame[:, :, :3].mean())])
        next_frame += 1.0 / 60.0
        if next_frame > time.perf_counter():
            time.sleep(next_frame - time.perf_counter())
    stop.set()
    thread.join()
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(dc)
    user32.ReleaseDC(hwnd, screen)
    json.dump({"luma": luma, "audio": audio, "seconds": seconds, "probe_start": started,
               "schedule": schedule}, open(output, "w"))
    print("frames", len(luma), "audio_blocks", len(audio["rms"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
