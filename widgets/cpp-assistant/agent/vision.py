"""OCR, verified equation solving (SymPy), and multimodal image analysis."""
from __future__ import annotations

import base64
import json
import re
from pathlib import Path

import sympy as sp
from PIL import Image

import llm
from config import load_config

_LATEX_MAP = [
    (r"\\left|\\right", ""),
    (r"\\times|\\cdot", "*"),
    (r"\\div", "/"),
    (r"\\pi", "pi"),
    (r"\\sqrt\{([^{}]+)\}", r"sqrt(\1)"),
    (r"\\frac\{([^{}]+)\}\{([^{}]+)\}", r"((\1)/(\2))"),
    (r"\^", "**"),
    (r"[${}]", ""),
]


def image_b64(path: str | Path) -> str:
    return base64.b64encode(Path(path).read_bytes()).decode("ascii")


def extract_text(image_path: str | Path) -> dict:
    """Run local tesseract OCR over an image file."""
    try:
        import pytesseract
    except ImportError as exc:  # pragma: no cover
        raise RuntimeError("pytesseract is not installed") from exc

    try:
        with Image.open(image_path) as img:
            text = pytesseract.image_to_string(img)
    except Exception as exc:  # tesseract binary missing / bad image
        raise RuntimeError(f"OCR failed: {exc}") from exc

    return {"ok": True, "text": text.strip()}


def _clean_expression(raw: str) -> str:
    s = raw.strip()
    for pattern, repl in _LATEX_MAP:
        s = re.sub(pattern, repl, s)
    s = s.replace("×", "*").replace("÷", "/").replace("−", "-")
    return s.strip()


def solve_equation(expression: str) -> dict:
    """Solve/simplify a math expression or equation string with SymPy."""
    original = expression
    expr = _clean_expression(expression)
    if not expr:
        return {"ok": False, "error": "empty expression", "input": original}

    try:
        if "=" in expr:
            lhs_s, rhs_s = expr.split("=", 1)
            lhs = sp.sympify(lhs_s, evaluate=True)
            rhs = sp.sympify(rhs_s, evaluate=True)
            equation = sp.Eq(lhs, rhs)
            symbols = sorted(equation.free_symbols, key=lambda s: s.name)
            if not symbols:
                return {"ok": True, "input": original, "equation": str(equation),
                        "result": "true" if lhs == rhs else "false"}
            solutions = sp.solve(equation, symbols[0], dict=True)
            return {
                "ok": True,
                "input": original,
                "equation": str(equation),
                "variable": str(symbols[0]),
                "result": str(solutions),
                "solutions": [str(s.get(symbols[0])) for s in solutions],
            }

        parsed = sp.sympify(expr, evaluate=True)
        symbols = sorted(parsed.free_symbols, key=lambda s: s.name)
        if not symbols:
            simplified = sp.simplify(parsed)
            return {"ok": True, "input": original, "result": str(simplified)}
        return {"ok": True, "input": original, "symbolic": str(sp.simplify(parsed)),
                "variables": [str(s) for s in symbols]}
    except Exception as exc:
        return {"ok": False, "input": original, "error": f"could not parse/solve: {exc}"}


def solve_from_image(image_path: str | Path) -> dict:
    """OCR an image, then attempt to solve the extracted expression."""
    ocr = extract_text(image_path)
    text = ocr.get("text", "")
    candidates = [ln.strip() for ln in text.splitlines() if re.search(r"[0-9xXa-zA-Z]", ln)]
    best = None
    for line in candidates:
        if any(op in line for op in "=+*/^") or re.search(r"\d", line):
            best = line
            break
    if best is None and candidates:
        best = candidates[0]
    if not best:
        return {"ok": False, "error": "no math expression found in image", "text": text}
    result = solve_equation(best)
    result["text"] = text
    return result


def analyze_image(image_path: str | Path, prompt: str) -> dict:
    """Ask the multimodal vision model a question about an image file."""
    cfg = load_config()
    b64 = image_b64(image_path)
    text = llm.vision(cfg, prompt, b64)
    return {"ok": True, "answer": text, "model": cfg.vision_model or cfg.model}


def explain_bytes(image_b64_str: str, prompt: str) -> dict:
    """Explain a base64-encoded image (e.g. the latest screen capture)."""
    cfg = load_config()
    text = llm.vision(cfg, prompt, image_b64_str)
    return {"ok": True, "answer": text, "model": cfg.vision_model or cfg.model}


# ---- Deterministic option picking (lowest-priority or hard ONLY) ------------

_TOKEN_RE = re.compile(r"[^a-z0-9]+")
_LOW_TOKENS = {"lowest", "low", "least", "min", "minimal", "basic", "free",
               "easy", "simplest", "cheapest", "lite"}
_HIGH_TOKENS = {"medium", "normal", "standard", "high", "pro", "premium", "ultra",
                "max", "top", "recommended", "priority", "advanced", "enterprise",
                "unlimited", "deluxe", "plus"}
_EXPLICIT_HIGH = {"pro", "premium", "ultra", "max", "top", "recommended",
                  "advanced", "enterprise", "deluxe"}
_HARD_TOKENS = {"hard", "difficult", "expert", "challenge"}


def _tokens(text: str) -> set:
    return {t for t in _TOKEN_RE.split((text or "").lower()) if t}


