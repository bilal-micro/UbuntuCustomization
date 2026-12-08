"""ReAct-style tool-calling orchestrator with human approval for mutating tools."""
from __future__ import annotations

import json
import threading
import uuid

import llm
import screen
import session_store
import tool_parsing
import tools_browser
import tools_browser_dom
import tools_exec
import tools_fs
import tools_gui
import tools_orchestrator
import vision
from config import load_config

_pending: dict[str, dict] = {}
_latest: dict[str, str | None] = {"id": None}
_lock = threading.Lock()
_cancel_event = threading.Event()
_store = session_store.SessionStore()


def _chunks(text: str, size: int = 48):
    for i in range(0, len(text), size):
        yield text[i:i + size]


# ---- Tool implementations -------------------------------------------------

def _t_capture_screen(mode: str = "full") -> dict:
    res = screen.capture(mode)
    res.pop("image_b64", None)
    res.pop("thumb_b64", None)
    return res


def _t_ocr_screen(mode: str = "full") -> dict:
    cap = screen.capture(mode)
    out = vision.extract_text(cap["path"])
    out["capture"] = {"width": cap["width"], "height": cap["height"], "path": cap["path"]}
    return out


def _t_solve_screen(mode: str = "full") -> dict:
    cap = screen.capture(mode)
    return vision.solve_from_image(cap["path"])


def _t_explain_screen(question: str, mode: str = "full") -> dict:
    cap = screen.capture(mode)
    return vision.explain_bytes(cap["image_b64"], question)


def _t_pick_screen(prompt: str = "", prefer: str = "lowest", mode: str = "full") -> dict:
    cap = screen.capture(mode)
    return vision.pick_option_from_bytes(cap["image_b64"], prompt, prefer=prefer)


def _t_pick_image(image_path: str, prompt: str = "", prefer: str = "lowest") -> dict:
    return vision.pick_option_from_image(image_path, prompt, prefer=prefer)


