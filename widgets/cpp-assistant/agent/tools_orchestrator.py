"""Orchestrator control skill: drive the local Orchestrator web API from Verity.

Every public function returns a plain ``dict`` (``{"ok": True, ...}`` or
``{"ok": False, "error": ...}``) so the ReAct loop can feed the result straight
back to the model. The whole skill is gated behind ``orchestrator_enabled`` in
``ai-config.json``.
"""
from __future__ import annotations

import time

import httpx

from config import load_config

_DEFAULT_TIMEOUT = 15.0
_MAX_MSG_CHARS = 600


def _disabled() -> dict:
    return {
        "ok": False,
        "error": "Orchestrator skill is disabled in settings (orchestrator_enabled=false).",
    }


def _base(cfg) -> str:
    return (cfg.orchestrator_url or "").rstrip("/")


def _request(cfg, method: str, path: str, *, body: dict | None = None,
             timeout: float = _DEFAULT_TIMEOUT) -> dict:
    """Issue one HTTP request and normalise success/error into a dict."""
    url = _base(cfg) + path
    try:
        with httpx.Client(timeout=timeout) as client:
            resp = client.request(method, url, json=body)
            resp.raise_for_status()
            data = resp.json()
    except httpx.HTTPStatusError as exc:
        detail = ""
        try:
            detail = exc.response.text[:500]
        except Exception:  # noqa: BLE001
            detail = str(exc)
        code = exc.response.status_code if exc.response is not None else "?"
        return {"ok": False, "error": f"HTTP {code} from Orchestrator: {detail}"}
    except httpx.HTTPError as exc:
        return {"ok": False, "error": f"Orchestrator unreachable at {url}: {exc}"}
    except ValueError as exc:
        return {"ok": False, "error": f"Invalid Orchestrator response: {exc}"}
    return {"ok": True, "data": data}


def _items(data, *keys) -> list:
    """Return a list from either a bare list or a dict under the given keys."""
    if isinstance(data, list):
        return data
    if isinstance(data, dict):
        for key in keys:
            value = data.get(key)
            if isinstance(value, list):
                return value
    return []


def _trim(text, limit: int = _MAX_MSG_CHARS) -> str:
    text = str(text or "")
    return text if len(text) <= limit else text[:limit] + "\u2026"


def health() -> dict:
    cfg = load_config()
    if not cfg.orchestrator_enabled:
        return _disabled()
    res = _request(cfg, "GET", "/api/health")
    if not res["ok"]:
        return res
    data = res["data"] if isinstance(res["data"], dict) else {}
    return {
        "ok": True,
        "status": data.get("status"),
        "agy_running": data.get("agy_running"),
        "active_run_chat_ids": data.get("active_run_chat_ids", []),
        "default_repo_path": data.get("default_repo_path"),
    }


def list_repos() -> dict:
    cfg = load_config()
    if not cfg.orchestrator_enabled:
        return _disabled()
    res = _request(cfg, "GET", "/api/repos")
    if not res["ok"]:
        return res
    repos = []
    for repo in _items(res["data"], "repos"):
        if not isinstance(repo, dict):
            continue
        repos.append({
            "name": repo.get("name"),
            "repo_path": repo.get("path") or repo.get("repo_path"),
            "is_dirty": repo.get("is_dirty"),
            "running_count": repo.get("running_count",
                                      len(repo.get("active_run_chat_ids") or [])),
            "chat_count": len(repo.get("chats") or []),
        })
    return {"ok": True, "repos": repos}


def list_chats(repo_name: str) -> dict:
    cfg = load_config()
    if not cfg.orchestrator_enabled:
        return _disabled()
    res = _request(cfg, "GET", f"/api/repos/{repo_name}/chats")
    if not res["ok"]:
        return res
    chats = []
    for chat in _items(res["data"], "chats"):
        if not isinstance(chat, dict):
            continue
        chats.append({
            "chat_id": chat.get("chat_id"),
            "title": chat.get("title"),
            "chat_type": chat.get("chat_type"),
            "active_role": chat.get("active_role"),
            "status": chat.get("status"),
            "provider": chat.get("provider"),
            "model": chat.get("model"),
        })
    return {"ok": True, "repo_name": repo_name, "chats": chats}


def create_chat(repo_name: str, title: str = "New Chat",
                chat_type: str = "logic_planner", active_role: str = "plan",
                provider: str | None = None, model: str | None = None,
                level: str | None = None,
                active_skills: list[str] | None = None) -> dict:
    cfg = load_config()
    if not cfg.orchestrator_enabled:
        return _disabled()
    body: dict = {"title": title, "chat_type": chat_type, "active_role": active_role}
    for key, value in (("provider", provider), ("model", model),
                       ("level", level), ("active_skills", active_skills)):
        if value:
            body[key] = value
    res = _request(cfg, "POST", f"/api/repos/{repo_name}/chats", body=body)
    if not res["ok"]:
        return res
    data = res["data"] if isinstance(res["data"], dict) else {}
    return {
        "ok": True,
        "chat_id": data.get("chat_id"),
        "repo_name": data.get("repo_name", repo_name),
        "title": data.get("title"),
        "chat_type": data.get("chat_type"),
        "active_role": data.get("active_role"),
        "status": data.get("status"),
        "provider": data.get("provider"),
        "model": data.get("model"),
    }


