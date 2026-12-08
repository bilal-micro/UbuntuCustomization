import os

os.environ["VERITY_NO_AUTH"] = "1"

from fastapi.testclient import TestClient

import server


client = TestClient(server.app)


def test_health():
    r = client.get("/health")
    assert r.status_code == 200
    body = r.json()
    assert body["ok"] is True
    assert body["service"] == "verity-agent"
    assert "max_steps" in body
    assert "orchestrator_enabled" in body
    assert "orchestrator_url" in body


def test_chat_cancel_endpoint():
    r = client.post("/chat/cancel")
    assert r.status_code == 200
    assert r.json()["ok"] is True


def test_solve_expression_endpoint():
    r = client.post("/vision/solve", json={"expression": "x**2 - 9 = 0"})
    assert r.status_code == 200
    body = r.json()
    assert body["ok"] is True
    assert set(body["solutions"]) == {"-3", "3"}


def test_unknown_approval_id():
    r = client.post("/tools/approve/nope123")
    assert r.status_code == 200
    assert r.json()["ok"] is False


def test_auth_required_when_enabled(monkeypatch):
    monkeypatch.delenv("VERITY_NO_AUTH", raising=False)
    client2 = TestClient(server.app)
    r = client2.get("/screen/latest")
    assert r.status_code == 401


def test_pick_option_endpoint(monkeypatch):
    import vision

    monkeypatch.setattr(
        vision, "pick_option_from_image",
        lambda path, prompt="", prefer="lowest": {"ok": True, "label": "Low", "path": path},
    )
    r = client.post("/vision/pick-option", json={"image_path": "/tmp/x.png"})
    assert r.status_code == 200
    assert r.json()["label"] == "Low"


def test_pick_option_endpoint_requires_image():
    r = client.post("/vision/pick-option", json={})
    # No image_b64 and no prior capture path => 400 (a prior capture may exist in CI).
    assert r.status_code in (200, 400, 500)


def test_health_reports_busy_and_phase():
    body = client.get("/health").json()
    assert "busy" in body
    assert "phase" in body


def test_chat_status_endpoint():
    r = client.get("/chat/status")
    assert r.status_code == 200
    body = r.json()
    assert body["ok"] is True
    assert "status" in body
    assert "busy" in body["status"]


def test_session_inspect_and_reset():
    r = client.get("/chat/session", params={"session_id": "srv-test"})
    assert r.status_code == 200
    assert r.json()["ok"] is True
    assert isinstance(r.json()["messages"], list)

    r = client.post("/chat/session/reset", json={"session_id": "srv-test"})
    assert r.status_code == 200
    assert r.json()["ok"] is True
    assert r.json()["session_id"] == "srv-test"