TOOLS: dict[str, dict] = {
    "read_file": {"fn": tools_fs.read_file, "mutating": False,
                  "params": {"path": "str"}, "desc": "Read a text file from the home directory."},
    "list_dir": {"fn": tools_fs.list_dir, "mutating": False,
                 "params": {"path": "str"}, "desc": "List directory entries."},
    "write_file": {"fn": tools_fs.write_file, "mutating": True,
                   "params": {"path": "str", "content": "str"}, "desc": "Write/create a text file."},
    "exec_bash": {"fn": tools_exec.exec_bash, "mutating": True,
                  "params": {"command": "str", "cwd": "str?", "timeout": "int?"},
                  "desc": "Run a bash command and return stdout/stderr."},
    "exec_python": {"fn": tools_exec.exec_python, "mutating": True,
                    "params": {"code": "str", "timeout": "int?"},
                    "desc": "Run a Python snippet and return stdout/stderr."},
    "capture_screen": {"fn": _t_capture_screen, "mutating": False,
                       "params": {"mode": "full|region|window"},
                       "desc": "Capture the screen; returns dimensions and saved paths."},
    "ocr_screen": {"fn": _t_ocr_screen, "mutating": False,
                   "params": {"mode": "full|region|window"},
                   "desc": "Capture the screen and extract text with OCR."},
    "solve_screen": {"fn": _t_solve_screen, "mutating": False,
                     "params": {"mode": "full|region|window"},
                     "desc": "Capture the screen, OCR it, and solve the equation."},
    "solve_equation": {"fn": vision.solve_equation, "mutating": False,
                       "params": {"expression": "str"},
                       "desc": "Solve/simplify a math expression or equation with SymPy."},
    "explain_screen": {"fn": _t_explain_screen, "mutating": False,
                       "params": {"question": "str", "mode": "full|region|window"},
                       "desc": "Ask the vision model a question about the current screen. "
                               "LAST RESORT ONLY when JS/DOM/text tools cannot help."},
    "explain_image": {"fn": lambda image_path, question: vision.analyze_image(image_path, question),
                      "mutating": False, "params": {"image_path": "str", "question": "str"},
                      "desc": "Ask the vision model a question about an image file. "
                              "LAST RESORT ONLY for opaque images or native GUI visuals."},
    "gui_click": {"fn": tools_gui.click, "mutating": True,
                  "params": {"x": "int", "y": "int", "button": "left|right|middle"},
                  "desc": "Click at screen coordinates."},
    "gui_type": {"fn": tools_gui.type_text, "mutating": True,
                 "params": {"text": "str"}, "desc": "Type text into the focused window."},
    "gui_hotkey": {"fn": tools_gui.hotkey, "mutating": True,
                   "params": {"keys": "list[str]"}, "desc": "Press a keyboard hotkey combo."},
    "gui_move": {"fn": tools_gui.move, "mutating": True,
                 "params": {"x": "int", "y": "int"}, "desc": "Move the pointer to screen coordinates."},
    "gui_double_click": {"fn": tools_gui.double_click, "mutating": True,
                         "params": {"x": "int?", "y": "int?"},
                         "desc": "Double-click at coordinates or the current pointer."},
    "gui_scroll": {"fn": tools_gui.scroll, "mutating": True,
                   "params": {"amount": "int"},
                   "desc": "Scroll the focused view (positive up, negative down)."},
    "browser_open": {"fn": tools_browser.open_url, "mutating": True,
                     "params": {"url": "str"}, "desc": "Open a URL in the user's default browser."},
    "browser_click": {"fn": tools_browser.click, "mutating": True,
                      "params": {"selector": "str"}, "desc": "Click a page element by CSS selector."},
    "browser_click_text": {"fn": tools_browser.click_text, "mutating": True,
                           "params": {"text": "str"}, "desc": "Click the first element with this visible text."},
    "browser_fill": {"fn": tools_browser.fill, "mutating": True,
                     "params": {"selector": "str", "text": "str"},
                     "desc": "Fill a form field or contenteditable box (e.g. Gemini prompt)."},
    "browser_press": {"fn": tools_browser.press_key, "mutating": True,
                      "params": {"key": "str"}, "desc": "Press a key such as Enter or Escape."},
    "browser_wait": {"fn": tools_browser.wait, "mutating": False,
                     "params": {"seconds": "float"}, "desc": "Wait for the page to load."},
    "browser_wait_text": {"fn": tools_browser.wait_for_text, "mutating": False,
                          "params": {"text": "str", "timeout": "float?"},
                          "desc": "Wait until some text appears on the page."},
    "browser_text": {"fn": tools_browser.get_page_text, "mutating": False,
                     "params": {}, "desc": "Read the current browser page text."},
    "browser_screenshot": {"fn": tools_browser.screenshot_page, "mutating": False,
                           "params": {"path": "str?"}, "desc": "Screenshot the browser page. "
                                   "LAST RESORT ONLY when JS/DOM/text tools cannot help."},
    "browser_sync_cookies": {"fn": tools_browser.sync_cookies, "mutating": False,
                             "params": {},
                             "desc": "Re-sync the main browser's cookies and sessions."},
    "browser_status": {"fn": tools_browser.status, "mutating": False,
                       "params": {},
                       "desc": "Report the browser connection mode and cookie sync state."},
    "browser_list_tabs": {"fn": tools_browser.list_tabs, "mutating": False,
                          "params": {},
                          "desc": "List open browser tabs (url, title, active index)."},
    "browser_switch_tab": {"fn": tools_browser_dom.switch_tab, "mutating": True,
                           "params": {"index": "int?", "url_contains": "str?"},
                           "desc": "Switch to and focus an open tab by index or URL substring."},
    "browser_eval": {"fn": tools_browser_dom.eval_js, "mutating": True,
                     "params": {"script": "str"},
                     "desc": "Run JavaScript in the current page and return its result "
                             "(use to read state or trigger actions in SPAs)."},
    "browser_dom": {"fn": tools_browser_dom.dom_snapshot, "mutating": False,
                    "params": {"selector": "str?", "max_elements": "int?"},
                    "desc": "Return a snapshot of interactive DOM elements (tag, role, "
                            "labels, text, usable CSS selector). Use this to drive pages."},
    "pick_screen_option": {"fn": _t_pick_screen, "mutating": False,
                           "params": {"prompt": "str?", "prefer": "lowest|hard",
                                      "mode": "full|region|window"},
                           "desc": "Pick the lowest-priority or hard option from the "
                                   "current screen; never a higher-tier option."},
    "pick_image_option": {"fn": _t_pick_image, "mutating": False,
                          "params": {"image_path": "str", "prompt": "str?",
                                     "prefer": "lowest|hard"},
                          "desc": "Pick the lowest-priority or hard option from an "
                                  "image; never a higher-tier option."},
    # ---- Orchestrator control skill (orch_*) ----
    "orch_health": {"fn": tools_orchestrator.health, "mutating": False,
                    "params": {}, "desc": "Check the local Orchestrator service health."},
    "orch_list_repos": {"fn": tools_orchestrator.list_repos, "mutating": False,
                        "params": {},
                        "desc": "List repositories managed by the Orchestrator."},
    "orch_list_chats": {"fn": tools_orchestrator.list_chats, "mutating": False,
                        "params": {"repo_name": "str"},
                        "desc": "List chats for a repository in the Orchestrator."},
    "orch_get_messages": {"fn": tools_orchestrator.get_messages, "mutating": False,
                          "params": {"chat_id": "str", "limit": "int?"},
                          "desc": "Read recent messages and run status for an Orchestrator chat."},
    "orch_wait_chat": {"fn": tools_orchestrator.wait_chat, "mutating": False,
                       "params": {"chat_id": "str", "timeout": "float?"},
                       "desc": "Wait until an Orchestrator chat finishes running."},
    "orch_create_chat": {"fn": tools_orchestrator.create_chat, "mutating": True,
                         "params": {"repo_name": "str", "title": "str?",
                                    "chat_type": "str?", "active_role": "str?",
                                    "provider": "str?", "model": "str?",
                                    "level": "str?", "active_skills": "list[str]?"},
                         "desc": "Create a new chat in an Orchestrator repository."},
    "orch_run_chat": {"fn": tools_orchestrator.run_chat, "mutating": True,
                      "params": {"chat_id": "str", "prompt": "str", "role": "str?",
                                 "mode": "str?", "provider": "str?", "model": "str?",
                                 "level": "str?", "selected_skills": "list[str]?"},
                      "desc": "Send a prompt to an Orchestrator chat and start its run."},
    "orch_stop_chat": {"fn": tools_orchestrator.stop_chat, "mutating": True,
                       "params": {"chat_id": "str"},
                       "desc": "Stop an active run in an Orchestrator chat."},
    "orch_update_chat": {"fn": tools_orchestrator.update_chat, "mutating": True,
                         "params": {"chat_id": "str", "title": "str?",
                                    "chat_type": "str?", "active_role": "str?",
                                    "provider": "str?", "model": "str?",
                                    "level": "str?"},
                         "desc": "Update an Orchestrator chat's title, role, or model."},
    "orch_handoff_chat": {"fn": tools_orchestrator.handoff_chat, "mutating": True,
                          "params": {"chat_id": "str", "target_role": "str?",
                                     "title": "str?", "use_llm": "bool?"},
                          "desc": "Hand off an Orchestrator chat to another role."},
}


