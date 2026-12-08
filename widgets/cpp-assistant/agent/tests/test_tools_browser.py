import sqlite3
import sys
import types
from types import SimpleNamespace

import browser_profile
import tools_browser

# Ensure a stub Playwright module exists so _ensure_page() can be unit-tested
# even when the real package is not installed.
_fake_pw = types.ModuleType("playwright.sync_api")
_fake_pw.sync_playwright = lambda: None
sys.modules.setdefault("playwright", types.ModuleType("playwright"))
sys.modules.setdefault("playwright.sync_api", _fake_pw)


class FakePage:
    def __init__(self, url, title="Title"):
        self.url = url
        self._title = title
        self.goto_calls = []
        self.front_calls = 0
        self.closed = False

    def title(self):
        return self._title

    def is_closed(self):
        return self.closed

    def bring_to_front(self):
        self.front_calls += 1

    def goto(self, url, **kwargs):
        self.goto_calls.append(url)
        self.url = url


class FakeContext:
    def __init__(self, pages):
        self.pages = pages


class FakeProc:
    def poll(self):
        return None


def _use_pages(monkeypatch, pages):
    monkeypatch.setitem(tools_browser._state, "browser", None)
    monkeypatch.setitem(tools_browser._state, "context", FakeContext(pages))
    monkeypatch.setitem(tools_browser._state, "page", pages[0] if pages else None)
    monkeypatch.setitem(tools_browser._state, "mode", "cdp-attached")


def _make_source(root):
    default = root / "Default"
    default.mkdir(parents=True)
    conn = sqlite3.connect(default / "Cookies")
    conn.execute("CREATE TABLE cookies (host_key TEXT, name TEXT, value TEXT)")
    conn.execute("INSERT INTO cookies VALUES ('example.com', 'sid', 'secret')")
    conn.commit()
    conn.close()
    (default / "Preferences").write_text('{"profile": "main"}', encoding="utf-8")
    (root / "Local State").write_text('{"os_crypt": {}}', encoding="utf-8")
    storage = default / "Local Storage" / "leveldb"
    storage.mkdir(parents=True)
    (storage / "000003.log").write_text("data", encoding="utf-8")
    (default / "LOCK").write_text("", encoding="utf-8")
    (root / "SingletonLock").write_text("", encoding="utf-8")
    cache = default / "Cache"
    cache.mkdir()
    (cache / "junk").write_text("x", encoding="utf-8")


def test_sync_profile_copies_cookies_and_sessions(tmp_path):
    src = tmp_path / "main"
    dst = tmp_path / "agent"
    _make_source(src)

    result = browser_profile.sync_profile(src, dst)

    assert result["ok"] is True
    assert (dst / "Local State").exists()
    assert (dst / "Default" / "Preferences").exists()
    assert (dst / "Default" / "Local Storage" / "leveldb" / "000003.log").exists()
    assert not (dst / "SingletonLock").exists()
    assert not (dst / "Default" / "LOCK").exists()
    assert not (dst / "Default" / "Cache").exists()

    conn = sqlite3.connect(dst / "Default" / "Cookies")
    rows = conn.execute("SELECT host_key, name, value FROM cookies").fetchall()
    conn.close()
    assert rows == [("example.com", "sid", "secret")]


def test_sync_profile_never_mutates_source(tmp_path):
    src = tmp_path / "main"
    dst = tmp_path / "agent"
    _make_source(src)
    before = (src / "Default" / "Cookies").read_bytes()

    browser_profile.sync_profile(src, dst)

    assert (src / "Default" / "Cookies").read_bytes() == before
    assert (src / "SingletonLock").exists()
    assert (src / "Default" / "LOCK").exists()


def test_non_forced_sync_keeps_heavy_storage_but_forced_refreshes(tmp_path):
    src = tmp_path / "main"
    dst = tmp_path / "agent"
    _make_source(src)
    browser_profile.sync_profile(src, dst)

    heavy = dst / "Default" / "Local Storage" / "leveldb" / "000003.log"
    heavy.write_text("local-change", encoding="utf-8")

    browser_profile.sync_profile(src, dst, force=False)
    assert heavy.read_text(encoding="utf-8") == "local-change"

    browser_profile.sync_profile(src, dst, force=True)
    assert heavy.read_text(encoding="utf-8") == "data"


