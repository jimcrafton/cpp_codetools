"""Times codetools, VS Code and Visual Studio the same way: each editor is a black box, given real keys, and timed until the
pixels of its text change. See docs/benchmarks.md, "Against other editors".

    python editor_bench.py open  codetools vscode vs --sizes tiny 2mb 10mb 50mb     opening and memory; sends no input
    python editor_bench.py full  codetools vscode vs --sizes 2mb 10mb --rounds 2    that and typing, scrolling, jumping
    python editor_bench.py comment codetools --sizes 10mb                           /* typed on line 1, and typing right after it
    python editor_bench.py prepare vs                                               opens it once, to answer its first-run questions
    python editor_bench.py table <results folder>                                   the results as Markdown

"full" and "comment" take the mouse and keyboard: leave them alone. They stop when they see anyone else's input, and send a key only while the
editor they started is in front. Editors run on their own settings and on temporary copies of the files; they are ended, not closed.

Needs: pip install pillow psutil
"""
import argparse
import ctypes
import json
import os
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from ctypes import wintypes as w
from pathlib import Path

import psutil
from PIL import Image, ImageChops

REPO = Path(__file__).resolve().parents[3]
WORK = REPO / "out" / "editor-bench"   # not in git
SIZES = {"tiny": 0, "2mb": 2, "10mb": 10, "20mb": 20, "50mb": 50}
WINDOW = (60, 40, 1600, 1000)          # x, y, width, height on the primary screen
CODE_AT = {"codetools": 0.25, "vscode": 0.07, "vs": 0.055}   # where the code starts, of the window's width
OPEN_LIMIT_S = 120
KEY_LIMIT_S = 15
QUIET_S = 2.0                          # no work for this long: it has settled
KEY_GAP_S = 0.25
BUSY_SHARE = 0.2                       # of one core; CPU time comes in ticks of 16 ms, 6% of the 250 ms looked at
ABOVE_TEXT = 110                       # tabs, path bars and notices are above this, line 6 of the file below it

user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32")
kernel32 = ctypes.WinDLL("kernel32")
user32.SetProcessDpiAwarenessContext.argtypes = [ctypes.c_void_p]
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
user32.GetDC.restype = ctypes.c_void_p
user32.GetDC.argtypes = [w.HWND]
for name, args, result in (
        ("CreateCompatibleDC", [ctypes.c_void_p], ctypes.c_void_p),
        ("SelectObject", [ctypes.c_void_p, ctypes.c_void_p], ctypes.c_void_p),
        ("DeleteObject", [ctypes.c_void_p], w.BOOL),
        ("CreateDIBSection", [ctypes.c_void_p, ctypes.c_void_p, w.UINT, ctypes.POINTER(ctypes.c_void_p), w.HANDLE, w.DWORD], ctypes.c_void_p),
        ("BitBlt", [ctypes.c_void_p] + [ctypes.c_int] * 4 + [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, w.DWORD], w.BOOL)):
    getattr(gdi32, name).argtypes = args
    getattr(gdi32, name).restype = result
user32.SetWindowPos.argtypes = [w.HWND, w.HWND] + [ctypes.c_int] * 4 + [w.UINT]
user32.GetAncestor.argtypes = [w.HWND, w.UINT]
user32.GetAncestor.restype = w.HWND
user32.GetForegroundWindow.restype = w.HWND
user32.WindowFromPoint.argtypes = [w.POINT]
user32.WindowFromPoint.restype = w.HWND
ENUM = ctypes.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)


class Stop(Exception):
    """Not safe, or not possible, to go on."""


# ---- The screen --------------------------------------------------------------------------------------------------------

class Grabber:
    """Copies one rectangle of the screen, again and again."""

    def __init__(self, x, y, width, height):
        self.at = (int(x), int(y))
        self.size = (int(width), int(height))
        header = (ctypes.c_byte * 40)()
        ctypes.cast(header, ctypes.POINTER(w.DWORD))[0] = 40
        ctypes.cast(ctypes.byref(header, 4), ctypes.POINTER(ctypes.c_long))[0] = self.size[0]
        ctypes.cast(ctypes.byref(header, 8), ctypes.POINTER(ctypes.c_long))[0] = -self.size[1]
        ctypes.cast(ctypes.byref(header, 12), ctypes.POINTER(w.WORD))[0] = 1
        ctypes.cast(ctypes.byref(header, 14), ctypes.POINTER(w.WORD))[0] = 32
        self.screen = user32.GetDC(None)
        self.dc = gdi32.CreateCompatibleDC(self.screen)
        self.bits = ctypes.c_void_p()
        self.bitmap = gdi32.CreateDIBSection(self.dc, header, 0, ctypes.byref(self.bits), None, 0)
        if not self.bitmap:
            raise Stop("no bitmap to copy the screen to")
        self.old = gdi32.SelectObject(self.dc, self.bitmap)

    def grab(self):
        gdi32.BitBlt(self.dc, 0, 0, *self.size, self.screen, *self.at, 0x00CC0020)
        gdi32.GdiFlush()
        data = ctypes.string_at(self.bits, self.size[0] * self.size[1] * 4)
        return Image.frombytes("RGB", self.size, data, "raw", "BGRX")

    def close(self):
        gdi32.SelectObject(self.dc, self.old)
        gdi32.DeleteObject(self.bitmap)
        gdi32.DeleteDC(ctypes.c_void_p(self.dc))
        user32.ReleaseDC(None, ctypes.c_void_p(self.screen))