def _tool_catalog(cfg) -> str:
    lines = []
    for name, spec in TOOLS.items():
        if name.startswith("orch_") and not cfg.orchestrator_enabled:
            continue
        params = ", ".join(f"{k}:{v}" for k, v in spec["params"].items()) or "none"
        tag = " [needs approval]" if spec["mutating"] else ""
        lines.append(f"- {name}({params}): {spec['desc']}{tag}")
    return "\n".join(lines)


_ORCH_SKILL = (
    "\n\nOrchestrator Control Skill: You can drive the local Orchestrator "
    "directly with the orch_ tools instead of clicking its UI. A typical run is: "
    "orch_list_repos() to find the repo, "
    "orch_create_chat(repo_name, chat_type='logic_planner', active_role='plan') to "
    "start a chat, orch_run_chat(chat_id, prompt, role='plan') to send the request, "
    "orch_wait_chat(chat_id) to wait for it to finish, and "
    "orch_get_messages(chat_id) to read the reply. Use orch_handoff_chat to move a "
    "plan chat into edit mode, orch_update_chat to rename or switch roles, and "
    "orch_stop_chat to cancel a run. Prefer the orch_ tools over gui_ clicks for the "
    "Orchestrator app."
)


def _build_system_prompt(cfg) -> str:
    prompt = (
        "You are Verity, a local device assistant that can see the screen and act on the computer.\n"
        "You can extract text, solve math, read/write files, run bash or python, control the GUI, "
        "drive the user's default web browser, and control the local Orchestrator.\n"
        "Use a tool whenever it helps.\n"
        "TOOL PRIORITY (strict):\n"
        "  1. For any web page or browser task you MUST use the browser_ tools FIRST: "
        "browser_list_tabs, browser_switch_tab, browser_open, browser_dom, browser_eval, "
        "browser_text, browser_click_text, browser_fill, browser_press. Use browser_dom to "
        "inspect the page's interactive elements (it returns usable CSS selectors) and "
        "browser_eval to run JavaScript for dynamic single-page apps like WhatsApp Web or "
        "Gemini. Never guess what a page looks like when you can read its DOM or text.\n"
        "  2. For CLI, file, and Orchestrator tasks use exec_bash, exec_python, read_file, "
        "write_file, and the orch_ tools.\n"
        "  3. Screen and image tools (capture_screen, ocr_screen, explain_screen, "
        "explain_image, solve_screen, browser_screenshot) are an ABSOLUTE LAST RESORT. "
        "Never call them when a browser tab is open and the JS/DOM/text tools can inspect or "
        "act on the page. Only use them if DOM/JS fails, or for an opaque native GUI visual "
        "or a standalone image file.\n"
        "Browser workflow: browser_open(url) to navigate, browser_dom() to see the controls, "
        "browser_fill(selector,text) to type, browser_press('Enter') to submit, "
        "browser_wait(seconds) or browser_wait_text(text) to let the page load, then "
        "browser_text() to read the result. browser_click_text(text) clicks by visible label. "
        "Gemini's and WhatsApp's prompt boxes are contenteditable; browser_fill handles that. "
        "The browser starts from the user's main default browser profile, so their cookies and "
        "logins are already available; call browser_status to check, browser_sync_cookies to resync.\n"
        "Tabs: browser_open(url) reuses and focuses an existing tab for the same site; call "
        "browser_list_tabs() to inspect tabs and browser_switch_tab() to focus one.\n"
        "Option picking: whenever you must choose an option shown in a screenshot or image, you "
        "MUST call pick_screen_option or pick_image_option and use its result. Never choose a "
        "higher-tier, recommended, or default option: only the lowest-priority/least-important "
        "option or the hard option is allowed.\n"
        "Environment note: this is a Wayland desktop. exec_python with pyautogui or xdotool has "
        "NO effect on native windows, so use gui_click, gui_move, gui_double_click, gui_type, "
        "gui_hotkey, and gui_scroll for desktop UI, and the browser_ tools for web pages. "
        "Do not chain redundant capture_screen, ocr_screen, and explain_screen calls when one suffices.\n"
        "To call a tool, reply ONLY with a fenced JSON block, e.g.\n"
        "```json\n{\"tool\": \"read_file\", \"arguments\": {\"path\": \"~/notes.txt\"}}\n```\n"
        "NEVER emit raw DSML or XML tool tags such as <｜DSML｜...> or <tool_call>: use the "
        "fenced JSON block above. After you receive a tool result, decide whether you need "
        "another tool or can answer. There is no fixed step limit: keep calling tools until the "
        "task is done, then answer.\n"
        "When you have the final answer, reply in natural, plain spoken prose with NO Markdown: "
        "do not use *, **, backticks, #, underscores, bullet dashes, tables, or special typographic "
        "dashes. Use short sentences and normal punctuation only."
    )
    if cfg.orchestrator_enabled:
        prompt += _ORCH_SKILL
    return prompt + "\n\nAvailable tools:\n" + _tool_catalog(cfg)


