"""LLM helpers (text + multimodal) shared by the orchestrator and vision modules.

Requests are tracked so an active HTTP call can be aborted immediately when the
user presses Stop (closing the underlying ``httpx`` client raises inside the
in-flight request rather than waiting for the 120s/180s timeout).
"""
from __future__ import annotations

import threading

import httpx

from config import AgentConfig, load_config


class CancelledError(Exception):
    """Raised when a chat/vision request is cancelled before completion."""


_active_lock = threading.Lock()
_active_clients: set[httpx.Client] = set()


def abort_active_requests() -> int:
    """Close every in-flight HTTP client so blocked requests return promptly."""
    with _active_lock:
        clients = list(_active_clients)
        _active_clients.clear()
    for client in clients:
        try:
            client.close()
        except Exception:
            pass
    return len(clients)


def _headers(cfg: AgentConfig) -> dict:
    headers = {"Content-Type": "application/json"}
    if cfg.api_key:
        headers["Authorization"] = f"Bearer {cfg.api_key}"
    if cfg.provider == "openrouter":
        headers["HTTP-Referer"] = "https://localhost"
        headers["X-Title"] = "VerityCompanion"
    if cfg.provider in ("opencode", "opencode-go"):
        headers["x-opencode-session"] = "ses_verity_companion"
        headers["x-opencode-client"] = "opencode"
    return headers


def _is_ollama(cfg: AgentConfig) -> bool:
    return cfg.provider == "ollama"


def _post(cfg: AgentConfig, body: dict, timeout: float,
          cancel_event: threading.Event | None) -> dict:
    if cancel_event is not None and cancel_event.is_set():
        raise CancelledError("cancelled")
    client = httpx.Client(timeout=timeout)
    with _active_lock:
        _active_clients.add(client)
    try:
        if cancel_event is not None and cancel_event.is_set():
            raise CancelledError("cancelled")
        resp = client.post(cfg.endpoint, json=body, headers=_headers(cfg))
        resp.raise_for_status()
        data = resp.json()
        if cancel_event is not None and cancel_event.is_set():
            raise CancelledError("cancelled")
        return data
    except CancelledError:
        raise
    except Exception as exc:  # noqa: BLE001
        if cancel_event is not None and cancel_event.is_set():
            raise CancelledError("cancelled") from exc
        raise
    finally:
        with _active_lock:
            _active_clients.discard(client)
        try:
            client.close()
        except Exception:
            pass


def _content(data: dict, ollama: bool) -> str:
    if ollama:
        return (data.get("message") or {}).get("content", "") or ""
    choices = data.get("choices") or []
    if not choices:
        return ""
    return (choices[0].get("message") or {}).get("content", "") or ""


def chat(cfg: AgentConfig | None, messages: list[dict], temperature: float = 0.3,
         timeout: float = 120.0,
         cancel_event: threading.Event | None = None) -> str:
    """Send a text chat completion and return the assistant message text."""
    cfg = cfg or load_config()
    if _is_ollama(cfg):
        body = {
            "model": cfg.model,
            "stream": False,
            "messages": messages,
            "options": {"temperature": temperature},
        }
    else:
        body = {"model": cfg.model, "messages": messages, "temperature": temperature}

    data = _post(cfg, body, timeout, cancel_event)
    return _content(data, _is_ollama(cfg))


def vision(cfg: AgentConfig | None, prompt: str, image_b64: str,
           mime: str = "image/png", timeout: float = 180.0,
           cancel_event: threading.Event | None = None) -> str:
    """Send an image + prompt to a multimodal model and return the text answer."""
    cfg = cfg or load_config()
    model = cfg.vision_model or cfg.model

    if _is_ollama(cfg):
        body = {
            "model": model,
            "stream": False,
            "messages": [{"role": "user", "content": prompt, "images": [image_b64]}],
        }
    else:
        body = {
            "model": model,
            "messages": [{
                "role": "user",
                "content": [
                    {"type": "text", "text": prompt},
                    {"type": "image_url",
                     "image_url": {"url": f"data:{mime};base64,{image_b64}"}},
                ],
            }],
        }

    data = _post(cfg, body, timeout, cancel_event)
    return _content(data, _is_ollama(cfg))
