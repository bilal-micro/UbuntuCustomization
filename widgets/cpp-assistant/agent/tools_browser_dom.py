"""JS/DOM browser inspection tools (eval, DOM snapshot, tab switching).

These let the agent drive dynamic single-page apps (WhatsApp Web, Gemini, etc.)
by running JavaScript and reading interactive elements directly, instead of
falling back to screenshots + vision. All Playwright calls are dispatched onto
the shared browser worker thread in :mod:`tools_browser`.
"""
from __future__ import annotations

import json

import tools_browser

_MAX_RESULT = 8000

_DOM_JS = r"""
(function(rootSelector, maxElements){
  var root = document;
  try { if (rootSelector && rootSelector !== 'body') {
    root = document.querySelector(rootSelector) || document;
  } } catch (e) { root = document; }
  var sel = 'a,button,input,textarea,select,[role="button"],[role="textbox"],'
          + '[role="link"],[role="menuitem"],[role="tab"],[contenteditable="true"],'
          + '[contenteditable=""],[contenteditable]';
  var nodes = [];
  try { nodes = Array.from(root.querySelectorAll(sel)); } catch (e) { nodes = []; }
  function css(el){
    if (el.id) { try { return '#' + CSS.escape(el.id); } catch (e) {} }
    var nm = el.getAttribute && el.getAttribute('name');
    if (nm) { return el.tagName.toLowerCase() + '[name="' + nm + '"]'; }
    var path = [];
    while (el && el.nodeType === 1 && path.length < 6) {
      var part = el.tagName.toLowerCase();
      if (el.className && typeof el.className === 'string') {
        var c = el.className.trim().split(/\s+/)[0];
        if (c) { try { part += '.' + CSS.escape(c); } catch (e) {} }
      }
      var parent = el.parentElement;
      if (parent) {
        var sibs = Array.prototype.filter.call(parent.children,
          function(x){ return x.tagName === el.tagName; });
        if (sibs.length > 1) { part += ':nth-of-type(' + (sibs.indexOf(el) + 1) + ')'; }
      }
      path.unshift(part);
      el = parent;
    }
    return path.join(' > ');
  }
  var out = [];
  for (var i = 0; i < nodes.length && out.length < maxElements; i++) {
    var el = nodes[i];
    var text = '';
    try { text = (el.innerText || el.value || '').trim().slice(0, 120); } catch (e) {}
    out.push({
      tag: el.tagName.toLowerCase(),
      role: (el.getAttribute && el.getAttribute('role')) || '',
      ariaLabel: (el.getAttribute && el.getAttribute('aria-label')) || '',
      placeholder: (el.getAttribute && el.getAttribute('placeholder')) || '',
      title: (el.getAttribute && el.getAttribute('title')) || '',
      name: (el.getAttribute && el.getAttribute('name')) || '',
      type: (el.getAttribute && el.getAttribute('type')) || '',
      contenteditable: !!el.isContentEditable,
      text: text,
      selector: css(el)
    });
  }
  return out;
})(ROOT_SELECTOR, MAX_ELEMENTS);
"""


def _bounded(value) -> str:
    try:
        text = json.dumps(value, ensure_ascii=False, default=str)
    except (TypeError, ValueError):
        text = str(value)
    if len(text) > _MAX_RESULT:
        text = text[:_MAX_RESULT] + "...[truncated]"
    return text


def _op_eval(script: str) -> dict:
    page = tools_browser._ensure_page()
    result = page.evaluate(script)
    return {"ok": True, "url": page.url, "result": _bounded(result)}


def _op_dom(selector: str, max_elements: int) -> dict:
    page = tools_browser._ensure_page()
    script = (_DOM_JS
              .replace("ROOT_SELECTOR", json.dumps(selector or "body"))
              .replace("MAX_ELEMENTS", str(max(1, min(int(max_elements), 300)))))
    elements = page.evaluate(script)
    return {"ok": True, "url": page.url, "count": len(elements or []),
            "elements": _bounded(elements)}


def _op_switch_tab(index, url_contains: str) -> dict:
    pages = tools_browser._all_pages()
    if not pages:
        page = tools_browser._ensure_page()
        return {"ok": True, "index": 0, "url": page.url, "count": 1,
                "via": tools_browser._state.get("mode")}
    target = None
    target_index = 0
    if isinstance(index, int) and 0 <= index < len(pages):
        target = pages[index]
        target_index = index
    if target is None and url_contains:
        for i, page in enumerate(pages):
            try:
                if url_contains.lower() in (page.url or "").lower():
                    target = page
                    target_index = i
                    break
            except Exception:
                continue
    if target is None:
        target = pages[0]
        target_index = 0
    try:
        target.bring_to_front()
    except Exception:
        pass
    tools_browser._state["page"] = target
    try:
        title = target.title()
    except Exception:
        title = ""
    return {"ok": True, "index": target_index, "url": target.url,
            "title": title, "count": len(pages),
            "via": tools_browser._state.get("mode")}


def eval_js(script: str) -> dict:
    return tools_browser._run(_op_eval, script, timeout=40)


def dom_snapshot(selector: str = "body", max_elements: int = 80) -> dict:
    return tools_browser._run(_op_dom, selector, max_elements, timeout=40)


def switch_tab(index: int | None = None, url_contains: str = "") -> dict:
    return tools_browser._run(_op_switch_tab, index, url_contains, timeout=20)
