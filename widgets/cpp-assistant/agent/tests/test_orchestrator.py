import inspect

import orchestrator
from config import AgentConfig, _as_bool


def test_to_plain_text_strips_markdown_but_keeps_math():
    out = orchestrator._to_plain_text(
        "**bold** and `code`\n# Title\n- item one\n2 * 3 = 6 \u2014 ok"
    )
    assert "**" not in out
    assert "`" not in out
    assert "Title" in out
    assert "item one" in out
    assert "2 * 3 = 6" in out
    assert "\u2014" not in out


def test_as_bool_accepts_strings():
    assert _as_bool("true", False) is True
    assert _as_bool("False", True) is False
    assert _as_bool(1, False) is True


def _reset():
    orchestrator._pending.clear()
    orchestrator._latest["id"] = None


def test_stateful_approval_then_resume(monkeypatch):
    cfg = AgentConfig(require_approval=True, full_access=False,
                      browser_auto_approve=False)
    monkeypatch.setattr(orchestrator, "load_config", lambda: cfg)

    state = {"n": 0, "ran": False}

    def fake_tool(value: str = "x"):
        state["ran"] = True
        return {"ok": True, "value": value}

    monkeypatch.setitem(orchestrator.TOOLS, "fake_mutating",
                        {"fn": fake_tool, "mutating": True,
                         "params": {"value": "str"}, "desc": "fake"})

    def fake_chat(cfg_obj, messages, *a, **k):
        state["n"] += 1
        if state["n"] == 1:
            return '```json\n{"tool": "fake_mutating", "arguments": {"value": "hi"}}\n```'
        return "All done, the result is hi."

    monkeypatch.setattr(orchestrator.llm, "chat", fake_chat)
    _reset()

    events = list(orchestrator.run_stream("please run it"))
    approval = [e for e in events if e["event"] == "approval_required"]
    assert approval, events
    assert state["ran"] is False
    action_id = approval[0]["data"]["action_id"]

    resumed = list(orchestrator.resume_stream(action_id, approved=True))
    assert state["ran"] is True
    assert any(e["event"] == "tool_result" for e in resumed)
    done = [e for e in resumed if e["event"] == "done"]
    assert done and "result is hi" in done[0]["data"]["text"]


def test_in_chat_yes_approves(monkeypatch):
    cfg = AgentConfig(require_approval=True, full_access=False,
                      browser_auto_approve=False)
    monkeypatch.setattr(orchestrator, "load_config", lambda: cfg)

    state = {"n": 0, "ran": False}

    def fake_tool(value: str = "x"):
        state["ran"] = True
        return {"ok": True, "value": value}

    monkeypatch.setitem(orchestrator.TOOLS, "fake_mutating2",
                        {"fn": fake_tool, "mutating": True,
                         "params": {"value": "str"}, "desc": "fake"})

    def fake_chat(cfg_obj, messages, *a, **k):
        state["n"] += 1
        if state["n"] == 1:
            return '```json\n{"tool": "fake_mutating2", "arguments": {"value": "hi"}}\n```'
        return "Done."

    monkeypatch.setattr(orchestrator.llm, "chat", fake_chat)
    _reset()

    first = list(orchestrator.run_stream("run it"))
    assert any(e["event"] == "approval_required" for e in first)

    second = list(orchestrator.run_stream("yes"))
    assert state["ran"] is True
    assert any(e["event"] == "done" for e in second)


def test_new_wayland_and_browser_tools_registered():
    for name in ("gui_move", "gui_double_click", "gui_scroll",
                 "browser_sync_cookies", "browser_status"):
        assert name in orchestrator.TOOLS


def test_default_step_budget_is_unlimited():
    default = inspect.signature(orchestrator.run_stream).parameters["max_steps"].default
    assert default is None