def _norm_option(opt, index: int) -> dict:
    if isinstance(opt, dict):
        label = str(opt.get("label") or opt.get("text") or opt.get("name")
                    or opt.get("title") or "").strip()
        rank = opt.get("priority_rank", opt.get("rank"))
        tier = str(opt.get("tier") or "").strip().lower()
        is_hard = bool(opt.get("is_hard")) or tier == "hard" or "hard" in label.lower()
    else:
        label = str(opt).strip()
        rank = None
        tier = ""
        is_hard = "hard" in label.lower()

    try:
        rank = int(rank) if rank is not None else None
    except (TypeError, ValueError):
        rank = None

    toks = _tokens(label) | _tokens(tier)
    is_hard = is_hard or bool(toks & _HARD_TOKENS)
    low = bool(toks & _LOW_TOKENS) or tier in _LOW_TOKENS
    high = bool(toks & _HIGH_TOKENS)
    if low and not (toks & _EXPLICIT_HIGH):
        high = False

    return {"label": label, "priority_rank": rank, "tier": tier or "unspecified",
            "is_hard": is_hard, "low": low, "high": high, "index": index}


def select_allowed_option(options: list, prefer: str = "lowest") -> dict:
    """Choose ONLY the lowest-priority/least-important option or the hard option.

    Higher-tier options (medium/normal/standard/high/pro/premium/ultra/max/top/
    recommended/...) are never eligible. The VLM's own preference is ignored.
    """
    normed = [_norm_option(opt, i) for i, opt in enumerate(options or [])]
    if not normed:
        return {"ok": False, "error": "no options provided", "rejected": []}

    lowest = [o for o in normed if o["low"] and not o["high"] and not o["is_hard"]]
    if not lowest:
        ranked = [o for o in normed if not o["is_hard"] and not o["high"]
                  and o["priority_rank"] is not None]
        if ranked:
            min_rank = min(o["priority_rank"] for o in ranked)
            lowest = [o for o in ranked if o["priority_rank"] == min_rank]

    hard = [o for o in normed if o["is_hard"]]

    # Last resort: an option with no tier/rank signal at all is treated as lowest,
    # but only when nothing explicitly higher exists to confuse it.
    if not lowest and not hard:
        unspecified = [o for o in normed if not o["high"]
                       and o["priority_rank"] is None]
        if unspecified:
            lowest = [unspecified[0]]

    if prefer == "hard":
        pool, strategy = (hard or lowest), "hard"
    else:
        pool, strategy = (lowest or hard), "lowest"

    chosen = pool[0] if pool else None
    if chosen is None:
        return {"ok": False,
                "error": "no eligible lowest-priority or hard option found",
                "rejected": [o["label"] for o in normed]}

    rejected = [o["label"] for o in normed if o["is_hard"] or o["high"]]
    if strategy == "hard":
        rejected = [o["label"] for o in normed if o is not chosen and not o["is_hard"]]

    return {
        "ok": True,
        "strategy": strategy,
        "label": chosen["label"],
        "tier": chosen["tier"],
        "priority_rank": chosen["priority_rank"],
        "is_hard": chosen["is_hard"],
        "option": {"label": chosen["label"], "tier": chosen["tier"],
                   "priority_rank": chosen["priority_rank"],
                   "is_hard": chosen["is_hard"]},
        "rejected": rejected,
    }


_PICK_PROMPT = (
    "List EVERY selectable option visible in this image as strict JSON only, with no prose: "
    '{"options": [{"label": "exact visible text", "priority_rank": 0, '
    '"tier": "lowest|low|medium|high|hard|other", "is_hard": false}]}. '
    "priority_rank 0 means the lowest-priority / least-important option; larger numbers mean "
    "higher priority. Set is_hard true only for a 'hard' difficulty option."
)


def _parse_options_json(text: str) -> list:
    if not text:
        return []
    match = re.search(r"```(?:json)?\s*(\{.*?\})\s*```", text, re.S)
    raw = match.group(1) if match else text
    obj = None
    try:
        obj = json.loads(raw)
    except Exception:
        start, end = raw.find("{"), raw.rfind("}")
        if start >= 0 and end > start:
            try:
                obj = json.loads(raw[start:end + 1])
            except Exception:
                obj = None
    if isinstance(obj, dict):
        opts = obj.get("options")
    else:
        opts = obj
    return opts if isinstance(opts, list) else []


def pick_option_from_bytes(image_b64_str: str, prompt: str = "",
                           prefer: str = "lowest") -> dict:
    """Ask the VLM to enumerate options, then deterministically pick an allowed one."""
    cfg = load_config()
    full = _PICK_PROMPT
    if prompt:
        full += f"\nContext: {prompt}"
    try:
        text = llm.vision(cfg, full, image_b64_str)
    except Exception as exc:
        return {"ok": False, "error": f"vision request failed: {exc}"}

    options = _parse_options_json(text)
    if not options:
        return {"ok": False, "error": "vision model returned no parseable options",
                "raw": (text or "")[:500]}

    result = select_allowed_option(options, prefer=prefer)
    result["raw"] = (text or "")[:500]
    return result


def pick_option_from_image(image_path: str | Path, prompt: str = "",
                           prefer: str = "lowest") -> dict:
    try:
        b64 = image_b64(image_path)
    except Exception as exc:
        return {"ok": False, "error": f"could not read image: {exc}"}
    return pick_option_from_bytes(b64, prompt, prefer=prefer)
