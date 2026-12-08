"""Execution tools: run bash commands and Python snippets in subprocesses."""
from __future__ import annotations

import os
import subprocess
import sys

MAX_OUTPUT_CHARS = 20000
DEFAULT_TIMEOUT = 30


def _truncate(text: str) -> str:
    if len(text) > MAX_OUTPUT_CHARS:
        return text[:MAX_OUTPUT_CHARS] + f"\n...[truncated {len(text) - MAX_OUTPUT_CHARS} chars]"
    return text


def _finish(proc: subprocess.CompletedProcess) -> dict:
    return {
        "ok": proc.returncode == 0,
        "returncode": proc.returncode,
        "stdout": _truncate(proc.stdout or ""),
        "stderr": _truncate(proc.stderr or ""),
    }


def exec_bash(command: str, cwd: str | None = None, timeout: int = DEFAULT_TIMEOUT) -> dict:
    try:
        proc = subprocess.run(
            command,
            shell=True,
            capture_output=True,
            text=True,
            timeout=timeout,
            cwd=os.path.expanduser(cwd) if cwd else None,
        )
        return _finish(proc)
    except subprocess.TimeoutExpired:
        return {"ok": False, "error": f"command timed out after {timeout}s"}
    except Exception as exc:
        return {"ok": False, "error": str(exc)}


def exec_python(code: str, timeout: int = DEFAULT_TIMEOUT) -> dict:
    try:
        proc = subprocess.run(
            [sys.executable, "-c", code],
            capture_output=True,
            text=True,
            timeout=timeout,
        )
        return _finish(proc)
    except subprocess.TimeoutExpired:
        return {"ok": False, "error": f"python snippet timed out after {timeout}s"}
    except Exception as exc:
        return {"ok": False, "error": str(exc)}