def differences(a, b):
    return ImageChops.difference(a, b).convert("L").point(lambda v: 255 if v > 24 else 0)


def changed(a, b):
    """Whether more than a caret blinking is different."""
    box = differences(a, b).getbbox()
    return box is not None and box[2] - box[0] > 5


def ink(image):
    """The text's pixels: what differs from the most common shade."""
    gray = image.convert("L")
    counts = gray.histogram()
    paper = counts.index(max(counts))
    return gray.point(lambda v: 255 if abs(v - paper) > 50 else 0, "1")


def count(mask):
    return mask.convert("L").histogram()[255]


# ---- Input -------------------------------------------------------------------------------------------------------------

class KEYBDINPUT(ctypes.Structure):
    _fields_ = [("vk", w.WORD), ("scan", w.WORD), ("flags", w.DWORD), ("time", w.DWORD), ("extra", ctypes.c_size_t)]


class MOUSEINPUT(ctypes.Structure):
    _fields_ = [("dx", w.LONG), ("dy", w.LONG), ("data", w.DWORD), ("flags", w.DWORD), ("time", w.DWORD), ("extra", ctypes.c_size_t)]


class INPUT(ctypes.Structure):
    class Of(ctypes.Union):
        _fields_ = [("ki", KEYBDINPUT), ("mi", MOUSEINPUT)]
    _anonymous_ = ["of"]
    _fields_ = [("type", w.DWORD), ("of", Of)]


class LASTINPUT(ctypes.Structure):
    _fields_ = [("size", w.UINT), ("time", w.DWORD)]


EXTENDED = {0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28}
VK = {"enter": 0x0D, "pagedown": 0x22, "end": 0x23, "home": 0x24, "escape": 0x1B, "down": 0x28, "up": 0x26, "divide": 0x6F, "multiply": 0x6A}
CTRL = 0x11


def last_input():
    info = LASTINPUT(ctypes.sizeof(LASTINPUT), 0)
    user32.GetLastInputInfo(ctypes.byref(info))
    return info.time


def tick():
    return kernel32.GetTickCount() & 0xFFFFFFFF


class Hands:
    """The mouse and keyboard, as long as nobody else uses them and `editor` is in front."""

    def __init__(self, editor):
        self.editor = editor
        self.sent = None
        self.wait_for_nobody()

    def wait_for_nobody(self):
        limit = time.perf_counter() + 60
        while tick() - last_input() < 1500:
            if time.perf_counter() > limit:
                raise Stop("someone is using the mouse or keyboard")
            time.sleep(0.1)
        self.sent = last_input()

    def check(self):
        # Our own input's time can come a moment after it was sent.
        if last_input() - self.sent > 40:
            raise Stop("someone else used the mouse or keyboard")

    def send(self, inputs):
        self.check()
        if not self.editor.in_front():
            raise Stop(f"{self.editor.name} is not in front")
        array = (INPUT * len(inputs))(*inputs)
        self.sent = tick()
        if user32.SendInput(len(inputs), array, ctypes.sizeof(INPUT)) != len(inputs):
            raise Stop("the input was not accepted")

    @staticmethod
    def _key(vk, up):
        flags = (2 if up else 0) | (1 if vk in EXTENDED else 0)
        return INPUT(type=1, ki=KEYBDINPUT(vk, user32.MapVirtualKeyW(vk, 0), flags, 0, 0))

    def key(self, vk, ctrl=False):
        keys = [self._key(vk, False), self._key(vk, True)]
        if ctrl:
            keys = [self._key(CTRL, False)] + keys + [self._key(CTRL, True)]
        self.send(keys)

    def letter(self):
        self.key(ord("X"))

    @staticmethod
    def mouse(flags, x=0, y=0, data=0):
        width, height = user32.GetSystemMetrics(0), user32.GetSystemMetrics(1)
        return INPUT(type=0, mi=MOUSEINPUT(int(x * 65535 / (width - 1)), int(y * 65535 / (height - 1)), data & 0xFFFFFFFF, flags, 0, 0))

    def move(self, x, y):
        self.send([self.mouse(0x8001, x, y)])

    def click(self, x, y):
        if not self.editor.owns_point(x, y):
            raise Stop(f"something covers {self.editor.name}")
        self.move(x, y)
        time.sleep(0.05)
        self.send([self.mouse(0x0002), self.mouse(0x0004)])

    def wheel_down(self):
        self.send([self.mouse(0x0800, data=-120)])


