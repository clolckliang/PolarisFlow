import ctypes, json, sys, time, threading
sys.path.insert(0, "build-samples")
from ctypes import wintypes
import numpy as np, soundcard as sc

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

user32.FindWindowW.restype = wintypes.HWND
user32.PrintWindow.argtypes = [wintypes.HWND, wintypes.HDC, wintypes.UINT]
user32.PrintWindow.restype = wintypes.BOOL
user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]

def capture_mean(hwnd, dc, bmp, info, width, height, buffer):
    gdi32.SelectObject(dc, bmp)
    if not user32.PrintWindow(hwnd, dc, 2):
        return None
    got = gdi32.GetDIBits(dc, bmp, 0, height, buffer, ctypes.byref(info), 0)
    if not got:
        return None
    arr = np.frombuffer(buffer, dtype=np.uint8).reshape(height, width, 4)
    return float(arr[:, :, :3].mean())

def main():
    title = "syncflash40.mp4 - PotPlayer"
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 20.0
    output = sys.argv[3] if len(sys.argv) > 3 else "sync_probe.json"
    seeks = [float(x) for x in sys.argv[2].split(",")] if len(sys.argv) > 2 and sys.argv[2] else []
    hwnd = user32.FindWindowW(None, title)
    if not hwnd:
        print("window not found"); return 1
    rect = wintypes.RECT(); user32.GetWindowRect(hwnd, ctypes.byref(rect))
    width, height = rect.right - rect.left, rect.bottom - rect.top
    print("window", width, height)
    hdc_screen = user32.GetDC(hwnd)
    dc = gdi32.CreateCompatibleDC(hdc_screen)
    bmp = gdi32.CreateCompatibleBitmap(hdc_screen, width, height)
    info = BITMAPINFO(); info.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    info.bmiHeader.biWidth = width; info.bmiHeader.biHeight = -height
    info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = 0
    buffer = ctypes.create_string_buffer(width * height * 4)

    spk = sc.default_speaker()
    mic = sc.get_microphone(id=str(spk.name), include_loopback=True)
    audio = {"t0": 0.0, "block": 0.01, "rms": []}
    stop = threading.Event()

    def record():
        with mic.recorder(samplerate=48000, channels=2) as rec:
            audio["t0"] = time.perf_counter()
            while not stop.is_set():
                data = rec.record(numframes=480)
                audio["rms"].append(float(np.sqrt(np.mean(data.astype(np.float64) ** 2))))
    thread = threading.Thread(target=record); thread.start()
    time.sleep(0.2)

    luma = []
    started = time.perf_counter()
    next_seek = list(seeks)
    last = 0.0
    while True:
        now = time.perf_counter()
        if now - started >= seconds:
            break
        if next_seek and now - started >= next_seek[0]:
            next_seek.pop(0)
            user32.SetForegroundWindow(hwnd)
            vk = 0x27 if (len(seeks) - len(next_seek)) <= 2 else 0x25
            user32.keybd_event(vk, 0, 0, 0); time.sleep(0.05); user32.keybd_event(vk, 0, 2, 0)
        value = capture_mean(hwnd, dc, bmp, info, width, height, buffer)
        if value is not None:
            luma.append([now - started, value])
        target = last + 1.0 / 60.0
        if target > time.perf_counter():
            time.sleep(target - time.perf_counter())
        last = max(target, time.perf_counter())
    stop.set(); thread.join()
    gdi32.DeleteObject(bmp); gdi32.DeleteDC(dc); user32.ReleaseDC(hwnd, hdc_screen)
    json.dump({"luma": luma, "audio": audio, "seconds": seconds, "seeks": seeks, "probe_start": started},
              open(output, "w"))
    print("frames", len(luma), "audio_blocks", len(audio["rms"]))
    return 0

sys.exit(main())



