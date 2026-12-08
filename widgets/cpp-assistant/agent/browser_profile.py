"""Read-only sync of the user's real (main) Chromium-family profile into the agent profile.

The agent never mutates or locks the live browser: it copies cookies with the SQLite online
backup API (after snapshotting the WAL/SHM sidecars) and copies session/local storage data.
Because it runs as the same user with the same keyring, the target browser decrypts cookies
and restores sessions natively.
"""
from __future__ import annotations

import os
import shutil
import sqlite3
import tempfile
from pathlib import Path

HOME = Path(os.path.expanduser("~"))

CONFIG_DIRS = {
    "brave": ("BraveSoftware/Brave-Browser",),
    "brave-browser": ("BraveSoftware/Brave-Browser",),
    "google-chrome": ("google-chrome",),
    "google-chrome-stable": ("google-chrome",),
    "google-chrome-beta": ("google-chrome-beta",),
    "chromium": ("chromium",),
    "chromium-browser": ("chromium",),
    "microsoft-edge": ("microsoft-edge",),
    "microsoft-edge-stable": ("microsoft-edge",),
}

_ROOT_FILES = ("Local State",)
_DEFAULT_FILES = (
    "Preferences", "Secure Preferences", "Web Data", "History", "Favicons",
    "Top Sites", "Login Data", "Login Data For Account", "Network Action Predictor",
)
_DEFAULT_DIRS = (
    "Local Storage", "Session Storage", "IndexedDB", "Sessions", "WebStorage",
    "Extension State", "Local Extension Settings", "Sync Data",
)
_COOKIE_CANDIDATES = ("Cookies", os.path.join("Network", "Cookies"))
_SKIP_NAMES = {
    "Cache", "Code Cache", "GPUCache", "DawnCache", "DawnWebGPUCache",
    "DawnGraphiteCache", "GrShaderCache", "ShaderCache", "GraphiteDawnCache",
    "Crash Reports", "Crashpad", "BrowserMetrics", "blob_storage",
    "component_crx_cache", "extensions_crx_cache", "Safe Browsing",
    "segmentation_platform", "Service Worker", "File System", "GCM Store",
}


def _candidate_roots(executable: str = "") -> list[Path]:
    roots: list[Path] = []
    exe = executable or ""
    name = Path(exe).name
    dirs = CONFIG_DIRS.get(name, ())
    if exe.startswith("/snap/bin/"):
        snap = Path(exe).name
        for base in (HOME / "snap" / snap / "current" / ".config",
                     HOME / "snap" / snap / "common" / ".config"):
            roots.extend(base / d for d in dirs)
    roots.extend(HOME / ".config" / d for d in dirs)
    # Generic fallbacks ordered by popularity if the executable is unknown.
    roots.extend([
        HOME / "snap" / "brave" / "current" / ".config" / "BraveSoftware" / "Brave-Browser",
        HOME / ".config" / "BraveSoftware" / "Brave-Browser",
        HOME / ".config" / "google-chrome",
        HOME / "snap" / "chromium" / "current" / ".config" / "chromium",
        HOME / ".config" / "chromium",
        HOME / ".config" / "microsoft-edge",
    ])
    seen: set[str] = set()
    unique: list[Path] = []
    for root in roots:
        key = str(root)
        if key not in seen:
            seen.add(key)
            unique.append(root)
    return unique


def detect_source_profile(executable: str = "", override: str = "") -> Path | None:
    """Find the main browser's user-data dir (the one that holds the real logins)."""
    if override:
        root = Path(os.path.expanduser(override)).expanduser()
        if (root / "Default").is_dir() or (root / "Cookies").exists():
            return root
    candidates = _candidate_roots(executable)
    for root in candidates:
        if (root / "Default").is_dir():
            return root
    for root in candidates:
        if root.is_dir():
            return root
    return None


def _ignore(_dir: str, names: list[str]) -> set[str]:
    return {n for n in names
            if n in _SKIP_NAMES or n == "LOCK" or n.startswith("Singleton")}


def _snapshot_sqlite(src: Path, dst: Path) -> None:
    """Copy a live SQLite DB safely without locking the user's browser."""
    with tempfile.TemporaryDirectory(prefix="verity-sqlite-") as tmp:
        tmpdir = Path(tmp)
        copy = tmpdir / src.name
        shutil.copy2(src, copy)
        for suffix in ("-wal", "-shm"):
            side = src.with_name(src.name + suffix)
            if side.exists():
                shutil.copy2(side, tmpdir / (src.name + suffix))
        dst.parent.mkdir(parents=True, exist_ok=True)
        for suffix in ("", "-wal", "-shm"):
            stale = Path(str(dst) + suffix)
            if stale.exists():
                stale.unlink()
        try:
            src_conn = sqlite3.connect(f"file:{copy}?mode=ro", uri=True)
            dst_conn = sqlite3.connect(str(dst))
            with dst_conn:
                src_conn.backup(dst_conn)
            src_conn.close()
            dst_conn.close()
        except sqlite3.Error:
            shutil.copy2(copy, dst)


def _copy_file(src: Path, dst: Path) -> int:
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)
    return dst.stat().st_size


def sync_profile(src_root: Path, dst_root: Path, force: bool = True) -> dict:
    """Read-only copy of cookies/session state from src_root into dst_root.

    force=False refreshes cookies and small state files but only copies the large storage
    directories when they are missing, keeping routine agent launches fast.
    """
    src_root = Path(src_root)
    dst_root = Path(dst_root)
    if src_root.resolve() == dst_root.resolve():
        return {"ok": False, "error": "source and destination profiles are identical"}
    try:
        src_root.resolve().relative_to(dst_root.resolve())
        return {"ok": False, "error": "source profile is inside the destination profile"}
    except ValueError:
        pass

    copied: list[str] = []
    errors: list[str] = []
    total = 0
    dst_root.mkdir(parents=True, exist_ok=True)

    for name in _ROOT_FILES:
        src = src_root / name
        if src.is_file():
            try:
                total += _copy_file(src, dst_root / name)
                copied.append(name)
            except OSError as exc:
                errors.append(f"{name}: {exc}")

    default_src = src_root / "Default"
    default_dst = dst_root / "Default"
    default_dst.mkdir(parents=True, exist_ok=True)

    for rel in _COOKIE_CANDIDATES:
        src = default_src / rel
        if src.is_file():
            try:
                _snapshot_sqlite(src, default_dst / rel)
                total += (default_dst / rel).stat().st_size
                copied.append(f"Default/{rel}")
            except (OSError, sqlite3.Error) as exc:
                errors.append(f"Default/{rel}: {exc}")

    for name in _DEFAULT_FILES:
        src = default_src / name
        if src.is_file():
            try:
                total += _copy_file(src, default_dst / name)
                copied.append(f"Default/{name}")
            except OSError as exc:
                errors.append(f"Default/{name}: {exc}")

    for name in _DEFAULT_DIRS:
        src = default_src / name
        if src.is_dir():
            if not force and (default_dst / name).exists():
                continue
            try:
                before = sum(p.stat().st_size for p in src.rglob("*") if p.is_file())
                shutil.copytree(src, default_dst / name, dirs_exist_ok=True, ignore=_ignore)
                total += before
                copied.append(f"Default/{name}/")
            except OSError as exc:
                errors.append(f"Default/{name}/: {exc}")

    return {
        "ok": bool(copied),
        "source": str(src_root),
        "dest": str(dst_root),
        "copied": copied,
        "bytes": total,
        "errors": errors,
    }