def test_runs_past_sixteen_steps_when_unlimited(monkeypatch):
    cfg = AgentConfig(require_approval=False, full_access=True, max_steps=None)
    monkeypatch.setattr(orchestrator, "load_config", lambda: cfg)
    monkeypatch.setitem(orchestrator.TOOLS, "fake_read",
                        {"fn": lambda: {"ok": True}, "mutating": False,
                         "params": {}, "desc": "fake"})

    state = {"n": 0}

    def fake_chat(cfg_obj, messages, *a, **k):
        state["n"] += 1
        if state["n"] <= 20:
            return '```json\n{"tool": "fake_read", "arguments": {}}\n```'
        return "Finished after many steps."

    monkeypatch.setattr(orchestrator.llm, "chat", fake_chat)
    _reset()
    orchestrator._cancel_event.clear()

    events = list(orchestrator.run_stream("loop a lot"))
    done = [e for e in events if e["event"] == "done"]
    assert done and "Finished after many steps" in done[0]["data"]["text"]
    assert state["n"] == 21


def test_cancel_active_stops_unbounded_loop(monkeypatch):
    cfg = AgentConfig(require_approval=False, full_access=True, max_steps=None)
    monkeypatch.setattr(orchestrator, "load_config", lambda: cfg)
    monkeypatch.setitem(orchestrator.TOOLS, "fake_read",
                        {"fn": lambda: {"ok": True}, "mutating": False,
                         "params": {}, "desc": "fake"})

    def fake_chat(cfg_obj, messages, *a, **k):
        orchestrator._cancel_event.set()
        return '```json\n{"tool": "fake_read", "arguments": {}}\n```'

    monkeypatch.setattr(orchestrator.llm, "chat", fake_chat)
    _reset()
    orchestrator._cancel_event.clear()

    events = list(orchestrator.run_stream("loop forever"))
    done = [e for e in events if e["event"] == "done"]
    assert done and "Stopped at your request" in done[0]["data"]["text"]


def test_resume_preserves_unlimited_steps(monkeypatch):
    cfg = AgentConfig(require_approval=True, full_access=False,
                      browser_auto_approve=False, max_steps=None)
    monkeypatch.setattr(orchestrator, "load_config", lambda: cfg)
    monkeypatch.setitem(orchestrator.TOOLS, "fake_mutating3",
                        {"fn": lambda: {"ok": True}, "mutating": True,
                         "params": {}, "desc": "fake"})

    state = {"n": 0}

    def fake_chat(cfg_obj, messages, *a, **k):
        state["n"] += 1
        if state["n"] == 1:
            return '```json\n{"tool": "fake_mutating3", "arguments": {}}\n```'
        return "Done."

    monkeypatch.setattr(orchestrator.llm, "chat", fake_chat)
    _reset()
    orchestrator._cancel_event.clear()

    events = list(orchestrator.run_stream("run it"))
    approval = [e for e in events if e["event"] == "approval_required"]
    assert approval
    action_id = approval[0]["data"]["action_id"]
    assert orchestrator._pending[action_id]["steps_left"] is None
    list(orchestrator.resume_stream(action_id, approved=True))


def test_orchestrator_tools_hidden_and_blocked_when_disabled():
    cfg = AgentConfig(orchestrator_enabled=False)
    catalog = orchestrator._tool_catalog(cfg)
    assert "orch_create_chat" not in catalog
    blocked = orchestrator._parse_tool_call(
        '{"tool": "orch_run_chat", "arguments": {"chat_id": "x", "prompt": "y"}}', cfg)
    assert blocked is None


def test_orchestrator_tools_exposed_when_enabled():
    cfg = AgentConfig(orchestrator_enabled=True, orchestrator_auto_approve=True,
                      require_approval=True, full_access=False)
    catalog = orchestrator._tool_catalog(cfg)
    assert "orch_create_chat" in catalog
    call = orchestrator._parse_tool_call(
        '{"tool": "orch_run_chat", "arguments": {"chat_id": "x", "prompt": "y"}}', cfg)
    assert call and call[0] == "orch_run_chat"
    spec = orchestrator.TOOLS["orch_run_chat"]
    assert orchestrator._needs_approval("orch_run_chat", spec, cfg) is False
    cfg.orchestrator_auto_approve = False
    assert orchestrator._needs_approval("orch_run_chat", spec, cfg) is True


