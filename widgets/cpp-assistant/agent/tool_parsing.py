"""Tool-call parsing and text sanitization for the Verity agent.

Supports three tool-call dialects:
  1. Fenced/raw JSON:  ```json {"tool": "...", "arguments": {...}} ```
  2. XML-ish wrapper:  <tool_call>{"tool": "...", ...}</tool_call>
  3. DeepSeek DSML:    <｜DSML｜function_calls><｜DSML｜invoke name="..."> ...

The DSML dialect is emitted natively by some models (e.g. deepseek-v4.1-flash)
using either the fullwidth bar (U+FF5C) or the ASCII bar. When the parser fails
to recognise DSML the raw markup leaks into chat tokens and TTS, so the markers
are stripped defensively here as well.
"""
from __future__ import annotations

import json
import re

_JSON_BLOCK = re.compile(r"```(?:json)?\s*(\{.*?\})\s*```", re.S)
_TOOL_CALL = re.compile(r"<tool_call>\s*(\{.*?\})\s*</tool_call>", re.S | re.I)

_BAR = r"[|｜]"
_TK_OPEN = r"<\s*" + _BAR + r"\s*DSML\s*" + _BAR
_TK_CLOSE = r"<\s*/\s*" + _BAR + r"\s*DSML\s*" + _BAR

_DSML_INVOKE = re.compile(
    _TK_OPEN + r"\s*invoke\s+name\s*=\s*\"([^\"]+)\"", re.I)
_DSML_PARAM = re.compile(
    _TK_OPEN + r"\s*parameter\s+name\s*=\s*\"(?P<name>[^\"]+)\"\s*"
    r"(?:string\s*=\s*\"(?P<string>true|false)\"\s*)?>(?P<value>.*?)"
    r"(?=" + _TK_OPEN + r"\s*parameter\b|"
    + _TK_CLOSE + r"\s*(?:parameter|invoke|calls|function_?calls)\b|$)",
    re.I | re.S)

# Whole-block removals used for sanitising leaked markup.
_DSML_FULL = re.compile(
    _TK_OPEN + r"\s*(?:function_)?calls\s*>.*?"
    r"(?:" + _TK_CLOSE + r"\s*(?:function_)?calls\s*>|$)", re.I | re.S)
_DSML_INVOKE_BLOCK = re.compile(
    _TK_OPEN + r"\s*invoke\b.*?"
    r"(?:" + _TK_CLOSE + r"\s*invoke\s*>|$)", re.I | re.S)
_SPURIOUS_OPEN = re.compile(_TK_OPEN + r"\s*[A-Za-z_]*\s*>?")
_SPURIOUS_CLOSE = re.compile(_TK_CLOSE + r"\s*[A-Za-z_]*\s*>?")

_DASH_MAP = {"\u2014": ", ", "\u2013": "-", "\u2212": "-", "\u2018": "'",
             "\u2019": "'", "\u201c": '"', "\u201d": '"', "\u2026": "..."}


def _try_json(raw: str):
    try:
        return json.loads(raw)
    except Exception:
        return None


def _match(obj, tools, cfg):
    if not isinstance(obj, dict):
        return None
    name = obj.get("tool") or obj.get("name")
    args = obj.get("arguments") or obj.get("args") or {}
    if not isinstance(name, str) or not isinstance(args, dict):
        return None
    if tools is not None and name not in tools:
        return None
    if (cfg is not None and name.startswith("orch_")
            and not getattr(cfg, "orchestrator_enabled", True)):
        return None
    return name, args


def _coerce(raw: str, is_string):
    raw = raw.strip()
    if is_string is None or is_string.lower() == "true":
        return raw
    low = raw.lower()
    if low == "true":
        return True
    if low == "false":
        return False
    if low in ("null", "none"):
        return None
    try:
        return int(raw)
    except ValueError:
        pass
    try:
        return float(raw)
    except ValueError:
        pass
    return raw


def parse_dsml(text: str, tools=None, cfg=None):
    """Parse the first valid DSML invoke into ``(name, args)`` or ``None``."""
    text = text or ""
    if not _DSML_INVOKE.search(text):
        return None
    for im in _DSML_INVOKE.finditer(text):
        name = (im.group(1) or "").strip()
        if not name or (tools is not None and name not in tools):
            continue
        if (cfg is not None and name.startswith("orch_")
                and not getattr(cfg, "orchestrator_enabled", True)):
            continue
        start = im.end()
        nxt = _DSML_INVOKE.search(text, start)
        block = text[start:nxt.start() if nxt else len(text)]
        args: dict = {}
        for pm in _DSML_PARAM.finditer(block):
            args[pm.group("name")] = _coerce(pm.group("value"), pm.group("string"))
        return name, args
    return None


def parse_tool_call(text: str, tools=None, cfg=None):
    """Return ``(tool_name, arguments)`` for the first valid call, else ``None``."""
    text = text or ""
    for raw in _JSON_BLOCK.findall(text) + [text.strip()]:
        hit = _match(_try_json(raw), tools, cfg)
        if hit:
            return hit
    for m in _TOOL_CALL.finditer(text):
        hit = _match(_try_json(m.group(1)), tools, cfg)
        if hit:
            return hit
    return parse_dsml(text, tools, cfg)


def strip_tool_markup(text: str) -> str:
    """Remove any residual tool-call / DSML markup from user-facing text."""
    if not text:
        return ""
    out = _TOOL_CALL.sub("", text)
    out = _DSML_FULL.sub("", out)
    out = _DSML_INVOKE_BLOCK.sub("", out)
    out = _SPURIOUS_OPEN.sub("", out)
    out = _SPURIOUS_CLOSE.sub("", out)
    return out


def strip_json(text: str) -> str:
    out = _JSON_BLOCK.sub("", text or "")
    out = _TOOL_CALL.sub("", out)
    return strip_tool_markup(out).strip()


def to_plain_text(text: str) -> str:
    """Strip Markdown, typographic formatting, and leaked tool markup."""
    if not text:
        return ""
    out = strip_tool_markup(text)
    for src, dst in _DASH_MAP.items():
        out = out.replace(src, dst)
    # Keep the content of fenced code blocks but drop the fences.
    out = re.sub(r"```[^\n]*\n?", "", out)
    # Inline code -> plain.
    out = re.sub(r"`([^`]*)`", r"\1", out)
    # Bold / strong.
    out = re.sub(r"\*\*(.+?)\*\*", r"\1", out, flags=re.S)
    out = re.sub(r"__(.+?)__", r"\1", out, flags=re.S)
    # ATX headings.
    out = re.sub(r"(?m)^\s{0,3}#{1,6}\s*", "", out)
    # Bullet markers only when followed by whitespace (protects negative numbers).
    out = re.sub(r"(?m)^\s*[-*\u2022]\s+", "", out)
    # Numbered list markers.
    out = re.sub(r"(?m)^\s*\d+[.)]\s+", "", out)
    # Blockquote markers.
    out = re.sub(r"(?m)^\s*>\s?", "", out)
    out = re.sub(r"\n{3,}", "\n\n", out)
    # Any leftover stray formatting asterisks/backticks used as emphasis.
    out = out.replace("**", "").replace("__", "")
    # Tidy spacing left behind by stripped markers/dashes.
    out = re.sub(r"[ \t]{2,}", " ", out)
    out = re.sub(r"\s+([,.;:!?])", r"\1", out)
    return out.strip()
