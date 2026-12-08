"""GUI control tools.

On Wayland (GNOME) X11 tools such as pyautogui/xdotool cannot drive native windows, so
the agent uses a kernel virtual absolute pointer (/dev/uinput) plus ydotool 0.1.8.
On X11 sessions pyautogui is used directly.
"""
from __future__ import annotations

import wayland_input


def _is_wayland() -> bool:
    return wayland_input.is_wayland()


def _pyautogui():
    import pyautogui  # imported lazily so the server starts even without X libs
    pyautogui.FAILSAFE = True
    return pyautogui


def _wayland_pointer():
    return wayland_input.get_mouse()


def move(x: int, y: int) -> dict:
    if _is_wayland():
        try:
            _wayland_pointer().move(x, y)
            return {"ok": True, "backend": "uinput"}
        except Exception as exc:  # noqa: BLE001
            fallback = wayland_input.pointer_fallback(x, y)
            if fallback.get("ok"):
                return {"ok": True, "backend": "ydotool", "note": str(exc)}
            return {"ok": False, "error": f"Wayland pointer failed: {exc}; {fallback.get('error')}"}
    try:
        _pyautogui().moveTo(x, y, duration=0.15)
        return {"ok": True, "backend": "pyautogui"}
    except Exception as exc:  # noqa: BLE001
        return {"ok": False, "error": str(exc)}


def click(x: int | None = None, y: int | None = None, button: str = "left") -> dict:
    if _is_wayland():
        try:
            mouse = _wayland_pointer()
            if x is not None and y is not None:
                mouse.move(x, y)
            mouse.click(button)
            return {"ok": True, "backend": "uinput"}
        except Exception as exc:  # noqa: BLE001
            fallback = wayland_input.pointer_fallback(x, y, button)
            if fallback.get("ok"):
                return {"ok": True, "backend": "ydotool", "note": str(exc)}
            return {"ok": False, "error": f"Wayland click failed: {exc}; {fallback.get('error')}"}
    try:
        _pyautogui().click(x=x, y=y, button=button)
        return {"ok": True, "backend": "pyautogui"}
    except Exception as exc:  # noqa: BLE001
        return {"ok": False, "error": str(exc)}


def double_click(x: int | None = None, y: int | None = None) -> dict:
    if _is_wayland():
        try:
            mouse = _wayland_pointer()
            if x is not None and y is not None:
                mouse.move(x, y)
            mouse.click("left", repeat=2)
            return {"ok": True, "backend": "uinput"}
        except Exception as exc:  # noqa: BLE001
            fallback = wayland_input.pointer_fallback(x, y, "left", repeat=2)
            if fallback.get("ok"):
                return {"ok": True, "backend": "ydotool", "note": str(exc)}
            return {"ok": False, "error": f"Wayland double-click failed: {exc}; {fallback.get('error')}"}
    try:
        _pyautogui().doubleClick(x=x, y=y)
        return {"ok": True, "backend": "pyautogui"}
    except Exception as exc:  # noqa: BLE001
        return {"ok": False, "error": str(exc)}


def type_text(text: str) -> dict:
    if _is_wayland():
        return wayland_input.type_text(text)
    try:
        _pyautogui().typewrite(text, interval=0.01)
        return {"ok": True, "backend": "pyautogui"}
    except Exception as exc:  # noqa: BLE001
        return {"ok": False, "error": str(exc)}


def hotkey(keys: list[str]) -> dict:
    if _is_wayland():
        return wayland_input.key_combo(keys)
    if not keys:
        return {"ok": False, "error": "no keys provided"}
    try:
        _pyautogui().hotkey(*keys)
        return {"ok": True, "backend": "pyautogui", "keys": keys}
    except Exception as exc:  # noqa: BLE001
        return {"ok": False, "error": str(exc)}


def scroll(amount: int) -> dict:
    if _is_wayland():
        try:
            _wayland_pointer().scroll(amount)
            return {"ok": True, "backend": "uinput", "amount": amount}
        except Exception as exc:  # noqa: BLE001
            return {"ok": False, "error": f"Wayland scroll failed: {exc}"}
    try:
        _pyautogui().scroll(amount)
        return {"ok": True, "backend": "pyautogui", "amount": amount}
    except Exception as exc:  # noqa: BLE001
        return {"ok": False, "error": str(exc)}


def locate_on_screen(image_path: str) -> dict:
    if _is_wayland():
        return {"ok": False,
                "error": "locate_on_screen needs X11 screenshots and is unavailable on Wayland"}
    try:
        box = _pyautogui().locateOnScreen(image_path)
        if not box:
            return {"ok": False, "error": "image not found on screen"}
        return {
            "ok": True,
            "left": box.left, "top": box.top, "width": box.width, "height": box.height,
            "center": [box.left + box.width // 2, box.top + box.height // 2],
        }
    except Exception as exc:  # noqa: BLE001
        return {"ok": False, "error": str(exc)}