def test_step_cap_emits_visible_token_before_done(monkeypatch):
    cfg = AgentConfig(require_approval=False, full_access=True)
    monkeypatch.setattr(orchestrator, "load_config", lambda: cfg)
    monkeypatch.setitem(orchestrator.TOOLS, "fake_read",
                        {"fn": lambda: {"ok": True}, "mutating": False,
                         "params": {}, "desc": "fake"})

    def fake_chat(cfg_obj, messages, *a, **k):
        return '```json\n{"tool": "fake_read", "arguments": {}}\n```'

    monkeypatch.setattr(orchestrator.llm, "chat", fake_chat)
    _reset()

    events = list(orchestrator.run_stream("loop forever", max_steps=2))
    tokens = "".join(e["data"]["text"] for e in events if e["event"] == "token")
    done = [e for e in events if e["event"] == "done"]
    assert "maximum number of tool steps" in tokens
    assert done and "maximum number of tool steps" in done[0]["data"]["text"]


def test_browser_auto_approve_skips_prompt(monkeypatch):
    cfg = AgentConfig(require_approval=True, full_access=True,
                      browser_auto_approve=True)
    monkeypatch.setattr(orchestrator, "load_config", lambda: cfg)
    spec = {"mutating": True, "params": {}, "desc": "x", "fn": lambda: {"ok": True}}
    assert orchestrator._needs_approval("browser_open", spec, cfg) is False
    assert orchestrator._needs_approval("exec_bash", spec, cfg) is True


def test_tab_and_option_picking_tools_registered():
    for name in ("browser_list_tabs", "pick_screen_option", "pick_image_option"):
        assert name in orchestrator.TOOLS
    cfg = AgentConfig()
    prompt = orchestrator._build_system_prompt(cfg)
    assert "pick_screen_option" in prompt
    assert "never" in prompt.lower() and "higher-tier" in prompt.lower()


def test_dsml_fullwidth_and_ascii_parse():
    cfg = AgentConfig(orchestrator_enabled=False)
    text = ('<｜DSML｜function_calls>'
            '<｜DSML｜invoke name="read_file">'
            '<｜DSML｜parameter name="path" string="true">/tmp/x</｜DSML｜parameter>'
            '</｜DSML｜invoke></｜DSML｜function_calls>')
    assert orchestrator._parse_tool_call(text, cfg) == ("read_file", {"path": "/tmp/x"})
    ascii_text = text.replace("｜", "|")
    assert orchestrator._parse_tool_call(ascii_text, cfg) == ("read_file", {"path": "/tmp/x"})


def test_dsml_coerces_non_string_params(monkeypatch):
    monkeypatch.setitem(orchestrator.TOOLS, "fake_tool",
                        {"fn": lambda **k: {"ok": True}, "mutating": False,
                         "params": {}, "desc": "x"})
    text = ('<｜DSML｜function_calls><｜DSML｜invoke name="fake_tool">'
            '<｜DSML｜parameter name="n" string="false">42</｜DSML｜parameter>'
            '<｜DSML｜parameter name="flag" string="false">true</｜DSML｜parameter>'
            '<｜DSML｜parameter name="s">hi</｜DSML｜parameter>'
            '</｜DSML｜invoke></｜DSML｜function_calls>')
    call = orchestrator._parse_tool_call(text)
    assert call is not None
    name, args = call
    assert name == "fake_tool"
    assert args == {"n": 42, "flag": True, "s": "hi"}