def run_chat(chat_id: str, prompt: str, role: str | None = None,
             mode: str | None = None, provider: str | None = None,
             model: str | None = None, level: str | None = None,
             selected_skills: list[str] | None = None) -> dict:
    cfg = load_config()
    if not cfg.orchestrator_enabled:
        return _disabled()
    body: dict = {"prompt": prompt}
    for key, value in (("role", role), ("mode", mode), ("provider", provider),
                       ("model", model), ("level", level),
                       ("selected_skills", selected_skills)):
        if value:
            body[key] = value
    res = _request(cfg, "POST", f"/api/chats/{chat_id}/run", body=body)
    if not res["ok"]:
        return res
    data = res["data"] if isinstance(res["data"], dict) else {}
    summary = {"ok": True, "chat_id": chat_id, "status": data.get("status", "started")}
    for key in ("message_id", "run_id", "started_at"):
        if key in data:
            summary[key] = data[key]
    return summary


def get_messages(chat_id: str, limit: int = 10) -> dict:
    cfg = load_config()
    if not cfg.orchestrator_enabled:
        return _disabled()
    res = _request(cfg, "GET",
                   f"/api/chats/{chat_id}/messages?limit={int(limit)}")
    if not res["ok"]:
        return res
    data = res["data"] if isinstance(res["data"], dict) else {}
    messages = []
    for msg in _items(data, "messages"):
        if not isinstance(msg, dict):
            continue
        messages.append({"role": msg.get("role"),
                         "content": _trim(msg.get("content"))})
    chat = data.get("chat") if isinstance(data.get("chat"), dict) else {}
    return {
        "ok": True,
        "chat_id": chat_id,
        "title": chat.get("title"),
        "status": data.get("status"),
        "is_running": data.get("is_running"),
        "messages": messages,
    }


def wait_chat(chat_id: str, timeout: float = 120.0,
              poll_interval: float = 2.0) -> dict:
    cfg = load_config()
    if not cfg.orchestrator_enabled:
        return _disabled()
    deadline = time.monotonic() + max(0.0, float(timeout))
    interval = max(0.1, min(float(poll_interval), 5.0))
    last: dict = {}
    while True:
        snapshot = get_messages(chat_id, limit=5)
        if not snapshot.get("ok"):
            return snapshot
        last = snapshot
        if not snapshot.get("is_running"):
            messages = snapshot.get("messages") or []
            return {
                "ok": True,
                "chat_id": chat_id,
                "status": snapshot.get("status"),
                "is_running": False,
                "timed_out": False,
                "last_message": messages[-1] if messages else None,
            }
        if time.monotonic() >= deadline:
            messages = last.get("messages") or []
            return {
                "ok": True,
                "chat_id": chat_id,
                "status": last.get("status"),
                "is_running": True,
                "timed_out": True,
                "last_message": messages[-1] if messages else None,
            }
        time.sleep(interval)


def stop_chat(chat_id: str) -> dict:
    cfg = load_config()
    if not cfg.orchestrator_enabled:
        return _disabled()
    res = _request(cfg, "POST", f"/api/chats/{chat_id}/stop")
    if not res["ok"]:
        return res
    data = res["data"] if isinstance(res["data"], dict) else {}
    return {"ok": True, "chat_id": chat_id,
            "stopped": data.get("stopped"), "status": data.get("status")}


def update_chat(chat_id: str, title: str | None = None,
                chat_type: str | None = None, active_role: str | None = None,
                provider: str | None = None, model: str | None = None,
                level: str | None = None) -> dict:
    cfg = load_config()
    if not cfg.orchestrator_enabled:
        return _disabled()
    body: dict = {}
    for key, value in (("title", title), ("chat_type", chat_type),
                       ("active_role", active_role), ("provider", provider),
                       ("model", model), ("level", level)):
        if value is not None:
            body[key] = value
    if not body:
        return {"ok": False, "error": "Provide at least one field to update."}
    res = _request(cfg, "PATCH", f"/api/chats/{chat_id}", body=body)
    if not res["ok"]:
        return res
    data = res["data"] if isinstance(res["data"], dict) else {}
    return {
        "ok": True,
        "chat_id": data.get("chat_id", chat_id),
        "title": data.get("title"),
        "active_role": data.get("active_role"),
        "status": data.get("status"),
    }


def handoff_chat(chat_id: str, target_role: str = "edit",
                 title: str | None = None, use_llm: bool = False) -> dict:
    cfg = load_config()
    if not cfg.orchestrator_enabled:
        return _disabled()
    body: dict = {"target_role": target_role, "use_llm": bool(use_llm)}
    if title:
        body["title"] = title
    res = _request(cfg, "POST", f"/api/chats/{chat_id}/handoff", body=body)
    if not res["ok"]:
        return res
    data = res["data"] if isinstance(res["data"], dict) else {}
    return {
        "ok": True,
        "source_chat_id": chat_id,
        "new_chat_id": data.get("chat_id"),
        "title": data.get("title"),
        "active_role": data.get("active_role"),
    }