# ---- The editors -------------------------------------------------------------------------------------------------------

def newest(paths):
    found = [p for p in paths if p.exists()]
    return max(found, key=lambda p: p.stat().st_mtime) if found else None


def executable(name):
    chosen = os.environ.get({"codetools": "CT_EXE", "vscode": "CODE_EXE", "vs": "VS_EXE"}[name])
    if chosen:
        return Path(chosen)
    if name == "codetools":
        return REPO / "out/ninja/ninja-release/codetools.exe"
    if name == "vscode":
        return newest([Path(os.environ["LOCALAPPDATA"]) / "Programs/Microsoft VS Code/Code.exe", Path("C:/Program Files/Microsoft VS Code/Code.exe")])
    installed = Path("C:/Program Files/Microsoft Visual Studio")
    return (newest(list(installed.glob("*/[CPE]*/Common7/IDE/devenv.exe")))   # Community, Professional, Enterprise
            or newest(list(installed.glob("*/*/Common7/IDE/devenv.exe"))))


CODETOOLS_SETTINGS = os.environ.get("CT_SETTINGS", "{}")   # what its settings.json5 says

VSCODE_SETTINGS = {
    "window.restoreWindows": "none", "workbench.startupEditor": "none", "update.mode": "none", "telemetry.telemetryLevel": "off",
    "workbench.secondarySideBar.defaultVisibility": "hidden", "extensions.ignoreRecommendations": True,
    "security.workspace.trust.enabled": False, "workbench.tips.enabled": False,
}