# ---- Parsing / sanitisation (delegated to tool_parsing) --------------------

def _parse_tool_call(text: str, cfg=None):
    return tool_parsing.parse_tool_call(text, TOOLS, cfg)


def _strip_json(text: str) -> str:
    return tool_parsing.strip_json(text)


def _to_plain_text(text: str) -> str:
    return tool_parsing.to_plain_text(text)


_APPROVE_WORDS = {"yes", "y", "yeah", "yep", "ok", "okay", "approve", "approved",
                  "allow", "go", "go ahead", "proceed", "do it", "sure", "confirm"}
_DENY_WORDS = {"no", "n", "nope", "deny", "denied", "cancel", "stop", "abort",
               "don't", "dont", "reject"}


def _needs_approval(name: str, spec: dict, cfg) -> bool:
    if not spec.get("mutating"):
        return False
    if name.startswith("browser_") and (cfg.browser_auto_approve or cfg.full_access):
        return False
    if name.startswith("orch_") and (cfg.orchestrator_auto_approve or cfg.full_access):
        return False
    return cfg.require_approval


def _run_tool(name: str, args: dict) -> dict:
    spec = TOOLS[name]
    if name.startswith("orch_") and not load_config().orchestrator_enabled:
        return {"ok": False, "error": "Orchestrator skill is disabled in settings."}
    try:
        return spec["fn"](**args)
    except Exception as exc:  # noqa: BLE001
        return {"ok": False, "error": str(exc)}


