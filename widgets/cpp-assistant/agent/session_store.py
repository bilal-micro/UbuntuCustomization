"""Thread-safe single-session conversation store and live run-state tracker.

Keeps Verity's chat context across turns (so follow-ups like "send him what I
told you" retain prior intent) and exposes a live status snapshot used by the
``/chat/status`` endpoint, ``/health``, and SSE ``status`` events.

Persistence is best-effort: sessions are written atomically to
``~/.config/theme-switcher/verity-session.json`` (override with
``VERITY_SESSION_PATH``; disable with ``VERITY_NO_PERSIST=1``).
"""
from __future__ import annotations

import json
import os
import threading
import time
import uuid
from pathlib import Path

from config import CONFIG_DIR

_DEFAULT_PATH = CONFIG_DIR / "verity-session.json"


def _session_path() -> Path:
    override = os.environ.get("VERITY_SESSION_PATH")
    return Path(override) if override else _DEFAULT_PATH


class SessionStore:
    def __init__(self, path: Path | None = None,
                 max_messages: int = 40, max_chars: int = 32000):
        self._lock = threading.RLock()
        self._sessions: dict[str, list[dict]] = {}
        self._path = path or _session_path()
        self._max_messages = max_messages
        self._max_chars = max_chars
        self._status: dict = {
            "busy": False, "run_id": None, "session_id": "default",
            "phase": "idle", "current_tool": None, "step": 0,
            "started_at": None, "prompt_preview": "",
        }
        self._load()

    # ---- persistence -----------------------------------------------------
    def _load(self) -> None:
        try:
            data = json.loads(self._path.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                for sid, msgs in data.items():
                    if isinstance(msgs, list):
                        self._sessions[str(sid)] = [
                            m for m in msgs if isinstance(m, dict)
                            and "role" in m and "content" in m
                        ]
        except (OSError, ValueError):
            pass

    def _persist(self) -> None:
        if os.environ.get("VERITY_NO_PERSIST") == "1":
            return
        try:
            self._path.parent.mkdir(parents=True, exist_ok=True)
            tmp = self._path.with_suffix(".tmp")
            tmp.write_text(json.dumps(self._sessions, ensure_ascii=False),
                           encoding="utf-8")
            os.replace(tmp, self._path)
        except OSError:
            pass

    # ---- conversation history -------------------------------------------
    def get_history(self, session_id: str = "default") -> list[dict]:
        with self._lock:
            return [dict(m) for m in self._sessions.get(session_id or "default", [])]

    def append_turn(self, session_id: str, role: str, content) -> None:
        sid = session_id or "default"
        if not isinstance(content, str):
            try:
                content = json.dumps(content, ensure_ascii=False)
            except (TypeError, ValueError):
                content = str(content)
        with self._lock:
            msgs = self._sessions.setdefault(sid, [])
            msgs.append({"role": role, "content": content})
            self._trim(msgs)
            self._persist()

    def _trim(self, msgs: list[dict]) -> None:
        while len(msgs) > self._max_messages:
            msgs.pop(0)
        while msgs and sum(len(str(m.get("content", ""))) for m in msgs) > self._max_chars:
            msgs.pop(0)

    def reset_session(self, session_id: str = "default") -> dict:
        sid = session_id or "default"
        with self._lock:
            self._sessions.pop(sid, None)
            self._persist()
        return {"ok": True, "session_id": sid, "cleared": True}

    # ---- live run status -------------------------------------------------
    def start_run(self, session_id: str, prompt: str) -> dict:
        with self._lock:
            self._status.update({
                "busy": True, "run_id": uuid.uuid4().hex[:12],
                "session_id": session_id or "default", "phase": "thinking",
                "current_tool": None, "step": 0,
                "started_at": time.time(),
                "prompt_preview": (prompt or "")[:160],
            })
            return dict(self._status)

    def update_status(self, **fields) -> dict:
        with self._lock:
            self._status.update(fields)
            return dict(self._status)

    def finish_run(self) -> dict:
        with self._lock:
            self._status.update({
                "busy": False, "phase": "idle", "current_tool": None,
                "step": 0, "run_id": None, "started_at": None,
                "prompt_preview": "",
            })
            return dict(self._status)

    def is_busy(self) -> bool:
        with self._lock:
            return bool(self._status.get("busy"))

    def get_status(self) -> dict:
        with self._lock:
            return dict(self._status)
