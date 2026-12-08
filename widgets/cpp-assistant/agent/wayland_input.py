"""Native Wayland input backend: /dev/uinput absolute pointer + ydotool 0.1.8 keyboard.

X11 tools (pyautogui/xdotool) cannot drive native Wayland windows, so the agent uses a
kernel virtual "absolute" pointer for the mouse and ydotool for the keyboard. Everything
here is stdlib-only: uinput is driven with raw struct packing and fcntl ioctls.
"""
from __future__ import annotations

import fcntl
import os
import re
import shutil
import struct
import subprocess
import threading
import time

UINPUT_DEVICE = "/dev/uinput"

EV_SYN, EV_KEY, EV_REL, EV_ABS = 0x00, 0x01, 0x02, 0x03
SYN_REPORT = 0x00
ABS_X, ABS_Y = 0x00, 0x01
REL_WHEEL, REL_HWHEEL = 0x08, 0x06
BTN_LEFT, BTN_RIGHT, BTN_MIDDLE = 0x110, 0x111, 0x112
BUS_USB = 0x03

_MONITOR_RE = re.compile(r"(\d+)/\d+x(\d+)/\d+\+(-?\d+)\+(-?\d+)")
_mouse_lock = threading.Lock()
_mouse: "UinputMouse | None" = None


def _ioc(direction: int, type_char: str, nr: int, size: int) -> int:
    return (direction << 30) | (size << 16) | (ord(type_char) << 8) | nr


def _io(type_char: str, nr: int) -> int:
    return _ioc(0, type_char, nr, 0)


def _iow(type_char: str, nr: int, size: int) -> int:
    return _ioc(1, type_char, nr, size)


UI_DEV_CREATE = _io("U", 1)
UI_DEV_DESTROY = _io("U", 2)
UI_DEV_SETUP = _iow("U", 3, 92)      # struct uinput_setup
UI_ABS_SETUP = _iow("U", 4, 28)      # struct uinput_abs_setup
UI_SET_EVBIT = _iow("U", 100, 4)
UI_SET_KEYBIT = _iow("U", 101, 4)
UI_SET_RELBIT = _iow("U", 102, 4)
UI_SET_ABSBIT = _iow("U", 103, 4)

_EVENT_STRUCT = struct.Struct("llHHi")  # struct input_event on 64-bit Linux


def is_wayland() -> bool:
    return os.environ.get("XDG_SESSION_TYPE", "").lower() == "wayland"


def have(binary: str) -> bool:
    return shutil.which(binary) is not None


def desktop_size() -> tuple[int, int] | None:
    """Full virtual-desktop bounding box (matches screenshot dimensions)."""
    try:
        out = subprocess.run(["xrandr", "--listmonitors"], capture_output=True,
                             text=True, timeout=5).stdout
    except Exception:
        return None
    width = height = 0
    for w, h, x, y in _MONITOR_RE.findall(out):
        width = max(width, int(x) + int(w))
        height = max(height, int(y) + int(h))
    if width <= 0 or height <= 0:
        return None
    return width, height