def _cancel_events():
    notice = "Stopped at your request."
    events = [{"event": "token", "data": {"text": piece}} for piece in _chunks(notice)]
    events.append({"event": "done", "data": {"text": notice}})
    return events


def _summarize(name: str, args: dict, result: dict) -> str:
    try:
        args_txt = json.dumps(args, ensure_ascii=False)[:200]
        res_txt = json.dumps(result, ensure_ascii=False)[:600]
    except (TypeError, ValueError):
        args_txt, res_txt = str(args)[:200], str(result)[:600]
    return f"[tool {name}] args={args_txt} result={res_txt}"


def _react(messages: list[dict], cfg, steps_left: int | None = None,
           session_id: str = "default"):
    """Shared ReAct loop. Pauses on approval by persisting full continuation state.

    ``steps_left`` is ``None`` for an unlimited loop (the default) or a positive
    integer to cap the number of tool steps in this turn.
    """
    if steps_left is not None and steps_left <= 0:
        steps_left = None
    step = 0
    while steps_left is None or step < steps_left:
        if _cancel_event.is_set():
            _cancel_event.clear()
            yield from _cancel_events()
            return

        _store.update_status(busy=True, phase="thinking", step=step, current_tool=None)
        yield {"event": "status",
               "data": {"busy": True, "phase": "thinking", "step": step,
                        "session_id": session_id}}
        try:
            reply = llm.chat(cfg, messages, cancel_event=_cancel_event)
        except llm.CancelledError:
            _cancel_event.clear()
            yield from _cancel_events()
            return
        except Exception as exc:
            yield {"event": "error", "data": {"error": str(exc)}}
            return

        if _cancel_event.is_set():
            _cancel_event.clear()
            yield from _cancel_events()
            return

        call = _parse_tool_call(reply, cfg)
        if not call:
            plain = _to_plain_text(reply) or "(no response)"
            for piece in _chunks(plain):
                yield {"event": "token", "data": {"text": piece}}
            _store.append_turn(session_id, "assistant", plain)
            yield {"event": "done", "data": {"text": plain}}
            return

        name, args = call
        thought = _to_plain_text(_strip_json(reply))
        if thought:
            yield {"event": "thought", "data": {"text": thought}}
        yield {"event": "tool_start", "data": {"tool": name, "args": args}}

        if _needs_approval(name, TOOLS[name], cfg):
            action_id = uuid.uuid4().hex[:12]
            remaining = None if steps_left is None else (steps_left - step - 1)
            with _lock:
                _pending[action_id] = {
                    "tool": name, "args": args, "messages": messages,
                    "reply": reply, "steps_left": remaining, "cfg": cfg,
                    "session_id": session_id,
                }
                _latest["id"] = action_id
            _store.update_status(phase="waiting_approval", current_tool=name)
            yield {"event": "approval_required",
                   "data": {"action_id": action_id, "tool": name, "args": args,
                            "text": f"Verity wants to run {name}. "
                                    f"Reply 'yes' to allow it or 'no' to cancel."}}
            return

        _store.update_status(phase="tool", current_tool=name, step=step)
        yield {"event": "status",
               "data": {"busy": True, "phase": "tool", "tool": name, "step": step,
                        "session_id": session_id}}
        if _cancel_event.is_set():
            _cancel_event.clear()
            yield from _cancel_events()
            return

        result = _run_tool(name, args)
        yield {"event": "tool_result", "data": {"tool": name, "result": result}}
        _store.append_turn(session_id, "user", _summarize(name, args, result))

        if _cancel_event.is_set():
            _cancel_event.clear()
            yield from _cancel_events()
            return

        messages.append({"role": "assistant", "content": reply})
        messages.append({"role": "user", "content":
                         f"Tool '{name}' returned: {json.dumps(result)[:4000]}\n"
                         "Continue with another tool if needed, otherwise give the final answer."})
        step += 1

    notice = ("I reached the maximum number of tool steps for this request. "
              "This is what I have so far, but the task may be incomplete.")
    for piece in _chunks(notice):
        yield {"event": "token", "data": {"text": piece}}
    yield {"event": "done", "data": {"text": notice}}


