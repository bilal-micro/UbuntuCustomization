import types

import tools_gui
import wayland_input


class _FakeRun:
    def __init__(self, returncode=0, stdout="", stderr=""):
        self.returncode = returncode
        self.stdout = stdout
        self.stderr = stderr


def _capture_run(monkeypatch, returncode=0, stderr=""):
    calls = []

    def fake_run(cmd, **kwargs):
        calls.append((cmd, kwargs))
        return _FakeRun(returncode=returncode, stderr=stderr)

    monkeypatch.setattr(wayland_input.subprocess, "run", fake_run)
    monkeypatch.setattr(wayland_input, "have", lambda name: True)
    return calls


def test_wayland_type_uses_ydotool_zero_one_eight_syntax(monkeypatch):
    monkeypatch.setattr(tools_gui, "_is_wayland", lambda: True)
    calls = _capture_run(monkeypatch)

    result = tools_gui.type_text("hello world")

    assert result["ok"] is True
    cmd, kwargs = calls[0]
    assert cmd == ["ydotool", "type", "--file", "-"]
    assert kwargs["input"] == "hello world"


def test_wayland_hotkey_builds_plus_sequence(monkeypatch):
    monkeypatch.setattr(tools_gui, "_is_wayland", lambda: True)
    calls = _capture_run(monkeypatch)

    result = tools_gui.hotkey(["Ctrl", "l"])

    assert result["ok"] is True
    assert calls[0][0] == ["ydotool", "key", "ctrl+l"]


def test_wayland_super_modifier_maps_to_super(monkeypatch):
    monkeypatch.setattr(tools_gui, "_is_wayland", lambda: True)
    calls = _capture_run(monkeypatch)

    tools_gui.hotkey(["win", "e"])

    assert calls[0][0] == ["ydotool", "key", "super+e"]


def test_wayland_click_falls_back_to_ydotool_button_numbers(monkeypatch):
    monkeypatch.setattr(tools_gui, "_is_wayland", lambda: True)

    def boom():
        raise RuntimeError("/dev/uinput unavailable")

    monkeypatch.setattr(tools_gui, "_wayland_pointer", boom)
    calls = _capture_run(monkeypatch)

    result = tools_gui.click(10, 20, "right")

    assert result["ok"] is True
    assert result["backend"] == "ydotool"
    sent = [cmd for cmd, _ in calls]
    assert sent[0] == ["ydotool", "mousemove", "10", "20"]
    assert ["ydotool", "click", "2"] in sent


def test_wayland_failure_reports_error_instead_of_false_success(monkeypatch):
    monkeypatch.setattr(tools_gui, "_is_wayland", lambda: True)

    def boom():
        raise RuntimeError("/dev/uinput unavailable")

    monkeypatch.setattr(tools_gui, "_wayland_pointer", boom)
    monkeypatch.setattr(wayland_input, "have", lambda name: False)

    result = tools_gui.move(5, 6)

    assert result["ok"] is False
    assert "Wayland pointer failed" in result["error"]


def test_desktop_size_parses_xrandr_bbox(monkeypatch):
    out = (
        "Monitors: 3\n"
        " 0: +*DP-2 1920/520x1200/320+1920+226  DP-2\n"
        " 1: +DP-1 1920/520x1200/320+0+226  DP-1\n"
        " 2: +HDMI-1 1200/520x1920/320+3840+0  HDMI-1\n"
    )
    monkeypatch.setattr(wayland_input.subprocess, "run",
                        lambda *a, **k: _FakeRun(stdout=out))
    assert wayland_input.desktop_size() == (5040, 1920)


def test_input_event_struct_is_24_bytes():
    assert wayland_input._EVENT_STRUCT.size == 24


def test_x11_path_still_uses_pyautogui(monkeypatch):
    monkeypatch.setattr(tools_gui, "_is_wayland", lambda: False)
    fake = types.SimpleNamespace(moveTo=lambda *a, **k: None)
    monkeypatch.setattr(tools_gui, "_pyautogui", lambda: fake)

    assert tools_gui.move(1, 2) == {"ok": True, "backend": "pyautogui"}