def test_dsml_executes_instead_of_leaking(monkeypatch):
    cfg = AgentConfig(require_approval=False, full_access=True, max_steps=None)
    monkeypatch.setattr(orchestrator, "load_config", lambda: cfg)
    monkeypatch.setitem(orchestrator.TOOLS, "fake_read2",
                        {"fn": lambda: {"ok": True}, "mutating": False,
                         "params": {}, "desc": "x"})

    state = {"n": 0}

    def fake_chat(cfg_obj, messages, *a, **k):
        state["n"] += 1
        if state["n"] == 1:
            return ('<｜DSML｜function_calls><｜DSML｜invoke name="fake_read2">'
                    '</｜DSML｜invoke></｜DSML｜function_calls>')
        return "The tool ran and here is the answer."

    monkeypatch.setattr(orchestrator.llm, "chat", fake_chat)
    orchestrator._cancel_event.clear()
    sid = "dsml-run"
    orchestrator.reset_session(sid)
    events = list(orchestrator.run_stream("run it", session_id=sid))
    assert any(e["event"] == "tool_start" for e in events)
    done = [e for e in events if e["event"] == "done"]
    assert done
    assert "DSML" not in done[0]["data"]["text"]
    assert "here is the answer" in done[0]["data"]["text"]


def test_plain_text_strips_leaked_dsml():
    leaked = ('Here you go <｜DSML｜function_calls><｜DSML｜invoke name="x">'
              '<｜DSML｜parameter name="a">b</｜DSML｜parameter>'
              '</｜DSML｜invoke></｜DSML｜function_calls> done.')
    out = orchestrator._to_plain_text(leaked)
    assert "DSML" not in out
    assert "invoke" not in out
    assert "Here you go" in out and "done." in out


def test_browser_js_dom_tools_registered_and_policy():
    for name in ("browser_eval", "browser_dom", "browser_switch_tab"):
        assert name in orchestrator.TOOLS
    prompt = orchestrator._build_system_prompt(AgentConfig())
    low = prompt.lower()
    assert "browser_eval" in prompt and "browser_dom" in prompt
    assert "last resort" in low
    assert "never call them" in low
    assert "DSML" in prompt


def test_multi_turn_session_context_retained_and_reset(monkeypatch):
    cfg = AgentConfig(require_approval=False, full_access=True, max_steps=None)
    monkeypatch.setattr(orchestrator, "load_config", lambda: cfg)
    sid = "ctx-test"
    orchestrator.reset_session(sid)
    orchestrator._cancel_event.clear()

    seen = []
    replies = ["First answer about the plan.", "Second answer uses context."]

    def fake_chat(cfg_obj, messages, *a, **k):
        seen.append([m["content"] for m in messages])
        return replies[len(seen) - 1]

    monkeypatch.setattr(orchestrator.llm, "chat", fake_chat)
    list(orchestrator.run_stream("my first message", session_id=sid))
    list(orchestrator.run_stream("follow up please", session_id=sid))

    joined = "\n".join(seen[-1])
    assert "my first message" in joined
    assert "First answer about the plan." in joined

    orchestrator.reset_session(sid)
    assert orchestrator.get_history(sid) == []


def test_status_transitions_and_cancel(monkeypatch):
    cfg = AgentConfig(require_approval=False, full_access=True, max_steps=None)
    monkeypatch.setattr(orchestrator, "load_config", lambda: cfg)
    orchestrator._cancel_event.clear()

    phases = []

    def fake_chat(cfg_obj, messages, *a, **k):
        phases.append(orchestrator.get_status()["phase"])
        orchestrator._cancel_event.set()
        return "ignored"

    monkeypatch.setattr(orchestrator.llm, "chat", fake_chat)
    sid = "cancel-test"
    orchestrator.reset_session(sid)

    events = list(orchestrator.run_stream("hello", session_id=sid))
    assert any(e["event"] == "status" for e in events)
    done = [e for e in events if e["event"] == "done"]
    assert done and "Stopped" in done[0]["data"]["text"]
    assert "thinking" in phases
    status = orchestrator.get_status()
    assert status["busy"] is False
    assert status["phase"] == "idle"


def test_cancel_active_returns_rich_status(monkeypatch):
    res = orchestrator.cancel_active()
    assert res["ok"] is True
    assert res["cancelled"] is True
    assert "was_busy" in res and "run_id" in res
    orchestrator._cancel_event.clear()