def test_sync_profile_rejects_identical_dirs(tmp_path):
    src = tmp_path / "same"
    _make_source(src)

    result = browser_profile.sync_profile(src, src)

    assert result["ok"] is False
    assert "identical" in result["error"]


def test_detect_source_profile_honors_override(tmp_path):
    src = tmp_path / "main"
    _make_source(src)

    assert browser_profile.detect_source_profile(override=str(src)) == src


def test_share_cookies_copies_into_agent_profile(tmp_path, monkeypatch):
    src = tmp_path / "main"
    dst = tmp_path / "agent"
    _make_source(src)

    cfg = SimpleNamespace(browser_share_cookies=True, browser_source_profile=str(src))
    monkeypatch.setattr(tools_browser, "_load_cfg", lambda: cfg)
    monkeypatch.setattr(tools_browser, "_default_browser_exec", lambda: "")

    result = tools_browser._share_cookies(dst)

    assert result["ok"] is True
    assert (dst / "Default" / "Cookies").exists()


def test_share_cookies_respects_disabled_flag(tmp_path, monkeypatch):
    cfg = SimpleNamespace(browser_share_cookies=False, browser_source_profile="")
    monkeypatch.setattr(tools_browser, "_load_cfg", lambda: cfg)

    result = tools_browser._share_cookies(tmp_path / "agent")

    assert result["ok"] is False
    assert result.get("skipped") is True


def test_status_reports_share_and_sync_state(monkeypatch, tmp_path):
    src = tmp_path / "main"
    _make_source(src)
    cfg = SimpleNamespace(browser_share_cookies=True, browser_source_profile=str(src))
    monkeypatch.setattr(tools_browser, "_load_cfg", lambda: cfg)
    monkeypatch.setattr(tools_browser, "_default_browser_exec", lambda: "")
    monkeypatch.setattr(tools_browser, "_profile_dir", lambda: tmp_path / "agent")
    monkeypatch.setattr(tools_browser, "_cdp_url", lambda: "")

    out = tools_browser.status()

    assert out["ok"] is True
    assert out["share_cookies"] is True
    assert out["source_profile"] == str(src)


def test_open_reuses_exact_tab_without_reload(monkeypatch):
    page = FakePage("https://gemini.google.com/")
    _use_pages(monkeypatch, [page])
    monkeypatch.setattr(tools_browser, "_ensure_page", lambda: page)
    monkeypatch.setitem(tools_browser._state, "page", page)

    out = tools_browser._op_open("https://gemini.google.com", False)

    assert out["ok"] is True
    assert out["reused"] is True
    assert out["match"] == "exact"
    assert out["navigated"] is False
    assert page.goto_calls == []
    assert page.front_calls == 1


def test_open_reuses_same_origin_tab_and_navigates(monkeypatch):
    page = FakePage("https://gemini.google.com/app/123")
    _use_pages(monkeypatch, [page])
    monkeypatch.setattr(tools_browser, "_ensure_page", lambda: page)

    out = tools_browser._op_open("https://gemini.google.com/settings", False)

    assert out["reused"] is True
    assert out["match"] == "origin"
    assert out["navigated"] is True
    assert page.goto_calls == ["https://gemini.google.com/settings"]


def test_open_reuses_blank_tab(monkeypatch):
    page = FakePage("about:blank")
    _use_pages(monkeypatch, [page])
    monkeypatch.setattr(tools_browser, "_ensure_page", lambda: page)

    out = tools_browser._op_open("https://example.com", False)

    assert out["match"] == "blank"
    assert page.goto_calls == ["https://example.com"]
    assert page.front_calls == 1


def test_list_tabs_reports_open_tabs(monkeypatch):
    first = FakePage("https://a.example/", "A")
    second = FakePage("https://b.example/", "B")
    _use_pages(monkeypatch, [first, second])
    monkeypatch.setitem(tools_browser._state, "page", second)

    out = tools_browser._op_list_tabs()

    assert out["ok"] is True
    assert out["count"] == 2
    assert out["active"] == 1
    assert out["tabs"][1]["url"] == "https://b.example/"