def run_stream(prompt: str, image_path: str | None = None,
               history: list[dict] | None = None, max_steps: int | None = None,
               session_id: str = "default"):
    cfg = load_config()
    sid = session_id or "default"
    limit = max_steps if max_steps is not None else cfg.max_steps
    if limit is not None and limit <= 0:
        limit = None
    _cancel_event.clear()
    norm = (prompt or "").strip().lower().rstrip("!.")

    # In-chat approval: reuse the pending continuation instead of starting a new turn.
    with _lock:
        latest = _latest.get("id")
        pending = latest in _pending if latest else False
    if pending:
        if norm in _APPROVE_WORDS:
            yield from resume_stream(latest, approved=True, session_id=sid)
            return
        if norm in _DENY_WORDS:
            yield from resume_stream(latest, approved=False, session_id=sid)
            return

    if _store.is_busy():
        msg = ("Verity is currently busy with another request. "
               "Wait for it to finish or press Stop first.")
        yield {"event": "status", "data": _store.get_status()}
        yield {"event": "error", "data": {"error": msg}}
        return

    messages = [{"role": "system", "content": _build_system_prompt(cfg)}]
    if history is not None:
        messages.extend(history)
    else:
        messages.extend(_store.get_history(sid))
    user_text = prompt
    if image_path:
        user_text += (f"\n\n[A screenshot is saved at {image_path}; "
                      "use explain_image if you need to look at it.]")
    messages.append({"role": "user", "content": user_text})
    _store.append_turn(sid, "user", user_text)
    _store.start_run(sid, prompt)

    yield {"event": "status",
           "data": {"busy": True, "phase": "thinking", "session_id": sid}}
    try:
        yield from _react(messages, cfg, limit, session_id=sid)
    except GeneratorExit:
        raise
    except Exception as exc:  # noqa: BLE001
        yield {"event": "error", "data": {"error": str(exc)}}
    finally:
        _store.finish_run()
    yield {"event": "status",
           "data": {"busy": False, "phase": "idle", "session_id": sid}}