class UinputMouse:
    """Kernel virtual absolute pointer (EV_ABS), pixel-mapped to the whole desktop."""

    def __init__(self, width: int, height: int, device: str = UINPUT_DEVICE):
        self.width = max(1, int(width))
        self.height = max(1, int(height))
        self.device = device
        self.fd: int | None = None

    @property
    def opened(self) -> bool:
        return self.fd is not None

    @property
    def size(self) -> tuple[int, int]:
        return self.width, self.height

    def open(self) -> "UinputMouse":
        fd = os.open(self.device, os.O_WRONLY | os.O_NONBLOCK)
        try:
            self._configure(fd)
        except Exception:
            os.close(fd)
            raise
        self.fd = fd
        time.sleep(0.05)  # let the compositor hot-plug the device
        return self

    def _configure(self, fd: int) -> None:
        for ev in (EV_KEY, EV_REL, EV_ABS, EV_SYN):
            fcntl.ioctl(fd, UI_SET_EVBIT, ev)
        for btn in (BTN_LEFT, BTN_RIGHT, BTN_MIDDLE):
            fcntl.ioctl(fd, UI_SET_KEYBIT, btn)
        for rel in (REL_WHEEL, REL_HWHEEL):
            fcntl.ioctl(fd, UI_SET_RELBIT, rel)
        for axis in (ABS_X, ABS_Y):
            fcntl.ioctl(fd, UI_SET_ABSBIT, axis)

        # struct input_absinfo { value, minimum, maximum, fuzz, flat, resolution }
        fcntl.ioctl(fd, UI_ABS_SETUP,
                    struct.pack("<H2x6i", ABS_X, 0, 0, self.width - 1, 0, 0, 0))
        fcntl.ioctl(fd, UI_ABS_SETUP,
                    struct.pack("<H2x6i", ABS_Y, 0, 0, self.height - 1, 0, 0, 0))

        # struct uinput_setup { input_id id; char name[80]; __u32 ff_effects_max; }
        setup = struct.pack("<HHHH80sI", BUS_USB, 0x5652, 0x0001, 1,
                            b"Verity Virtual Pointer", 0)
        fcntl.ioctl(fd, UI_DEV_SETUP, setup)
        fcntl.ioctl(fd, UI_DEV_CREATE, 0)

    def _emit(self, ev_type: int, code: int, value: int) -> None:
        if self.fd is None:
            raise RuntimeError("virtual pointer is not open")
        os.write(self.fd, _EVENT_STRUCT.pack(0, 0, ev_type, code, value))

    def _syn(self) -> None:
        self._emit(EV_SYN, SYN_REPORT, 0)

    def move(self, x: int, y: int) -> None:
        x = max(0, min(int(x), self.width - 1))
        y = max(0, min(int(y), self.height - 1))
        self._emit(EV_ABS, ABS_X, x)
        self._emit(EV_ABS, ABS_Y, y)
        self._syn()

    def button(self, name: str, down: bool) -> None:
        code = {"left": BTN_LEFT, "right": BTN_RIGHT, "middle": BTN_MIDDLE}.get(name, BTN_LEFT)
        self._emit(EV_KEY, code, 1 if down else 0)
        self._syn()

    def click(self, name: str = "left", repeat: int = 1) -> None:
        for _ in range(max(1, repeat)):
            self.button(name, True)
            time.sleep(0.02)
            self.button(name, False)
            time.sleep(0.04)

    def scroll(self, amount: int) -> None:
        step = 1 if amount >= 0 else -1
        for _ in range(abs(int(amount))):
            self._emit(EV_REL, REL_WHEEL, step)
            self._syn()

    def close(self) -> None:
        if self.fd is None:
            return
        try:
            fcntl.ioctl(self.fd, UI_DEV_DESTROY, 0)
        except OSError:
            pass
        try:
            os.close(self.fd)
        finally:
            self.fd = None


def get_mouse() -> UinputMouse:
    """Return (and lazily create) the shared virtual pointer for the current desktop."""
    global _mouse
    size = desktop_size() or (1920, 1080)
    with _mouse_lock:
        if _mouse is not None and _mouse.opened and _mouse.size == size:
            return _mouse
        if _mouse is not None:
            _mouse.close()
        _mouse = UinputMouse(*size).open()
        return _mouse


def close_mouse() -> None:
    global _mouse
    with _mouse_lock:
        if _mouse is not None:
            _mouse.close()
            _mouse = None


# ---- ydotool 0.1.8 (keyboard + text) ---------------------------------------

def _ydotool(args: list[str], stdin_text: str | None = None, timeout: int = 20) -> dict:
    if not have("ydotool"):
        return {"ok": False, "error": "ydotool not installed"}
    try:
        res = subprocess.run(["ydotool", *args], input=stdin_text,
                             capture_output=True, text=True, timeout=timeout)
    except Exception as exc:  # noqa: BLE001
        return {"ok": False, "error": str(exc)}
    if res.returncode != 0:
        err = (res.stderr or res.stdout or "").strip() or f"ydotool exited {res.returncode}"
        return {"ok": False, "error": err}
    return {"ok": True, "backend": "ydotool"}


def type_text(text: str) -> dict:
    if not text:
        return {"ok": True, "backend": "ydotool", "typed": 0}
    result = _ydotool(["type", "--file", "-"], stdin_text=text)
    if result.get("ok"):
        result["typed"] = len(text)
    return result


_MODIFIERS = {
    "ctrl": "ctrl", "control": "ctrl", "alt": "alt", "shift": "shift",
    "super": "super", "meta": "super", "win": "super", "cmd": "super",
}


def pointer_fallback(x: int | None, y: int | None, button: str = "left",
                     repeat: int = 1) -> dict:
    """ydotool 0.1.8 fallback when /dev/uinput cannot be opened."""
    if not have("ydotool"):
        return {"ok": False, "error": "no Wayland input backend (/dev/uinput + ydotool)"}
    if x is not None and y is not None:
        moved = _ydotool(["mousemove", str(int(x)), str(int(y))])
        if not moved.get("ok"):
            return moved
    code = {"left": "1", "right": "2", "middle": "3"}.get(button, "1")
    for _ in range(max(1, repeat)):
        pressed = _ydotool(["click", code])
        if not pressed.get("ok"):
            return pressed
    return {"ok": True, "backend": "ydotool"}


def key_combo(keys: list[str]) -> dict:
    seq = "+".join(_MODIFIERS.get(str(k).lower(), str(k)) for k in keys if str(k).strip())
    if not seq:
        return {"ok": False, "error": "no keys provided"}
    result = _ydotool(["key", seq])
    if result.get("ok"):
        result["keys"] = keys
    return result
