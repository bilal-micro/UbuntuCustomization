import json

import httpx
import pytest

import tools_orchestrator
from config import AgentConfig


class _FakeResponse:
    def __init__(self, payload, status_code=200):
        self._payload = payload
        self.status_code = status_code
        self.text = json.dumps(payload)

    def json(self):
        return self._payload

    def raise_for_status(self):
        if self.status_code >= 400:
            req = httpx.Request("GET", "http://test")
            raise httpx.HTTPStatusError("error", request=req, response=self)


class _FakeClient:
    calls: list = []
    response = None
    error = None

    def __init__(self, *args, **kwargs):
        pass

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False

    def request(self, method, url, json=None):
        _FakeClient.calls.append({"method": method, "url": url, "json": json})
        if _FakeClient.error is not None:
            raise _FakeClient.error
        return _FakeClient.response


@pytest.fixture
def fake(monkeypatch):
    _FakeClient.calls = []
    _FakeClient.response = _FakeResponse({})
    _FakeClient.error = None
    monkeypatch.setattr(tools_orchestrator.httpx, "Client", _FakeClient)
    cfg = AgentConfig(orchestrator_enabled=True,
                      orchestrator_url="http://127.0.0.1:8080/",
                      orchestrator_auto_approve=True)
    monkeypatch.setattr(tools_orchestrator, "load_config", lambda: cfg)

    def set_response(payload, status_code=200):
        _FakeClient.response = _FakeResponse(payload, status_code)

    def set_error(exc):
        _FakeClient.error = exc

    return {"set_response": set_response, "set_error": set_error,
            "calls": _FakeClient.calls, "cfg": cfg}


def test_disabled_guard(monkeypatch):
    monkeypatch.setattr(tools_orchestrator, "load_config",
                        lambda: AgentConfig(orchestrator_enabled=False))
    out = tools_orchestrator.health()
    assert out["ok"] is False
    assert "disabled" in out["error"]


def test_health_ok(fake):
    fake["set_response"]({"status": "ok", "agy_running": True,
                          "active_run_chat_ids": ["a"],
                          "default_repo_path": "/x"})
    out = tools_orchestrator.health()
    assert out == {"ok": True, "status": "ok", "agy_running": True,
                   "active_run_chat_ids": ["a"], "default_repo_path": "/x"}
    assert fake["calls"][0]["url"] == "http://127.0.0.1:8080/api/health"


def test_list_repos_compact(fake):
    fake["set_response"]({"repos": [
        {"name": "R", "path": "/r", "is_dirty": True,
         "chats": [{"chat_id": "1"}, {"chat_id": "2"}]}]})
    out = tools_orchestrator.list_repos()
    assert out["ok"] is True
    assert out["repos"][0]["name"] == "R"
    assert out["repos"][0]["chat_count"] == 2


def test_list_chats(fake):
    fake["set_response"]({"chats": [
        {"chat_id": "c1", "title": "T", "chat_type": "logic_planner",
         "active_role": "plan", "status": "idle",
         "provider": "opencode", "model": "m"}]})
    out = tools_orchestrator.list_chats("R")
    assert out["ok"] is True
    assert out["chats"][0]["chat_id"] == "c1"
    assert fake["calls"][0]["url"].endswith("/api/repos/R/chats")


def test_create_chat_posts_body(fake):
    fake["set_response"]({"chat_id": "new1", "repo_name": "R", "title": "T",
                          "chat_type": "logic_planner", "active_role": "plan",
                          "status": "idle"})
    out = tools_orchestrator.create_chat("R", title="T", active_skills=["s"])
    assert out["ok"] is True
    assert out["chat_id"] == "new1"
    body = fake["calls"][0]["json"]
    assert body["chat_type"] == "logic_planner"
    assert body["active_role"] == "plan"
    assert body["active_skills"] == ["s"]


def test_run_chat_body(fake):
    fake["set_response"]({"status": "running", "message_id": 5})
    out = tools_orchestrator.run_chat("c1", "do it", role="plan")
    assert out["ok"] is True
    assert out["status"] == "running"
    assert fake["calls"][0]["json"] == {"prompt": "do it", "role": "plan"}


def test_get_messages_trims(fake):
    fake["set_response"]({"chat": {"title": "T"}, "is_running": False,
                          "status": "idle",
                          "messages": [{"role": "assistant", "content": "x" * 2000}]})
    out = tools_orchestrator.get_messages("c1", limit=3)
    assert out["ok"] is True
    assert len(out["messages"][0]["content"]) <= 601
    assert fake["calls"][0]["url"].endswith("/api/chats/c1/messages?limit=3")


def test_wait_chat_completes(fake):
    fake["set_response"]({"is_running": False, "status": "idle",
                          "messages": [{"role": "assistant", "content": "done"}]})
    out = tools_orchestrator.wait_chat("c1", timeout=5, poll_interval=0.1)
    assert out["ok"] is True
    assert out["timed_out"] is False
    assert out["last_message"]["content"] == "done"


def test_wait_chat_timeout(fake):
    fake["set_response"]({"is_running": True, "status": "running",
                          "messages": [{"role": "assistant", "content": "still"}]})
    out = tools_orchestrator.wait_chat("c1", timeout=0, poll_interval=0.1)
    assert out["ok"] is True
    assert out["timed_out"] is True


def test_stop_update_handoff(fake):
    busy = {"status": "stopped", "stopped": True, "chat_id": "c1",
            "title": "T", "active_role": "edit"}
    fake["set_response"](busy)
    assert tools_orchestrator.stop_chat("c1")["stopped"] is True
    assert tools_orchestrator.update_chat("c1", title="T")["title"] == "T"
    assert tools_orchestrator.handoff_chat("c1", target_role="edit")["new_chat_id"] == "c1"


def test_update_chat_requires_field(fake):
    out = tools_orchestrator.update_chat("c1")
    assert out["ok"] is False
    assert fake["calls"] == []


def test_http_status_error(fake):
    fake["set_response"]({"detail": "boom"}, status_code=500)
    out = tools_orchestrator.health()
    assert out["ok"] is False
    assert "HTTP 500" in out["error"]


def test_unreachable(fake):
    fake["set_error"](httpx.ConnectError("no route"))
    out = tools_orchestrator.health()
    assert out["ok"] is False
    assert "unreachable" in out["error"]
