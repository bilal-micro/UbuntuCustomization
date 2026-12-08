"""Filesystem tools: read, write, and list with path + size safety limits."""
from __future__ import annotations

import os
from pathlib import Path

from config import load_config

MAX_READ_BYTES = 512 * 1024
MAX_WRITE_BYTES = 2 * 1024 * 1024
MAX_LIST_ENTRIES = 500


def _resolve(raw: str) -> Path:
    cfg = load_config()
    home = Path(os.path.expanduser("~")).resolve()
    path = Path(os.path.expanduser(raw)).resolve()
    if not cfg.allow_outside_home:
        try:
            path.relative_to(home)
        except ValueError as exc:
            raise PermissionError(
                f"Path '{raw}' is outside the home directory and access is not allowed."
            ) from exc
    return path


def read_file(path: str) -> dict:
    try:
        p = _resolve(path)
        if not p.exists():
            return {"ok": False, "error": f"file not found: {path}"}
        if p.is_dir():
            return {"ok": False, "error": f"path is a directory: {path}"}
        size = p.stat().st_size
        if size > MAX_READ_BYTES:
            return {"ok": False, "error": f"file too large ({size} bytes > {MAX_READ_BYTES})"}
        content = p.read_text(encoding="utf-8", errors="replace")
        return {"ok": True, "path": str(p), "size": size, "content": content}
    except Exception as exc:
        return {"ok": False, "error": str(exc)}


def write_file(path: str, content: str) -> dict:
    try:
        p = _resolve(path)
        data = content.encode("utf-8")
        if len(data) > MAX_WRITE_BYTES:
            return {"ok": False, "error": f"content too large ({len(data)} bytes > {MAX_WRITE_BYTES})"}
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8")
        return {"ok": True, "path": str(p), "bytes_written": len(data)}
    except Exception as exc:
        return {"ok": False, "error": str(exc)}


def list_dir(path: str = "~") -> dict:
    try:
        p = _resolve(path)
        if not p.is_dir():
            return {"ok": False, "error": f"not a directory: {path}"}
        entries = []
        for i, child in enumerate(sorted(p.iterdir(), key=lambda c: (not c.is_dir(), c.name))):
            if i >= MAX_LIST_ENTRIES:
                break
            try:
                is_dir = child.is_dir()
                size = 0 if is_dir else child.stat().st_size
            except OSError:
                is_dir, size = False, 0
            entries.append({"name": child.name, "is_dir": is_dir, "size": size})
        return {"ok": True, "path": str(p), "count": len(entries), "entries": entries}
    except Exception as exc:
        return {"ok": False, "error": str(exc)}