def test_ensure_page_attaches_without_relaunch(monkeypatch):
    page = FakePage("about:blank")
    browser = SimpleNamespace(contexts=[FakeContext([page])])
    fake_pw = SimpleNamespace(chromium=SimpleNamespace(
        connect_over_cdp=lambda url: browser))
    launched = {"n": 0}

    monkeypatch.setitem(tools_browser._state, "pw", fake_pw)
    monkeypatch.setitem(tools_browser._state, "page", None)
    monkeypatch.setitem(tools_browser._state, "browser", None)
    monkeypatch.setitem(tools_browser._state, "context", None)
    monkeypatch.setattr(tools_browser, "_cdp_url", lambda: "http://127.0.0.1:9222")
    monkeypatch.setattr(tools_browser, "_cdp_ready", lambda url, timeout: True)
    monkeypatch.setattr(tools_browser, "_launch_default",
                        lambda cdp: launched.__setitem__("n", launched["n"] + 1))

    got = tools_browser._ensure_page()

    assert got is page
    assert launched["n"] == 0
    assert tools_browser._state["mode"] == "cdp-attached"


def test_ensure_page_does_not_spawn_second_browser_while_booting(monkeypatch, tmp_path):
    fake_pw = SimpleNamespace(chromium=SimpleNamespace(
        connect_over_cdp=lambda url: SimpleNamespace(contexts=[])))
    monkeypatch.setenv("XDG_RUNTIME_DIR", str(tmp_path))
    monkeypatch.setitem(tools_browser._state, "pw", fake_pw)
    monkeypatch.setitem(tools_browser._state, "page", None)
    monkeypatch.setitem(tools_browser._state, "browser", None)
    monkeypatch.setitem(tools_browser._state, "context", None)
    monkeypatch.setitem(tools_browser._state, "proc", FakeProc())
    monkeypatch.setattr(tools_browser, "_cdp_url", lambda: "http://127.0.0.1:9222")
    monkeypatch.setattr(tools_browser, "_cdp_ready", lambda url, timeout: False)

    import pytest
    with pytest.raises(RuntimeError):
        tools_browser._ensure_page()


class FakeEvalPage:
    def __init__(self, url="https://x/", eval_result=None):
        self.url = url
        self._eval = eval_result
        self.front_calls = 0

    def evaluate(self, script):
        return self._eval

    def title(self):
        return "T"

    def bring_to_front(self):
        self.front_calls += 1


def test_eval_js_returns_bounded_json(monkeypatch):
    import tools_browser_dom
    page = FakeEvalPage(eval_result={"a": 1})
    monkeypatch.setattr(tools_browser, "_ensure_page", lambda: page)
    out = tools_browser_dom._op_eval("1+1")
    assert out["ok"] is True
    assert '"a": 1' in out["result"]


def test_dom_snapshot_lists_elements(monkeypatch):
    import tools_browser_dom
    page = FakeEvalPage(eval_result=[{"tag": "button", "selector": "#go"}])
    monkeypatch.setattr(tools_browser, "_ensure_page", lambda: page)
    out = tools_browser_dom._op_dom("body", 10)
    assert out["ok"] is True
    assert out["count"] == 1
    assert "#go" in out["elements"]


def test_switch_tab_by_index(monkeypatch):
    import tools_browser_dom
    a = FakeEvalPage("https://a/")
    b = FakeEvalPage("https://b/")
    monkeypatch.setattr(tools_browser, "_all_pages", lambda: [a, b])
    monkeypatch.setitem(tools_browser._state, "page", a)
    out = tools_browser_dom._op_switch_tab(1, "")
    assert out["index"] == 1
    assert out["url"] == "https://b/"
    assert b.front_calls == 1
    assert tools_browser._state["page"] is b


def test_switch_tab_by_url_substring(monkeypatch):
    import tools_browser_dom
    a = FakeEvalPage("https://a/")
    b = FakeEvalPage("https://web.whatsapp.com/")
    monkeypatch.setattr(tools_browser, "_all_pages", lambda: [a, b])
    out = tools_browser_dom._op_switch_tab(None, "whatsapp")
    assert out["url"] == "https://web.whatsapp.com/"