class Editor:
    def __init__(self, name, source):
        self.name = name
        self.exe = executable(name)
        if self.exe is None or not self.exe.exists():
            raise Stop(f"{name} was not found; set its path (CT_EXE, CODE_EXE or VS_EXE)")
        self.folder = Path(tempfile.mkdtemp(prefix=f"editor_bench_{name}_"))
        self.process = None
        self.tree = {}
        self.window = None
        self.source = source

    def arguments(self):
        project = self.folder / "project"
        project.mkdir()
        file = project / "big.cpp"
        shutil.copyfile(self.source, file)
        if self.name == "codetools":
            (project / ".codetools").mkdir()
            (project / ".codetools/workspace.json5").write_text('{ tabs: [{ path: "big.cpp" }], activeTab: 0 }')
            (self.folder / "settings.json5").write_text(CODETOOLS_SETTINGS)
            return [project, "--session", self.folder / "session.json5", "--settings", self.folder / "settings.json5", "--no-mcp"]
        if self.name == "vscode":
            settings = self.folder / "user/User/settings.json"
            settings.parent.mkdir(parents=True)
            settings.write_text(json.dumps(VSCODE_SETTINGS))
            return ["--user-data-dir", self.folder / "user", "--extensions-dir", self.folder / "extensions", "--new-window", "--skip-welcome",
                    "--skip-release-notes", "--disable-telemetry", "--disable-workspace-trust", file]
        return ["/rootsuffix", "EditorBench", "/nosplash", file]

    def start(self):
        command = [str(self.exe)] + [str(a) for a in self.arguments()]
        environment = {k: v for k, v in os.environ.items() if not k.startswith(("VSCODE_", "ELECTRON_"))}
        began = time.perf_counter()
        self.process = psutil.Popen(command, env=environment, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return began

    def processes(self):
        """It and everything it started that still runs."""
        if self.process is None:
            return []
        try:
            for p in [self.process] + self.process.children(recursive=True):
                self.tree.setdefault((p.pid, p.create_time()), p)
        except psutil.Error:
            pass
        return [p for p in self.tree.values() if p.is_running()]

    def cpu_seconds(self):
        total = 0.0
        for p in self.processes():
            try:
                t = p.cpu_times()
                total += t.user + t.system
            except psutil.Error:
                pass
        return total

    def private_mb(self):
        total = 0
        for p in self.processes():
            try:
                total += p.memory_info().private
            except psutil.Error:
                pass
        return total / 2**20

    def find_window(self):
        pids = {p.pid for p in self.processes()}
        found = []

        def look(handle, _):
            pid = w.DWORD()
            user32.GetWindowThreadProcessId(handle, ctypes.byref(pid))
            if pid.value in pids and user32.IsWindowVisible(handle) and user32.GetWindowTextLengthW(handle) > 0:
                rect = w.RECT()
                user32.GetWindowRect(handle, ctypes.byref(rect))
                if rect.right - rect.left > 700 and rect.bottom - rect.top > 500:
                    found.append(handle)
            return True

        user32.EnumWindows(ENUM(look), 0)
        return found[0] if found else None

    def place(self):
        """At its place, above the other windows; not activated."""
        if user32.IsZoomed(self.window) or user32.IsIconic(self.window):
            user32.ShowWindow(self.window, 4)
        user32.SetWindowPos(self.window, w.HWND(-1), *WINDOW, 0x0010)

    def rect(self):
        rect = w.RECT()
        user32.GetWindowRect(self.window, ctypes.byref(rect))
        return rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top

    def owns_point(self, x, y):
        at = user32.WindowFromPoint(w.POINT(int(x), int(y)))
        return at is not None and user32.GetAncestor(at, 2) == self.window

    def in_front(self):
        pid = w.DWORD()
        user32.GetWindowThreadProcessId(user32.GetForegroundWindow(), ctypes.byref(pid))
        return pid.value in {p.pid for p in self.tree.values()}

    def bring_forward(self):
        for attempt in range(20):
            if self.in_front():
                return
            x, y, width, _ = self.rect()
            if attempt >= 5 and self.owns_point(x + width * 0.5, y + 8):   # Windows can refuse a program that, not a click
                at = (x + width * 0.5, y + 8)
                clicks = (INPUT * 3)(Hands.mouse(0x8001, *at), Hands.mouse(0x0002), Hands.mouse(0x0004))
                user32.SendInput(3, clicks, ctypes.sizeof(INPUT))
                time.sleep(0.2)
                continue
            current = user32.GetWindowThreadProcessId(user32.GetForegroundWindow(), None)
            mine = kernel32.GetCurrentThreadId()
            user32.AttachThreadInput(mine, current, True)
            user32.SetForegroundWindow(self.window)
            user32.AttachThreadInput(mine, current, False)
            time.sleep(0.2)
        raise Stop(f"{self.name} does not come to the front")

    def end(self):
        for p in reversed(self.processes()):
            try:
                p.kill()
            except psutil.Error:
                pass
        psutil.wait_procs(list(self.tree.values()), timeout=10)
        for _ in range(20):
            shutil.rmtree(self.folder, ignore_errors=True)
            if not self.folder.exists():
                break
            time.sleep(0.25)


def all_cpu_seconds():
    """Everyone's but ours."""
    t = psutil.cpu_times()   # Windows counts interrupts and DPCs in system
    return t.user + t.system - time.process_time()


def wait_for_quiet(limit=900):
    """Until other programs use less than two cores for 3 seconds: a build next to it doubles the times."""
    end = time.perf_counter() + limit
    quiet = 0
    said = time.perf_counter()
    while quiet < 3:
        before = all_cpu_seconds()
        time.sleep(1)
        used = all_cpu_seconds() - before
        quiet = quiet + 1 if used < 2.0 else 0
        if time.perf_counter() - said > 10:
            print(f"  waiting: other programs use {used:.1f} cores", flush=True)
            said = time.perf_counter()
        if time.perf_counter() > end:
            raise Stop("someone else keeps the computer busy")


# ---- Measuring ---------------------------------------------------------------------------------------------------------

def open_and_settle(editor, shot=None, busy_ok=False):
    """Starts it; the time until the text shows, until it has nothing more to do, and its memory then."""
    if not busy_ok:
        wait_for_quiet()
    all_before = all_cpu_seconds()
    began = editor.start()
    while editor.window is None:
        editor.window = editor.find_window()
        if time.perf_counter() - began > OPEN_LIMIT_S:
            raise Stop(f"{editor.name} showed no main window; run 'prepare {editor.name}' once if it asks something first")
        time.sleep(0.01)
    editor.place()
    grabber = None
    frames = []
    busy_at = time.perf_counter()
    used, used_at = editor.cpu_seconds(), busy_at
    peak = 0.0
    while time.perf_counter() - began < OPEN_LIMIT_S and (time.perf_counter() - busy_at < QUIET_S or not frames):
        current = editor.find_window()
        if current is not None and current != editor.window:   # a first window that gave way to the real one
            editor.window = current
            editor.place()
            grabber = None
        x, y, width, height = editor.rect()
        if (width, height) != WINDOW[2:]:
            editor.place()
        area = (x + width * CODE_AT[editor.name], y + height * 0.25, width * 0.28, height * 0.45)
        if grabber is None or grabber.at != (int(area[0]), int(area[1])):
            if grabber is not None:
                grabber.close()
            grabber = Grabber(*area)
        frames.append((time.perf_counter(), ink(grabber.grab())))
        time.sleep(0.03)
        now = time.perf_counter()
        if now - used_at > 0.25:
            total = editor.cpu_seconds()
            if total - used > BUSY_SHARE * (now - used_at):
                busy_at = now
            used, used_at = total, now
            peak = max(peak, editor.private_mb())
    settled = time.perf_counter() - busy_at >= QUIET_S
    others = (all_cpu_seconds() - all_before - editor.cpu_seconds()) / (time.perf_counter() - began)
    grabber.close()
    covered = not all(editor.owns_point(area[0] + area[2] * i, area[1] + area[3] * j) for i in (0.1, 0.9) for j in (0.1, 0.9))
    final = frames[-1][1]
    text = count(final)
    shown = None
    for at, frame in frames:
        both = count(ImageChops.logical_and(frame, final))
        if text > 500 and both > 0.85 * text and both > 0.6 * count(frame):
            shown = at - began
            break
    if shot is not None:
        whole = Grabber(*editor.rect())
        whole.grab().save(shot)
        whole.close()
    return {"textShownS": shown, "settledS": busy_at - began if settled else None, "privateMB": editor.private_mb(),
            "peakSeenMB": peak, "processes": len(editor.processes()), "covered": covered,
            "othersCores": round(others, 2)}


def line_being_typed(editor, hands):
    """Types letters twice: what the second batch changed most is the line (a title or tab changes with the first only)."""
    whole = Grabber(*editor.rect())
    for _ in range(8):
        hands.letter()
    settle(whole)
    before = whole.grab()
    for _ in range(8):
        hands.letter()
    settle(whole)
    mask = differences(before, whole.grab())
    whole.close()
    mask.paste(0, (0, 0, mask.width, ABOVE_TEXT))
    rows = mask.getprojection()[1]
    best = None
    top = None
    for y, used in enumerate(list(rows) + [0]):
        if used and top is None:
            top = y
        elif not used and top is not None:
            box = mask.crop((0, top, mask.width, y)).getbbox()
            if y - top < 60 and (best is None or box[2] - box[0] > best[2] - best[0]):
                best = (box[0], top, box[2], y)
            top = None
    if best is None or best[2] - best[0] < 30:
        raise Stop(f"{editor.name} did not show what was typed")
    x, y, width, height = editor.rect()
    return x + best[0], y + best[1], x + width - 220, y + height   # to its right and below


def settle(grabber, still=0.6, limit=20):
    """Until the picture has been the same for a while; when it last changed."""
    last = grabber.grab()
    at = time.perf_counter()
    end = at + limit
    while time.perf_counter() - at < still and time.perf_counter() < end:
        now = grabber.grab()
        if changed(last, now):
            last, at = now, time.perf_counter()
        time.sleep(0.002)
    return at


def timed(hands, grabber, act):
    """Milliseconds from the input to the first change; None if there was none."""
    before = grabber.grab()
    began = time.perf_counter()
    act()
    while time.perf_counter() - began < KEY_LIMIT_S:
        if changed(before, grabber.grab()):
            return (time.perf_counter() - began) * 1000
        hands.check()
    return None


def series(hands, grabber, times, act):
    found = []
    missed = 0
    for _ in range(times):
        ms = timed(hands, grabber, act)
        if ms is None:
            missed += 1
            if missed == 2:
                break
        else:
            found.append(ms)
        time.sleep(KEY_GAP_S)
    return {"ms": found, "missed": missed}


def fast_typing(hands, grabber, keys=40, gap=0.033):
    """How long after the last of a held key's letters the picture is final. Colors can come seconds later: a long look."""
    start = time.perf_counter()
    for i in range(keys):
        while time.perf_counter() < start + i * gap:
            time.sleep(0.001)
        hands.letter()
    last = time.perf_counter()
    return {"ms": [max(0.0, (settle(grabber, still=3.0) - last) * 1000)], "missed": 0}


def comment_at_top(editor, letters, shots):
    """Opens a comment that never ends on the first line, types on at once, then looks at the end of the file."""
    result = {"frameMs": frame_ms()}
    editor.bring_forward()
    hands = Hands(editor)
    x, y, width, height = editor.rect()
    hands.click(x + width * 0.45, y + height * 0.5)
    hands.key(VK["end"], ctrl=True)
    page = Grabber(x + width * CODE_AT[editor.name], y + height * 0.4, 500, 300)
    settle(page)
    page.grab().save(f"{shots}_end_before.png")
    hands.key(VK["home"], ctrl=True)
    time.sleep(1.0)
    hands.key(VK["enter"])   # a line of its own
    hands.key(VK["up"])
    time.sleep(1.0)
    line = Grabber(x + width * CODE_AT[editor.name], y + 60, 500, height * 0.2)
    settle(line)
    hands.key(VK["divide"])
    hands.key(VK["multiply"])
    began = time.perf_counter()
    result["commentLetters"] = {"ms": [], "missed": 0}
    for _ in range(letters):
        ms = timed(hands, line, hands.letter)
        if ms is None:
            result["commentLetters"]["missed"] += 1
            break
        result["commentLetters"]["ms"].append(ms)
    typed = time.perf_counter() - began
    hands.key(VK["end"], ctrl=True)
    result["commentEnd"] = {"ms": [(settle(page, still=3.0) - began) * 1000], "missed": 0}
    result["commentTypedMs"] = typed * 1000
    page.grab().save(f"{shots}_end_after.png")
    line.close()
    page.close()
    return result


def frame_ms():
    """How often the screen is really updated: with two monitors Windows can use either one's rate."""
    flush = ctypes.WinDLL("dwmapi").DwmFlush
    flush()
    began = time.perf_counter()
    for _ in range(30):
        flush()
    return round((time.perf_counter() - began) / 30 * 1000, 1)


def picture(editor, path):
    whole = Grabber(*editor.rect())
    whole.grab().save(path)
    whole.close()


def type_and_scroll(editor, letters, shots):
    """`shots`: the start of the names of pictures taken when a key got no answer."""
    result = {"frameMs": frame_ms()}
    editor.bring_forward()
    hands = Hands(editor)
    x, y, width, height = editor.rect()
    middle = (x + width * 0.45, y + height * 0.5)
    aside = (x + width * 0.5, y + 8)   # on the title bar: no hover text over the code
    hands.click(*middle)
    time.sleep(0.5)
    for where, to in (("Top", "home"), ("End", "end")):
        hands.move(*middle)
        hands.key(VK[to], ctrl=True)
        time.sleep(1.0)
        if to == "home":
            for _ in range(5):   # the comment on line 6
                hands.key(VK["down"])
                time.sleep(0.05)
        hands.key(VK["end"])
        hands.move(*aside)
        time.sleep(0.5)
        for attempt in range(3):   # another part of the window can change more than the line does
            left, top, right, bottom = line_being_typed(editor, hands)
            line = Grabber(left, top - 2, min(1200, right - left), 24)
            time.sleep(1.0)
            before = line.grab()
            hands.letter()
            time.sleep(1.0)
            if changed(before, line.grab()):
                break
            picture(editor, f"{shots}_wrong_line_{where}_{attempt}_at_{int(left)}_{int(top)}.png")
        result["lineFound" + where] = {"at": [int(left), int(top)], "retries": attempt}
        result["letter" + where] = series(hands, line, letters, hands.letter)
        result["fast" + where] = fast_typing(hands, line)
        line.close()
        # The line and what is under it, or at the end of the window what is above.
        tall = min(400, bottom - 60 - top)
        code = x + width * CODE_AT[editor.name]   # where lines start, not where the typed one ends
        block = Grabber(code, top - 2, 500, tall) if tall > 120 else Grabber(code, top - 300, 500, 330)
        hands.key(VK["escape"])   # no completion list that takes the first Enter
        settle(block)
        result["enter" + where] = series(hands, block, letters // 2, lambda: hands.key(VK["enter"]))
        block.close()
    page = Grabber(x + width * CODE_AT[editor.name], middle[1] - 200, 500, 400)
    settle(page)
    for name, key in (("ctrlHome", "home"), ("ctrlEnd", "end")) * 3:
        one = series(hands, page, 1, lambda: hands.key(VK[key], ctrl=True))
        all_of = result.setdefault(name, {"ms": [], "missed": 0})
        all_of["ms"] += one["ms"]
        all_of["missed"] += one["missed"]
        time.sleep(0.5)
    hands.key(VK["home"], ctrl=True)
    settle(page)
    result["pageDown"] = series(hands, page, letters, lambda: hands.key(VK["pagedown"]))
    hands.move(*middle)
    time.sleep(0.5)
    result["wheel"] = series(hands, page, letters, hands.wheel_down)
    page.close()
    if any(isinstance(v, dict) and v.get("missed") for v in result.values()):
        picture(editor, f"{shots}_no_answer.png")
    result["privateAfterMB"] = editor.private_mb()
    return result


# ---- Files, results, commands ------------------------------------------------------------------------------------------

def corpus(size):
    """The same text every time, on any computer: small classes, between two comments."""
    path = WORK / "files" / f"{size}.cpp"
    if path.exists():
        return path
    path.parent.mkdir(parents=True, exist_ok=True)
    parts = ["// The top of the file\n"]
    length = len(parts[0])
    i = 0
    while i < 60 or length < SIZES[size] * 2**20:
        parts.append(f"class Widget{i} {{\npublic:\n    explicit Widget{i}(int size) : size_(size) {{}}\n\n"
                     f"    // The area, doubled when it is even.\n    int area() const {{\n        int total = size_ * {i};\n"
                     "        if (total % 2 == 0) {\n            return total * 2;\n        }\n        return total;\n    }\n\n"
                     f"private:\n    int size_ = 0;\n    const char* name_ = \"widget {i}\";\n}};\n\n")
        length += len(parts[-1])
        i += 1
    parts.append("// The end of the file")
    path.write_text("".join(parts), newline="\n")
    return path


def version(name):
    exe = executable(name)
    if name == "codetools":
        def head(folder):
            run = lambda *a: subprocess.run(["git", "-C", str(folder), *a], capture_output=True, text=True).stdout.strip()
            dirty = [line for line in run("status", "--porcelain", "-uno").splitlines() if not line.endswith("VERSION.state")]
            return run("rev-parse", "--short", "HEAD") + (" + uncommitted changes" if dirty else "")
        return f"{head(REPO)}, newui {head(REPO / '3rdparty/newui')} (the sources now; exe of {time.strftime('%Y-%m-%d %H:%M', time.localtime(exe.stat().st_mtime))})"
    got = subprocess.run(["powershell", "-NoProfile", "-Command", f"(Get-Item '{exe}').VersionInfo.ProductVersion"], capture_output=True, text=True)
    return got.stdout.strip()


def machine():
    got = subprocess.run(["powershell", "-NoProfile", "-Command",
                          "(Get-CimInstance Win32_Processor).Name; (Get-CimInstance Win32_OperatingSystem).Version"],
                         capture_output=True, text=True).stdout.split("\n")
    lines = [line.strip() for line in got if line.strip()]
    return {"cpu": lines[0], "windows": lines[1], "memoryGB": round(psutil.virtual_memory().total / 2**30), "name": platform.machine()}


def end_editors_with_us():
    """Puts this process, and so what it starts, in a job that ends when this process does, however it ends."""
    kernel32.CreateJobObjectW.restype = ctypes.c_void_p
    kernel32.SetInformationJobObject.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, w.DWORD]
    kernel32.AssignProcessToJobObject.argtypes = [ctypes.c_void_p, w.HANDLE]
    kernel32.GetCurrentProcess.restype = w.HANDLE
    job = kernel32.CreateJobObjectW(None, None)
    limits = (ctypes.c_byte * 144)()   # JOBOBJECT_EXTENDED_LIMIT_INFORMATION
    ctypes.cast(ctypes.byref(limits, 16), ctypes.POINTER(w.DWORD))[0] = 0x2000   # KILL_ON_JOB_CLOSE
    if not (kernel32.SetInformationJobObject(job, 9, limits, 144) and kernel32.AssignProcessToJobObject(job, kernel32.GetCurrentProcess())):
        raise Stop("no job for the editors")


def measure(options):
    end_editors_with_us()
    out = Path(options.out) if options.out else WORK / "results" / time.strftime("%Y%m%d-%H%M%S")
    out.mkdir(parents=True, exist_ok=True)
    if not (out / "about.json").exists():
        (out / "about.json").write_text(json.dumps({"date": time.strftime("%Y-%m-%d %H:%M"), "machine": machine(), "mode": options.command,
                                                "versions": {e: version(e) for e in options.editors}}, indent=2))
    for round_ in range(1, options.rounds + 1):
        for size in options.sizes:
            order = options.editors if round_ % 2 else options.editors[::-1]
            for name in order:
                label = f"{name}_{size}_{round_}"
                done = out / f"{label}.json"
                if done.exists() and "problem" not in json.loads(done.read_text()):
                    continue
                editor = Editor(name, corpus(size))
                result = {"editor": name, "size": size, "round": round_, "lines": corpus(size).read_bytes().count(b"\n") + 1}
                try:
                    result.update(open_and_settle(editor, out / f"{label}.png", options.busy_ok))
                    if options.command == "comment":
                        result.update(comment_at_top(editor, options.letters, out / label))
                    if options.command == "full":
                        print(f"  {label}: open, now typing", flush=True)
                        result.update(type_and_scroll(editor, options.letters, out / label))
                except Stop as problem:
                    result["problem"] = str(problem)
                finally:
                    editor.end()
                (out / f"{label}.json").write_text(json.dumps(result, indent=1))
                print(label, brief(result), flush=True)
                if "someone" in result.get("problem", ""):
                    print("stopped:", result["problem"])
                    return 1
    print()
    table(out)
    return 0


def brief(r):
    text = lambda v, unit: "-" if v is None else f"{v:.2f} {unit}"
    line = f"shown {text(r.get('textShownS'), 's')}, settled {text(r.get('settledS'), 's')}, {r.get('privateMB', 0):.0f} MB"
    if r.get("letterTop", {}).get("ms"):
        line += f", letter {statistics.median(r['letterTop']['ms']):.0f} ms"
    return line + ("  COVERED" if r.get("covered") else "") + (f"  BUSY: others used {r['othersCores']} cores" if r.get("othersCores", 0) > 2 else "") + (f"  PROBLEM: {r['problem']}" if "problem" in r else "")


STEPS = (("letterTop", "Type one letter, top"), ("fastTop", "Fast typing, top: the screen catches up"), ("enterTop", "Enter, top"),
         ("letterEnd", "Type one letter, end"), ("fastEnd", "Fast typing, end"), ("enterEnd", "Enter, end"), ("ctrlEnd", "Ctrl+End"),
         ("ctrlHome", "Ctrl+Home"), ("pageDown", "Page Down"), ("wheel", "Mouse wheel"),
         ("commentLetters", "Letters right after /* on line 1"), ("commentEnd", "From /* until the end of the file is final"))


def table(folder):
    folder = Path(folder)
    results = [json.loads(p.read_text()) for p in sorted(folder.glob("*_*.json"))]
    about = json.loads((folder / "about.json").read_text())
    editors = [e for e in about["versions"] if any(r["editor"] == e for r in results)]
    sizes = [s for s in SIZES if any(r["size"] == s for r in results)]
    lines = [f"{about['date']}, {about['machine']['cpu']}, a frame every {' / '.join(sorted({str(r['frameMs']) for r in results if 'frameMs' in r})) or '?'} ms. "
             + "; ".join(f"{e} {v}" for e, v in about["versions"].items() if e in editors) + ".", "",
             "| | File | " + " | ".join(editors) + " |", "|---|---|" + "---|" * len(editors)]

    def of(editor, size):
        return [r for r in results if r["editor"] == editor and r["size"] == size]

    def row(title, cell):
        for i, size in enumerate(sizes):
            lines.append(f"| {title if i == 0 else ''} | {size} | " + " | ".join(cell(of(e, size)) for e in editors) + " |")

    def each(key, form):
        return lambda rs: " / ".join("-" if r.get(key) is None else form(r[key]) for r in rs) or "-"

    row("Text on screen, s", each("textShownS", lambda v: f"{v:.1f}"))
    row("Settled, s", each("settledS", lambda v: f"{v:.1f}"))
    row("Memory when settled, MB", each("privateMB", lambda v: f"{v:,.0f}"))
    for key, title in STEPS:
        if any(key in r for r in results):
            def cell(rs, key=key):
                shown = []
                for r in rs:
                    ms = r.get(key, {}).get("ms", [])
                    missed = r.get(key, {}).get("missed", 0)
                    text = "-" if not ms else f"{statistics.median(ms):.0f}" + (f" ({max(ms):.0f})" if len(ms) > 1 else "")
                    shown.append(text + (f", {missed} without an answer" if missed else ""))
                return " / ".join(shown) or "-"
            row(title + ", ms, median (slowest)", cell)
    text = "\n".join(lines)
    (folder / "table.md").write_text(text + "\n")
    print(text)


def prepare(options):
    for name in options.editors:
        editor = Editor(name, corpus("tiny"))
        editor.start()
        print(f"{name} is open. Answer its first-run questions, check that big.cpp shows, then close it.", flush=True)
        editor.process.wait()
        editor.end()
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    for command in ("open", "full", "comment", "prepare"):
        sub = commands.add_parser(command)
        sub.add_argument("editors", nargs="+", choices=["codetools", "vscode", "vs"])
        sub.add_argument("--sizes", nargs="+", choices=list(SIZES), default=["tiny", "2mb", "10mb", "50mb"])
        sub.add_argument("--rounds", type=int, default=1)
        sub.add_argument("--letters", type=int, default=20)
        sub.add_argument("--out", help="the results folder; one of a run that was stopped: goes on with what is missing")
        sub.add_argument("--busy-ok", action="store_true", help="don't wait for a quiet computer: to try the tool, not to measure")
    commands.add_parser("table").add_argument("folder")
    options = parser.parse_args()
    if options.command == "table":
        table(options.folder)
        return 0
    return prepare(options) if options.command == "prepare" else measure(options)


if __name__ == "__main__":
    sys.exit(main())
