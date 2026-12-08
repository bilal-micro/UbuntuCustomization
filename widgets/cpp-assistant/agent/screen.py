"""Screen capture for Wayland (grim/slurp, gnome-screenshot) and X11 (scrot, ImageGrab)."""
from __future__ import annotations

import base64
import os
import shutil
import subprocess
from pathlib import Path

from PIL import Image

FULL_PATH = Path("/tmp/verity_screen.png")
THUMB_PATH = Path("/tmp/verity_screen_thumb.png")
THUMB_MAX_W = 640


def _have(binary: str) -> bool:
    return shutil.which(binary) is not None


def _is_wayland() -> bool:
    return os.environ.get("XDG_SESSION_TYPE", "").lower() == "wayland"


def _run(cmd: list[str], timeout: int = 25) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)


def _capture_full(path: Path) -> None:
    if _is_wayland() and _have("grim"):
        if _run(["grim", str(path)]).returncode == 0:
            return
    if _have("gnome-screenshot"):
        if _run(["gnome-screenshot", "-f", str(path)]).returncode == 0:
            return
    if _have("scrot"):
        if _run(["scrot", "-o", str(path)]).returncode == 0:
            return
    # Last resort: X11 grab (works under XWayland only)
    from PIL import ImageGrab
    ImageGrab.grab().save(path)


def _capture_region(path: Path) -> None:
    if _is_wayland() and _have("grim") and _have("slurp"):
        geom = _run(["slurp"]).stdout.strip()
        if geom and _run(["grim", "-g", geom, str(path)]).returncode == 0:
            return
    if _have("gnome-screenshot"):
        if _run(["gnome-screenshot", "-a", "-f", str(path)], timeout=120).returncode == 0:
            return
    if _have("scrot"):
        if _run(["scrot", "-s", "-o", str(path)], timeout=120).returncode == 0:
            return
    raise RuntimeError("No interactive region capture tool available (install grim+slurp or gnome-screenshot).")


def _capture_window(path: Path) -> None:
    if _have("gnome-screenshot"):
        if _run(["gnome-screenshot", "-w", "-f", str(path)]).returncode == 0:
            return
    # Fall back to full screen when window-targeted capture is unavailable.
    _capture_full(path)


def _make_thumb(src: Path) -> None:
    with Image.open(src) as img:
        img = img.convert("RGB")
        if img.width > THUMB_MAX_W:
            ratio = THUMB_MAX_W / img.width
            img = img.resize((THUMB_MAX_W, int(img.height * ratio)))
        img.save(THUMB_PATH, format="PNG")


def _b64(path: Path) -> str:
    return base64.b64encode(path.read_bytes()).decode("ascii")


def capture(mode: str = "full") -> dict:
    """Capture the screen and return metadata plus base64 payloads.

    mode: "full" | "region" | "window"
    """
    mode = (mode or "full").lower()
    FULL_PATH.parent.mkdir(parents=True, exist_ok=True)

    if mode == "region":
        _capture_region(FULL_PATH)
    elif mode == "window":
        _capture_window(FULL_PATH)
    else:
        _capture_full(FULL_PATH)

    with Image.open(FULL_PATH) as img:
        width, height = img.size

    _make_thumb(FULL_PATH)

    return {
        "ok": True,
        "mode": mode,
        "path": str(FULL_PATH),
        "thumb_path": str(THUMB_PATH),
        "width": width,
        "height": height,
        "image_b64": _b64(FULL_PATH),
        "thumb_b64": _b64(THUMB_PATH),
    }


def latest() -> dict:
    """Return metadata for the most recent capture (if any)."""
    if not FULL_PATH.exists():
        return {"ok": False, "error": "no capture yet"}
    with Image.open(FULL_PATH) as img:
        width, height = img.size
    if not THUMB_PATH.exists():
        _make_thumb(FULL_PATH)
    return {
        "ok": True,
        "path": str(FULL_PATH),
        "thumb_path": str(THUMB_PATH),
        "width": width,
        "height": height,
        "image_b64": _b64(FULL_PATH),
        "thumb_b64": _b64(THUMB_PATH),
    }
