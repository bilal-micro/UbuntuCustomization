import tools_fs
from config import AgentConfig


def _allow_all(monkeypatch):
    monkeypatch.setattr(tools_fs, "load_config", lambda: AgentConfig(allow_outside_home=True))


def test_write_then_read_roundtrip(tmp_path, monkeypatch):
    _allow_all(monkeypatch)
    target = tmp_path / "note.txt"
    w = tools_fs.write_file(str(target), "hello verity")
    assert w["ok"] is True
    r = tools_fs.read_file(str(target))
    assert r["ok"] is True
    assert r["content"] == "hello verity"


def test_list_dir(tmp_path, monkeypatch):
    _allow_all(monkeypatch)
    (tmp_path / "a.txt").write_text("a")
    (tmp_path / "sub").mkdir()
    res = tools_fs.list_dir(str(tmp_path))
    assert res["ok"] is True
    names = {e["name"] for e in res["entries"]}
    assert {"a.txt", "sub"} <= names


def test_outside_home_blocked(monkeypatch):
    monkeypatch.setattr(tools_fs, "load_config", lambda: AgentConfig(allow_outside_home=False))
    res = tools_fs.read_file("/etc/hostname")
    assert res["ok"] is False
    assert "outside" in res["error"].lower()