def cancel_active(session_id: str | None = None) -> dict:
    """Cancel the active ReAct run: stop the loop and abort in-flight LLM calls."""
    _cancel_event.set()
    aborted = 0
    try:
        aborted = llm.abort_active_requests()
    except Exception:  # noqa: BLE001
        aborted = 0
    cleared = 0
    with _lock:
        for aid in list(_pending.keys()):
            entry = _pending[aid]
            if session_id is None or entry.get("session_id") == session_id:
                _pending.pop(aid, None)
                cleared += 1
        latest = _latest.get("id")
        if latest is not None and latest not in _pending:
            _latest["id"] = None
    status = _store.get_status()
    was_busy = bool(status.get("busy"))
    run_id = status.get("run_id")
    _store.update_status(phase="cancelling")
    return {"ok": True, "cancelled": True, "was_busy": was_busy,
            "run_id": run_id, "aborted_requests": aborted,
            "cleared_approvals": cleared}


def get_status() -> dict:
    return _store.get_status()


def get_history(session_id: str = "default") -> list[dict]:
    return _store.get_history(session_id)


def reset_session(session_id: str = "default") -> dict:
    return _store.reset_session(session_id)


def resume_stream(action_id: str, approved: bool, session_id: str | None = None):
    """Continue a paused ReAct loop after the user approves or denies a tool."""
    _cancel_event.clear()
    with _lock:
        entry = _pending.pop(action_id, None)
        if _latest.get("id") == action_id:
            _latest["id"] = None
    if not entry:
        yield {"event": "error", "data": {"error": "unknown or expired action id"}}
        return

    cfg = entry["cfg"]
    messages = entry["messages"]
    name = entry["tool"]
    sid = session_id or entry.get("session_id", "default")
    _store.start_run(sid, f"{'approve' if approved else 'deny'} {name}")
    try:
        yield {"event": "status",
               "data": {"busy": True, "phase": "tool", "tool": name,
                        "session_id": sid}}
        messages.append({"role": "assistant", "content": entry["reply"]})

        if approved:
            result = _run_tool(name, entry["args"])
            yield {"event": "tool_result", "data": {"tool": name, "result": result}}
            _store.append_turn(sid, "user", _summarize(name, entry["args"], result))
            messages.append({"role": "user", "content":
                             f"Tool '{name}' returned: {json.dumps(result)[:4000]}\n"
                             "Continue with another tool if needed, otherwise give the final answer."})
        else:
            yield {"event": "tool_result",
                   "data": {"tool": name, "result": {"ok": False, "denied": True}}}
            messages.append({"role": "user", "content":
                             f"The user denied tool '{name}'. Do not run it. "
                             "Answer without it or propose an alternative."})

        yield from _react(messages, cfg, entry.get("steps_left", None), session_id=sid)
    finally:
        _store.finish_run()
    yield {"event": "status",
           "data": {"busy": False, "phase": "idle", "session_id": sid}}


def approve(action_id: str) -> dict:
    with _lock:
        entry = _pending.pop(action_id, None)
        if _latest.get("id") == action_id:
            _latest["id"] = None
    if not entry:
        return {"ok": False, "error": "unknown or expired action id"}
    result = _run_tool(entry["tool"], entry["args"])
    return {"ok": True, "tool": entry["tool"], "result": result}


def deny(action_id: str) -> dict:
    with _lock:
        entry = _pending.pop(action_id, None)
        if _latest.get("id") == action_id:
            _latest["id"] = None
    if not entry:
        return {"ok": False, "error": "unknown or expired action id"}
    return {"ok": True, "denied": True, "tool": entry["tool"]}
