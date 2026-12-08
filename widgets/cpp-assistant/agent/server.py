"""FastAPI server exposing the Verity Agent on 127.0.0.1:8765."""
from __future__ import annotations

import json
import os

from fastapi import Depends, FastAPI, Header, HTTPException
from fastapi.responses import StreamingResponse
from pydantic import BaseModel

import orchestrator
import screen
import vision
from config import ensure_token, load_config, verify_token

VERSION = "1.0.0"
SERVICE = "verity-agent"

# Create the shared auth token on first startup so local clients can read it.
ensure_token()

app = FastAPI(title="Verity Agent", version=VERSION)


def require_auth(x_verity_token: str | None = Header(default=None)) -> None:
    if os.environ.get("VERITY_NO_AUTH") == "1":
        return
    if not verify_token(x_verity_token):
        raise HTTPException(status_code=401, detail="invalid or missing X-Verity-Token")


class CaptureReq(BaseModel):
    mode: str = "full"


class OcrReq(BaseModel):
    image_path: str | None = None


class SolveReq(BaseModel):
    expression: str | None = None
    image_path: str | None = None


class ExplainReq(BaseModel):
    prompt: str = "Explain what is shown on this screen and highlight the key content."
    image_path: str | None = None


class PickOptionReq(BaseModel):
    image_path: str | None = None
    image_b64: str | None = None
    prompt: str = ""
    prefer: str = "lowest"


class ChatReq(BaseModel):
    prompt: str
    image_path: str | None = None
    history: list[dict] | None = None
    max_steps: int | None = None
    session_id: str = "default"


class SessionResetReq(BaseModel):
    session_id: str = "default"


@app.get("/health")
def health() -> dict:
    cfg = load_config()
    status = orchestrator.get_status()
    return {
        "ok": True,
        "service": SERVICE,
        "version": VERSION,
        "provider": cfg.provider,
        "model": cfg.model,
        "vision_model": cfg.vision_model or cfg.model,
        "require_approval": cfg.require_approval,
        "max_steps": cfg.max_steps,
        "orchestrator_enabled": cfg.orchestrator_enabled,
        "orchestrator_url": cfg.orchestrator_url,
        "orchestrator_auto_approve": cfg.orchestrator_auto_approve,
        "busy": status.get("busy", False),
        "phase": status.get("phase", "idle"),
    }


@app.post("/screen/capture", dependencies=[Depends(require_auth)])
def screen_capture(req: CaptureReq) -> dict:
    try:
        return screen.capture(req.mode)
    except Exception as exc:
        raise HTTPException(status_code=500, detail=str(exc))


@app.get("/screen/latest", dependencies=[Depends(require_auth)])
def screen_latest() -> dict:
    return screen.latest()


@app.post("/vision/ocr", dependencies=[Depends(require_auth)])
def vision_ocr(req: OcrReq) -> dict:
    path = req.image_path or screen.latest().get("path")
    if not path:
        raise HTTPException(status_code=400, detail="no image_path and no prior capture")
    try:
        return vision.extract_text(path)
    except Exception as exc:
        raise HTTPException(status_code=500, detail=str(exc))


@app.post("/vision/solve", dependencies=[Depends(require_auth)])
def vision_solve(req: SolveReq) -> dict:
    if req.expression:
        return vision.solve_equation(req.expression)
    path = req.image_path or screen.latest().get("path")
    if not path:
        raise HTTPException(status_code=400, detail="provide expression or capture an image first")
    try:
        return vision.solve_from_image(path)
    except Exception as exc:
        raise HTTPException(status_code=500, detail=str(exc))


@app.post("/vision/explain", dependencies=[Depends(require_auth)])
def vision_explain(req: ExplainReq) -> dict:
    if req.image_path:
        try:
            return vision.analyze_image(req.image_path, req.prompt)
        except Exception as exc:
            raise HTTPException(status_code=500, detail=str(exc))
    latest = screen.latest()
    if not latest.get("ok"):
        try:
            latest = screen.capture("full")
        except Exception as exc:
            raise HTTPException(status_code=500, detail=str(exc))
    try:
        return vision.explain_bytes(latest["image_b64"], req.prompt)
    except Exception as exc:
        raise HTTPException(status_code=500, detail=str(exc))


@app.post("/vision/pick-option", dependencies=[Depends(require_auth)])
def vision_pick_option(req: PickOptionReq) -> dict:
    if req.image_b64:
        return vision.pick_option_from_bytes(req.image_b64, req.prompt, prefer=req.prefer)
    path = req.image_path or screen.latest().get("path")
    if not path:
        raise HTTPException(status_code=400, detail="provide image_path or image_b64")
    try:
        return vision.pick_option_from_image(path, req.prompt, prefer=req.prefer)
    except Exception as exc:
        raise HTTPException(status_code=500, detail=str(exc))


def _sse(events) -> StreamingResponse:
    def event_stream():
        for evt in events:
            yield f"data: {json.dumps(evt, ensure_ascii=False)}\n\n"
        yield "data: [DONE]\n\n"

    return StreamingResponse(event_stream(), media_type="text/event-stream",
                             headers={"Cache-Control": "no-cache", "X-Accel-Buffering": "no"})


@app.post("/chat/stream", dependencies=[Depends(require_auth)])
def chat_stream(req: ChatReq) -> StreamingResponse:
    return _sse(orchestrator.run_stream(req.prompt, req.image_path, req.history,
                                        req.max_steps, req.session_id))


@app.get("/chat/status", dependencies=[Depends(require_auth)])
def chat_status() -> dict:
    return {"ok": True, "status": orchestrator.get_status()}


@app.get("/chat/session", dependencies=[Depends(require_auth)])
def chat_session(session_id: str = "default") -> dict:
    return {"ok": True, "session_id": session_id,
            "messages": orchestrator.get_history(session_id)}


@app.post("/chat/session/reset", dependencies=[Depends(require_auth)])
def chat_session_reset(req: SessionResetReq | None = None) -> dict:
    sid = req.session_id if req else "default"
    return orchestrator.reset_session(sid)


@app.post("/chat/cancel", dependencies=[Depends(require_auth)])
def chat_cancel(session_id: str | None = None) -> dict:
    return orchestrator.cancel_active(session_id)


@app.post("/tools/approve/{action_id}/stream", dependencies=[Depends(require_auth)])
def tools_approve_stream(action_id: str) -> StreamingResponse:
    return _sse(orchestrator.resume_stream(action_id, approved=True))


@app.post("/tools/deny/{action_id}/stream", dependencies=[Depends(require_auth)])
def tools_deny_stream(action_id: str) -> StreamingResponse:
    return _sse(orchestrator.resume_stream(action_id, approved=False))


@app.post("/tools/approve/{action_id}", dependencies=[Depends(require_auth)])
def tools_approve(action_id: str) -> dict:
    return orchestrator.approve(action_id)


@app.post("/tools/deny/{action_id}", dependencies=[Depends(require_auth)])
def tools_deny(action_id: str) -> dict:
    return orchestrator.deny(action_id)


def main() -> None:
    import uvicorn
    cfg = load_config()
    uvicorn.run(app, host=cfg.host, port=cfg.port, log_level="info")


if __name__ == "__main__":
    main()
