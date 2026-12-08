"""Browser automation using the user's SYSTEM DEFAULT browser (Playwright over CDP).

All Playwright calls run on a single dedicated worker thread so FastAPI's threadpool
never triggers Playwright's greenlet thread-affinity crash.

Strategy on first use:
  1. Attach over CDP to an already-running debugging browser (the user's main browser).
  2. Otherwise launch the system default browser (e.g. Brave) with a remote-debugging
     port and a persistent profile, then attach. Logins survive across sessions.
  3. Last resort: Playwright's bundled Chromium with a persistent profile.
"""
from __future__ import annotations

import fcntl
import os
import queue
import shutil
import subprocess
import threading
import time
from pathlib import Path
from urllib.parse import urlsplit

import httpx

import browser_profile

_HOME = Path(os.path.expanduser("~"))

_cmd_q: "queue.Queue" = queue.Queue()
_state: dict = {"thread": None, "pw": None, "browser": None, "context": None,
                "page": None, "proc": None, "mode": None, "profile_sync": None}
_launch_lock = threading.Lock()

_CHROMIUM_FAMILY = (
    "brave", "brave-browser", "google-chrome", "google-chrome-stable",
    "chromium", "chromium-browser", "microsoft-edge", "microsoft-edge-stable",
)


# ---- Single worker thread ---------------------------------------------------

def _worker_loop() -> None:
    while True:
        job = _cmd_q.get()
        if job is None:
            break
        fn, args, kwargs, holder, done = job
        try:
            holder["result"] = fn(*args, **kwargs)
        except Exception as exc:  # noqa: BLE001 - surface everything to the caller
            holder["result"] = {"ok": False, "error": str(exc)}
        finally:
            done.set()


def _ensure_worker() -> None:
    if _state["thread"] is not None and _state["thread"].is_alive():
        return
    t = threading.Thread(target=_worker_loop, name="verity-browser", daemon=True)
    _state["thread"] = t
    t.start()


def _run(fn, *args, timeout: float = 120.0, **kwargs) -> dict:
    """Execute fn on the browser worker thread and return its result."""
    _ensure_worker()
    holder: dict = {}
    done = threading.Event()
    _cmd_q.put((fn, args, kwargs, holder, done))
    if not done.wait(timeout=timeout):
        return {"ok": False, "error": "browser operation timed out"}
    return holder.get("result", {"ok": False, "error": "no result"})


# ---- Browser discovery / launch --------------------------------------------

def _cdp_url() -> str:
    try:
        from config import load_config
        cfg = load_config()
        if getattr(cfg, "browser_cdp_url", ""):
            return cfg.browser_cdp_url.rstrip("/")
        if (getattr(cfg, "browser_mode", "default") or "default").lower() == "chromium":
            return ""
    except Exception:
        pass
    return (os.environ.get("VERITY_BROWSER_CDP_URL") or "http://127.0.0.1:9222").rstrip("/")


def _cdp_ready(url: str, timeout: float) -> bool:
    if not url:
        return False
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            r = httpx.get(url + "/json/version", timeout=1.0)
            if r.status_code == 200:
                return True
        except Exception:
            pass
        time.sleep(0.3)
    return False


def _default_browser_exec() -> str:
    """Resolve the desktop default browser to a Chromium-family executable."""
    desktop = ""
    for cmd in (["xdg-settings", "get", "default-web-browser"],
                ["xdg-mime", "query", "default", "x-scheme-handler/https"]):
        try:
            desktop += " " + subprocess.check_output(cmd, text=True, timeout=5).strip().lower()
        except Exception:
            pass
    for name in _CHROMIUM_FAMILY:
        if name in desktop:
            path = shutil.which(name)
            if path:
                return path
    for name in _CHROMIUM_FAMILY:
        path = shutil.which(name)
        if path:
            return path
    return ""


def _profile_dir() -> Path:
    """Pick a profile directory the (possibly snap-confined) browser can write."""
    override = os.environ.get("VERITY_BROWSER_PROFILE")
    if override:
        return Path(override)
    exe = _default_browser_exec()
    if exe.startswith("/snap/bin/"):
        snap = Path(exe).name
        return _HOME / "snap" / snap / "common" / "verity-agent-profile"
    return _HOME / "VerityBrowserProfile"


def _load_cfg():
    try:
        from config import load_config
        return load_config()
    except Exception:
        return None


