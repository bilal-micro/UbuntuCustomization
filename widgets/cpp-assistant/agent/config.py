"""Configuration, auth token, and safety policy for the Verity Agent service."""
from __future__ import annotations

import json
import os
import secrets
import stat
from pathlib import Path

from pydantic import BaseModel

HOME = Path(os.path.expanduser("~"))
CONFIG_DIR = Path(os.environ.get("XDG_CONFIG_HOME", HOME / ".config")) / "theme-switcher"
AI_CONFIG_PATH = CONFIG_DIR / "ai-config.json"
TOKEN_PATH = CONFIG_DIR / "agent-token"


class AgentConfig(BaseModel):
    provider: str = "ollama"
    model: str = "llama3.2"
    endpoint: str = "http://localhost:11434/api/chat"
    api_key: str = ""
    vision_model: str = ""
    stt_endpoint: str = ""
    tts_engine: str = "piper"
    # Safety policy
    full_access: bool = True          # master switch: grant every privilege
    require_approval: bool = False    # effective default resolved in load_config()
    allow_outside_home: bool = False  # effective default resolved in load_config()
    browser_auto_approve: bool = True
    # Browser automation
    browser_mode: str = "default"     # "default" (system browser) | "chromium" (Playwright bundle)
    browser_cdp_url: str = ""         # e.g. http://127.0.0.1:9222 (empty = auto)
    browser_share_cookies: bool = True   # copy main-browser cookies/sessions into agent profile
    browser_source_profile: str = ""     # explicit main profile root (empty = auto-detect)
    # ReAct budget + Orchestrator control skill
    max_steps: int | None = None          # None or <= 0 = unlimited ReAct steps
    orchestrator_enabled: bool = True     # enable Verity's Orchestrator control skill
    orchestrator_url: str = "http://127.0.0.1:8080"
    orchestrator_auto_approve: bool = True  # auto-approve mutating orch_* calls
    # Server
    host: str = "127.0.0.1"
    port: int = 8765


def _as_bool(val, default: bool) -> bool:
    """Accept JSON booleans as well as \"true\"/\"false\"/1/0 strings."""
    if isinstance(val, bool):
        return val
    if isinstance(val, (int, float)):
        return bool(val)
    if isinstance(val, str):
        low = val.strip().lower()
        if low in ("1", "true", "yes", "on", "full", "all"):
            return True
        if low in ("0", "false", "no", "off", "none"):
            return False
    return default


def _default_endpoint(provider: str) -> str:
    if provider == "openrouter":
        return "https://openrouter.ai/api/v1/chat/completions"
    if provider == "opencode-go":
        return "https://opencode.ai/zen/go/v1/chat/completions"
    if provider == "opencode":
        return "https://opencode.ai/zen/v1/chat/completions"
    return "http://localhost:11434/api/chat"


def load_config() -> AgentConfig:
    """Load ai-config.json written by the theme-companion Vitesse UI."""
    data: dict = {}
    try:
        data = json.loads(AI_CONFIG_PATH.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        data = {}

    cfg = AgentConfig()
    if isinstance(data, dict):
        for field in ("provider", "model", "endpoint", "api_key",
                      "stt_endpoint", "tts_engine", "vision_model",
                      "browser_mode", "browser_cdp_url", "browser_source_profile",
                      "orchestrator_url"):
            val = data.get(field)
            if isinstance(val, str) and val:
                setattr(cfg, field, val)

        cfg.full_access = _as_bool(data.get("full_access"), cfg.full_access)
        cfg.browser_share_cookies = _as_bool(
            data.get("browser_share_cookies"), cfg.browser_share_cookies)
        cfg.browser_auto_approve = _as_bool(
            data.get("browser_auto_approve"),
            cfg.full_access or cfg.browser_auto_approve,
        )

        cfg.orchestrator_enabled = _as_bool(
            data.get("orchestrator_enabled"), cfg.orchestrator_enabled)
        cfg.orchestrator_auto_approve = _as_bool(
            data.get("orchestrator_auto_approve"),
            cfg.full_access or cfg.orchestrator_auto_approve,
        )
        cfg.orchestrator_url = (cfg.orchestrator_url or "").rstrip("/")

        # max_steps: None / missing / non-positive => unlimited ReAct steps.
        if "max_steps" in data:
            try:
                steps = int(data.get("max_steps"))
            except (TypeError, ValueError):
                steps = None
            cfg.max_steps = steps if (steps is not None and steps > 0) else None

        # Explicit booleans win; otherwise derive from the full_access master switch.
        if "require_approval" in data:
            cfg.require_approval = _as_bool(data.get("require_approval"), cfg.require_approval)
        else:
            cfg.require_approval = not cfg.full_access

        if "allow_outside_home" in data:
            cfg.allow_outside_home = _as_bool(
                data.get("allow_outside_home"), cfg.allow_outside_home)
        else:
            cfg.allow_outside_home = cfg.full_access

    if not cfg.endpoint or cfg.endpoint == AgentConfig().endpoint:
        cfg.endpoint = _default_endpoint(cfg.provider)
    return cfg


def ensure_token() -> str:
    """Return the shared agent token, creating a 0600 file on first use."""
    try:
        token = TOKEN_PATH.read_text(encoding="utf-8").strip()
        if token:
            return token
    except OSError:
        pass

    token = secrets.token_urlsafe(32)
    CONFIG_DIR.mkdir(parents=True, exist_ok=True)
    TOKEN_PATH.write_text(token + "\n", encoding="utf-8")
    try:
        os.chmod(TOKEN_PATH, stat.S_IRUSR | stat.S_IWUSR)
    except OSError:
        pass
    return token


def verify_token(candidate: str | None) -> bool:
    """Constant-time token check. Empty candidate fails."""
    if not candidate:
        return False
    expected = ensure_token()
    return secrets.compare_digest(candidate.strip(), expected)