def _share_cookies(profile: Path, force: bool = False) -> dict:
    """Copy the main browser's cookies/sessions into the agent profile (read-only)."""
    cfg = _load_cfg()
    if cfg is not None and not getattr(cfg, "browser_share_cookies", False):
        return {"ok": False, "skipped": True, "reason": "browser_share_cookies disabled"}
    exe = _default_browser_exec()
    override = getattr(cfg, "browser_source_profile", "") if cfg is not None else ""
    source = browser_profile.detect_source_profile(exe, override)
    if source is None:
        return {"ok": False, "error": "main browser profile not found"}
    try:
        if source.resolve() == profile.resolve():
            return {"ok": True, "source": str(source), "dest": str(profile),
                    "copied": [], "note": "agent already uses the main profile"}
    except OSError:
        pass
    result = browser_profile.sync_profile(source, profile, force=force)
    _state["profile_sync"] = result
    return result


def _launch_default(cdp_url: str) -> None:
    """Launch the system default browser with remote debugging, if possible."""
    exe = _default_browser_exec()
    if not exe:
        return
    try:
        port = cdp_url.rsplit(":", 1)[-1].split("/")[0] or "9222"
    except Exception:
        port = "9222"
    profile = _profile_dir()
    profile.mkdir(parents=True, exist_ok=True)
    args = [
        exe,
        f"--remote-debugging-port={port}",
        f"--user-data-dir={profile}",
        "--no-first-run",
        "--no-default-browser-check",
        "--disable-features=Translate",
        "about:blank",
    ]
    try:
        _state["proc"] = subprocess.Popen(
            args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
    except Exception:
        _state["proc"] = None


def _adopt(browser, mode: str):
    context = browser.contexts[0] if browser.contexts else browser.new_context()
    page = context.pages[0] if context.pages else context.new_page()
    _state.update({"browser": browser, "context": context, "page": page, "mode": mode})
    return page


def _launch_lock_path() -> Path:
    runtime = os.environ.get("XDG_RUNTIME_DIR") or "/tmp"
    return Path(runtime) / "verity-browser-launch.lock"


class _FileLock:
    """Best-effort cross-process advisory lock (no-op if the lock file is unusable)."""

    def __init__(self, path: Path):
        self.path = path
        self.fd = None

    def __enter__(self):
        try:
            self.fd = os.open(self.path, os.O_RDWR | os.O_CREAT, 0o644)
            fcntl.flock(self.fd, fcntl.LOCK_EX)
        except Exception:
            if self.fd is not None:
                try:
                    os.close(self.fd)
                except Exception:
                    pass
                self.fd = None
        return self

    def __exit__(self, *exc):
        if self.fd is not None:
            try:
                fcntl.flock(self.fd, fcntl.LOCK_UN)
            except Exception:
                pass
            try:
                os.close(self.fd)
            except Exception:
                pass
            self.fd = None


def _proc_alive(proc) -> bool:
    return proc is not None and proc.poll() is None


def _ensure_page():
    if _state["page"] is not None:
        try:
            _state["page"].title()
            return _state["page"]
        except Exception:
            _state["page"] = None

    from playwright.sync_api import sync_playwright

    if _state["pw"] is None:
        _state["pw"] = sync_playwright().start()
    pw = _state["pw"]

    cdp = _cdp_url()

    # 1) Attach to an already-running debugging browser (main browser / real logins).
    if cdp and _cdp_ready(cdp, timeout=1.0):
        return _adopt(pw.chromium.connect_over_cdp(cdp), "cdp-attached")

    # 2) Launch the default browser and attach; a kernel lock serialises launches.
    with _launch_lock:
        if _state["page"] is not None:
            try:
                _state["page"].title()
                return _state["page"]
            except Exception:
                _state["page"] = None
        if cdp and _cdp_ready(cdp, timeout=1.0):
            return _adopt(pw.chromium.connect_over_cdp(cdp), "cdp-attached")

        with _FileLock(_launch_lock_path()):
            if cdp and _cdp_ready(cdp, timeout=0.5):
                return _adopt(pw.chromium.connect_over_cdp(cdp), "cdp-attached")

            if cdp and not _proc_alive(_state.get("proc")):
                _state["profile_sync"] = _share_cookies(_profile_dir())
                _launch_default(cdp)

            if cdp and _cdp_ready(cdp, timeout=25.0):
                return _adopt(pw.chromium.connect_over_cdp(cdp), "default-browser")

            # The spawned browser may still be booting; wait rather than spawn a second one.
            if cdp and _proc_alive(_state.get("proc")):
                if _cdp_ready(cdp, timeout=15.0):
                    return _adopt(pw.chromium.connect_over_cdp(cdp), "default-browser")
                raise RuntimeError(
                    f"default browser is still starting but CDP is not ready on {cdp}"
                )

    # 3) Fallback only when no CDP browser was requested or it already exited.
    profile = _profile_dir()
    profile.mkdir(parents=True, exist_ok=True)
    _state["profile_sync"] = _share_cookies(profile)
    context = pw.chromium.launch_persistent_context(str(profile), headless=False)
    page = context.pages[0] if context.pages else context.new_page()
    _state.update({"browser": None, "context": context, "page": page, "mode": "playwright"})
    return page


# ---- Tab discovery / reuse --------------------------------------------------

def _page_closed(page) -> bool:
    try:
        return page.is_closed()
    except Exception:
        return False


def _all_pages() -> list:
    """Collect every open (non-closed) page across the browser's contexts."""
    pages: list = []
    browser = _state.get("browser")
    contexts = []
    if browser is not None:
        try:
            contexts = list(getattr(browser, "contexts", []) or [])
        except Exception:
            contexts = []
    if not contexts and _state.get("context") is not None:
        contexts = [_state["context"]]
    for ctx in contexts:
        try:
            pages.extend(list(getattr(ctx, "pages", []) or []))
        except Exception:
            continue
    return [p for p in pages if not _page_closed(p)]


def _normalize_url(url: str) -> tuple[str, str]:
    raw = (url or "").strip()
    try:
        parts = urlsplit(raw)
    except Exception:
        return "", raw
    if not parts.scheme or not parts.netloc:
        return "", raw
    origin = f"{parts.scheme}://{parts.netloc}".lower()
    path = parts.path or "/"
    if len(path) > 1:
        path = path.rstrip("/") or "/"
    return origin, path


def _is_blank_url(url: str) -> bool:
    u = (url or "").strip()
    return (not u or u == "about:blank" or u.startswith(
        ("chrome://newtab", "brave://newtab", "chrome://startpage", "about:home")))


def _find_reusable_tab(url: str):
    """Pick the best existing tab to reuse: exact -> origin -> blank -> any existing."""
    pages = _all_pages()
    if not pages:
        return None, "none"

    req_origin, req_path = _normalize_url(url)
    root_paths = ("", "/")
    origin_match = None

    if req_origin:
        for page in pages:
            try:
                origin, path = _normalize_url(page.url)
            except Exception:
                continue
            if origin != req_origin:
                continue
            if path == req_path or (req_path in root_paths and path in root_paths):
                return page, "exact"
            if origin_match is None:
                origin_match = page
        if origin_match is not None:
            return origin_match, "origin"

    for page in pages:
        try:
            if _is_blank_url(page.url):
                return page, "blank"
        except Exception:
            continue

    current = _state.get("page")
    if current is not None and current in pages:
        return current, "existing"
    return pages[0], "existing"


# ---- Internal operations (run on the worker thread) -------------------------

def _op_open(url: str, headless: bool) -> dict:
    if not url.startswith(("http://", "https://", "file://", "about:")):
        url = "https://" + url
    page = _ensure_page()
    match = "existing"
    try:
        reuse, match = _find_reusable_tab(url)
        if reuse is not None:
            page = reuse
    except Exception:
        match = "existing"

    _state["page"] = page
    try:
        page.bring_to_front()
    except Exception:
        pass

    req_origin, req_path = _normalize_url(url)
    page_origin, page_path = _normalize_url(page.url)
    same_exact = bool(
        req_origin and page_origin == req_origin
        and (page_path == req_path
             or (req_path in ("", "/") and page_path in ("", "/")))
    )

    navigated = False
    if not same_exact:
        page.goto(url, wait_until="domcontentloaded", timeout=45000)
        navigated = True

    return {"ok": True, "url": page.url, "title": page.title(),
            "via": _state["mode"], "reused": match != "none",
            "match": match, "navigated": navigated}


def _op_list_tabs() -> dict:
    pages = _all_pages()
    current = _state.get("page")
    tabs = []
    active = None
    for page in pages:
        try:
            url = page.url
            title = page.title()
        except Exception:
            continue
        if page is current:
            active = len(tabs)
        tabs.append({"index": len(tabs), "url": url, "title": title})
    return {"ok": True, "count": len(tabs), "active": active,
            "tabs": tabs, "via": _state["mode"]}


def _op_click(selector: str) -> dict:
    page = _ensure_page()
    page.click(selector, timeout=15000)
    return {"ok": True, "selector": selector, "url": page.url}


def _op_fill(selector: str, text: str) -> dict:
    page = _ensure_page()
    try:
        page.fill(selector, text, timeout=8000)
        return {"ok": True, "selector": selector}
    except Exception:
        loc = page.locator(selector).first
        loc.click(timeout=8000)
        page.keyboard.type(text)
        return {"ok": True, "selector": selector, "via": "keyboard"}


def _op_press(key: str) -> dict:
    page = _ensure_page()
    page.keyboard.press(key)
    return {"ok": True, "key": key}


def _op_click_text(text: str) -> dict:
    page = _ensure_page()
    page.get_by_text(text, exact=False).first.click(timeout=15000)
    return {"ok": True, "text": text, "url": page.url}


def _op_wait(seconds: float) -> dict:
    page = _ensure_page()
    time.sleep(max(0.0, min(float(seconds), 60.0)))
    return {"ok": True, "waited": seconds, "url": page.url}


def _op_wait_for_text(text: str, timeout: float) -> dict:
    page = _ensure_page()
    page.get_by_text(text, exact=False).first.wait_for(timeout=int(timeout * 1000))
    return {"ok": True, "text": text, "url": page.url}


def _op_text(max_chars: int) -> dict:
    page = _ensure_page()
    text = page.inner_text("body")
    if len(text) > max_chars:
        text = text[:max_chars] + "\n...[truncated]"
    return {"ok": True, "url": page.url, "title": page.title(), "text": text}


def _op_screenshot(path: str) -> dict:
    page = _ensure_page()
    out = Path(path)
    out.parent.mkdir(parents=True, exist_ok=True)
    page.screenshot(path=str(out), full_page=False)
    return {"ok": True, "path": str(out), "url": page.url}


def _op_sync_cookies() -> dict:
    return _share_cookies(_profile_dir(), force=True)


def _op_close() -> dict:
    try:
        if _state["context"] is not None and _state["browser"] is None:
            _state["context"].close()
        if _state["browser"] is not None:
            _state["browser"].close()
        if _state["pw"] is not None:
            _state["pw"].stop()
    except Exception:
        pass
    _state.update({"pw": None, "browser": None, "context": None,
                   "page": None, "proc": None, "mode": None})
    return {"ok": True}


# ---- Public API (thread-safe wrappers) -------------------------------------

def open_url(url: str, headless: bool = False) -> dict:
    return _run(_op_open, url, headless, timeout=60)


def list_tabs() -> dict:
    return _run(_op_list_tabs, timeout=20)


def click(selector: str) -> dict:
    return _run(_op_click, selector, timeout=30)


def fill(selector: str, text: str) -> dict:
    return _run(_op_fill, selector, text, timeout=30)


def press_key(key: str) -> dict:
    return _run(_op_press, key, timeout=20)


def click_text(text: str) -> dict:
    return _run(_op_click_text, text, timeout=30)


def wait(seconds: float = 1.0) -> dict:
    return _run(_op_wait, seconds, timeout=70)


def wait_for_text(text: str, timeout: float = 20.0) -> dict:
    return _run(_op_wait_for_text, text, timeout, timeout=timeout + 10)


def get_page_text(max_chars: int = 8000) -> dict:
    return _run(_op_text, max_chars, timeout=30)


def screenshot_page(path: str = "/tmp/verity_browser.png") -> dict:
    return _run(_op_screenshot, path, timeout=30)


def sync_cookies() -> dict:
    """Re-copy the main browser's cookies/sessions into the agent profile on demand."""
    return _run(_op_sync_cookies, timeout=120)


def status() -> dict:
    cfg = _load_cfg()
    profile = _profile_dir()
    exe = _default_browser_exec()
    override = getattr(cfg, "browser_source_profile", "") if cfg is not None else ""
    source = browser_profile.detect_source_profile(exe, override) if exe or override else None
    sync = _state.get("profile_sync")
    return {
        "ok": True,
        "connected": _state["page"] is not None,
        "mode": _state["mode"],
        "cdp_url": _cdp_url() or "(playwright bundle)",
        "browser": exe or "(not detected)",
        "profile": str(profile),
        "share_cookies": bool(getattr(cfg, "browser_share_cookies", False)),
        "source_profile": str(source) if source else None,
        "cookies_synced": bool(sync and sync.get("ok")),
        "last_sync": {
            "copied": len(sync.get("copied", [])) if isinstance(sync, dict) else 0,
            "errors": sync.get("errors", []) if isinstance(sync, dict) else [],
        } if sync else None,
    }


def close() -> dict:
    return _run(_op_close, timeout=20)
