#!/usr/bin/env python3
"""CrossPoint AI proxy: an OpenAI-compatible upstream with a chunked job API.

The e-reader never receives the whole model answer in one response. It starts a
job, polls until the upstream finishes, then downloads the stored answer in small
chunks and appends them to the transcript on the SD card. The answer lives here
only for AI_JOB_TTL seconds.

See README.md for configuration and the device-side contract.
"""

from __future__ import annotations

import hmac
import json
import os
import secrets
import threading
import time
import urllib.error
import urllib.request
from dataclasses import dataclass, field
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any
from urllib.parse import parse_qs, urlparse

import opencode_backend


def normalize_upstream_url(url: str) -> str:
    """Accept an OpenAI-compatible base URL as well as the full endpoint.

    OpenAI clients conventionally configure ``.../v1`` and POST to
    ``.../v1/chat/completions``. This proxy takes the full POST target, so a
    base ending in ``/v1`` is completed here; an explicit endpoint is preserved.
    """
    url = url.strip().rstrip("/")
    if url.endswith("/v1"):
        return url + "/chat/completions"
    return url


@dataclass
class Config:
    upstream_url: str
    upstream_key: str = ""
    upstream_headers: dict[str, str] = field(default_factory=dict)
    model: str = ""
    token: str = ""
    bind: str = "0.0.0.0"
    # Firmware auto mode connects to <gateway>:8080; keep in sync with
    # src/ai/LlmProtocol.h (kGatewayBackendPort).
    port: int = 8080
    max_answer_bytes: int = 256 * 1024
    max_request_bytes: int = 64 * 1024
    upstream_timeout: int = 180
    job_ttl: int = 3600
    max_jobs: int = 16
    backend: str = "openai"  # openai | opencode
    opencode_url: str = "http://127.0.0.1:4096"
    opencode_username: str = "opencode"
    opencode_password: str = ""
    opencode_agent: str = "ereader"
    opencode_directory: str = ""
    opencode_timeout: int = 600
    opencode_permission_timeout: int = 1800
    opencode_models_limit: int = 40
    auto_accept: bool = False
    job_store: str = ""

    @classmethod
    def from_env(cls) -> "Config":
        headers: dict[str, str] = {}
        raw_headers = os.environ.get("AI_UPSTREAM_HEADERS", "").strip()
        if raw_headers:
            parsed = json.loads(raw_headers)
            if not isinstance(parsed, dict):
                raise ValueError("AI_UPSTREAM_HEADERS must be a JSON object")
            headers = {str(k): str(v) for k, v in parsed.items()}

        backend = os.environ.get("AI_BACKEND", "openai").strip().lower() or "openai"
        if backend not in ("openai", "opencode"):
            raise ValueError("AI_BACKEND must be openai or opencode")
        auto_accept = os.environ.get("AI_AUTO_ACCEPT", "").strip().lower() in ("1", "true", "yes", "on")

        # The local OpenCode service writes its URL and Basic-auth password to
        # this state file. Read it only when the environment does not override
        # them; the password is never logged.
        opencode_state = None
        state_path = os.path.join(
            os.path.expanduser(os.environ.get("XDG_STATE_HOME", "~/.local/state")), "opencode", "service.json"
        )
        try:
            with open(state_path, "r", encoding="utf-8") as handle:
                candidate = json.load(handle)
            if isinstance(candidate, dict):
                opencode_state = candidate
        except (OSError, json.JSONDecodeError):
            pass
        opencode_directory = os.path.expanduser(os.environ.get("OPENCODE_DIRECTORY", "").strip())
        if backend == "opencode" and not opencode_directory:
            opencode_directory = os.path.expanduser("~/ereader-agent")
        opencode_url = os.environ.get("OPENCODE_URL", "").strip()
        if not opencode_url and isinstance(opencode_state, dict):
            opencode_url = str(opencode_state.get("url") or "").strip()
        opencode_password = os.environ.get("OPENCODE_PASSWORD", "").strip()
        if not opencode_password and isinstance(opencode_state, dict):
            opencode_password = str(opencode_state.get("password") or "").strip()

        return cls(
            upstream_url=normalize_upstream_url(os.environ.get("AI_UPSTREAM_URL", "").strip()),
            upstream_key=os.environ.get("AI_UPSTREAM_KEY", "").strip(),
            upstream_headers=headers,
            model=os.environ.get("AI_MODEL", "").strip(),
            token=os.environ.get("AI_PROXY_TOKEN", "").strip(),
            bind=os.environ.get("AI_BIND", "0.0.0.0").strip() or "0.0.0.0",
            port=int(os.environ.get("AI_PORT", "8080")),
            max_answer_bytes=int(os.environ.get("AI_MAX_ANSWER_BYTES", str(256 * 1024))),
            max_request_bytes=int(os.environ.get("AI_MAX_REQUEST_BYTES", str(64 * 1024))),
            upstream_timeout=int(os.environ.get("AI_UPSTREAM_TIMEOUT", "180")),
            job_ttl=int(os.environ.get("AI_JOB_TTL", "3600")),
            max_jobs=int(os.environ.get("AI_MAX_JOBS", "16")),
            backend=backend,
            opencode_url=opencode_url or "http://127.0.0.1:4096",
            opencode_username=os.environ.get("OPENCODE_USERNAME", "opencode").strip() or "opencode",
            opencode_password=opencode_password,
            opencode_agent=os.environ.get("OPENCODE_AGENT", "ereader").strip() or "ereader",
            opencode_directory=opencode_directory,
            opencode_timeout=int(os.environ.get("OPENCODE_TIMEOUT", "600")),
            opencode_permission_timeout=int(os.environ.get("OPENCODE_PERMISSION_TIMEOUT", "1800")),
            opencode_models_limit=int(os.environ.get("OPENCODE_MODELS_LIMIT", "40")),
            auto_accept=auto_accept,
            job_store=os.path.expanduser(os.environ.get("AI_JOB_STORE", "").strip()),
        )


@dataclass
class Job:
    id: str
    status: str = "pending"  # pending | ready | error
    content: bytes = b""
    error: str = ""
    created: float = field(default_factory=time.monotonic)
    accessed: float = field(default_factory=time.monotonic)
    permission_id: str = ""
    permission_action: str = ""
    permission_resource: str = ""
    permission_decision: str = ""
    permission_event: threading.Event = field(default_factory=threading.Event)
    cancelled: threading.Event = field(default_factory=threading.Event)


class JobStore:
    def __init__(self, ttl: int, max_jobs: int, persist_dir: str = "") -> None:
        self._ttl = max(1, ttl)
        self._max_jobs = max(1, max_jobs)
        self._lock = threading.Lock()
        self._jobs: dict[str, Job] = {}
        self._persist_dir = persist_dir
        if self._persist_dir:
            os.makedirs(self._persist_dir, exist_ok=True)
            self._load_persisted()

    def _job_file(self, job_id: str) -> str:
        return os.path.join(self._persist_dir, f"{job_id}.json")

    def _persist_locked(self, job: Job) -> None:
        if not self._persist_dir:
            return
        path = self._job_file(job.id)
        payload = {
            "status": job.status,
            "error": job.error,
            "content": job.content.decode("utf-8", "replace"),
        }
        try:
            tmp = path + ".tmp"
            with open(tmp, "w", encoding="utf-8") as handle:
                json.dump(payload, handle, ensure_ascii=False)
            os.replace(tmp, path)
        except OSError as exc:
            print(f"[proxy] could not persist job {job.id}: {exc}", flush=True)

    def _remove_file_locked(self, job_id: str) -> None:
        if not self._persist_dir:
            return
        try:
            os.remove(self._job_file(job_id))
        except FileNotFoundError:
            pass
        except OSError as exc:
            print(f"[proxy] could not remove job {job_id}: {exc}", flush=True)

    def _load_persisted(self) -> None:
        try:
            names = os.listdir(self._persist_dir)
        except OSError:
            return
        for name in names:
            if not name.endswith(".json"):
                continue
            path = os.path.join(self._persist_dir, name)
            try:
                with open(path, "r", encoding="utf-8") as handle:
                    payload = json.load(handle)
            except (OSError, json.JSONDecodeError):
                continue
            if not isinstance(payload, dict):
                continue
            job_id = name[:-5]
            status = payload.get("status")
            if status not in ("pending", "ready", "error"):
                continue
            job = Job(job_id)
            job.status = status
            job.error = str(payload.get("error") or "")
            content = payload.get("content")
            job.content = content.encode("utf-8") if isinstance(content, str) else b""
            if status == "pending":
                # A worker cannot be resumed after a proxy restart. Keep the id
                # visible so the device can report the failure and resubmit.
                job.status = "error"
                job.error = "proxy restarted before the task finished; resubmit"
            self._jobs[job_id] = job
            self._persist_locked(job)

    def _drop_locked(self, job_id: str) -> None:
        job = self._jobs.pop(job_id, None)
        if job:
            job.cancelled.set()
            job.permission_event.set()
        self._remove_file_locked(job_id)

    def _cleanup_locked(self) -> None:
        now = time.monotonic()
        expired = [k for k, j in self._jobs.items() if now - j.accessed > self._ttl]
        for key in expired:
            self._drop_locked(key)
        if len(self._jobs) < self._max_jobs:
            return
        # Drop the least recently used job that is already finished first; a
        # pending job can still be evicted, its worker then stops.
        finished = sorted((k for k, j in self._jobs.items() if j.status != "pending"),
                          key=lambda k: self._jobs[k].accessed)
        for key in finished:
            if len(self._jobs) < self._max_jobs:
                break
            self._drop_locked(key)
        while len(self._jobs) >= self._max_jobs:
            oldest = min(self._jobs, key=lambda k: self._jobs[k].accessed)
            self._drop_locked(oldest)

    def create(self) -> str:
        with self._lock:
            self._cleanup_locked()
            job_id = secrets.token_urlsafe(18)
            job = Job(job_id)
            self._jobs[job_id] = job
            self._persist_locked(job)
            return job_id

    def set_ready(self, job_id: str, content: bytes) -> None:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job:
                return
            job.content = content
            job.status = "ready"
            job.error = ""
            job.permission_id = ""
            job.permission_action = ""
            job.permission_resource = ""
            job.permission_decision = ""
            job.permission_event.set()
            job.accessed = time.monotonic()
            self._persist_locked(job)

    def set_error(self, job_id: str, message: str) -> None:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job:
                return
            job.status = "error"
            job.error = message[:512]
            job.permission_id = ""
            job.permission_action = ""
            job.permission_resource = ""
            job.permission_decision = ""
            job.permission_event.set()
            job.accessed = time.monotonic()
            self._persist_locked(job)

    def set_permission(self, job_id: str, request_id: str, action: str, resource: str) -> None:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job:
                return
            job.permission_id = request_id
            job.permission_action = action[:64]
            job.permission_resource = resource[:512]
            job.permission_decision = ""
            job.permission_event.clear()
            job.accessed = time.monotonic()

    def clear_permission(self, job_id: str) -> None:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job:
                return
            job.permission_id = ""
            job.permission_action = ""
            job.permission_resource = ""
            job.permission_decision = ""
            job.permission_event.set()

    def wait_permission(self, job_id: str, timeout: float) -> str:
        with self._lock:
            job = self._jobs.get(job_id)
        if not job:
            return "cancel"
        job.permission_event.wait(max(1.0, timeout))
        with self._lock:
            job = self._jobs.get(job_id)
            if not job or job.cancelled.is_set():
                return "cancel"
            decision = job.permission_decision
            job.permission_decision = ""
            return decision or "reject"

    def reply_permission(self, job_id: str, request_id: str, decision: str) -> bool:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job or not job.permission_id or job.permission_id != request_id:
                return False
            if decision not in ("once", "always", "reject"):
                return False
            job.permission_decision = decision
            job.permission_event.set()
            return True

    def is_cancelled(self, job_id: str) -> bool:
        with self._lock:
            job = self._jobs.get(job_id)
            return job is None or job.cancelled.is_set()

    def status(self, job_id: str) -> dict[str, Any] | None:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job:
                return None
            job.accessed = time.monotonic()
            payload: dict[str, Any] = {
                "status": job.status,
                "bytes": len(job.content),
                "message": job.error,
            }
            if job.permission_id:
                payload["permission"] = {
                    "id": job.permission_id,
                    "action": job.permission_action,
                    "resource": job.permission_resource,
                }
            return payload

    def chunk(self, job_id: str, offset: int, length: int) -> tuple[int, bytes] | None:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job:
                return None
            if job.status == "pending":
                return 409, b""
            if job.status == "error":
                return 409, b""
            job.accessed = time.monotonic()
            if offset < 0 or offset >= len(job.content):
                return 416, b""
            end = min(len(job.content), offset + max(1, min(length, 8192)))
            return 200, job.content[offset:end]

    def delete(self, job_id: str) -> None:
        with self._lock:
            self._drop_locked(job_id)

    def cleanup(self) -> None:
        with self._lock:
            self._cleanup_locked()


def truncate_utf8(data: bytes, max_bytes: int) -> bytes:
    if max_bytes <= 0:
        return b""
    if len(data) <= max_bytes:
        return data
    if max_bytes < 4:
        return data[:max_bytes]
    end = max_bytes - 3
    while end > 0 and (data[end] & 0xC0) == 0x80:
        end -= 1
    return data[:end] + "\u2026".encode("utf-8")


def extract_content(doc: Any) -> str:
    choices = doc.get("choices") if isinstance(doc, dict) else None
    if not isinstance(choices, list) or not choices:
        raise ValueError("upstream response has no choices")
    message = choices[0].get("message") if isinstance(choices[0], dict) else None
    content = message.get("content") if isinstance(message, dict) else None
    if isinstance(content, str):
        return content
    if isinstance(content, list):
        # Newer providers may return [{type: "text", text: "..."}].
        parts = []
        for part in content:
            if isinstance(part, dict) and isinstance(part.get("text"), str):
                parts.append(part["text"])
        return "".join(parts)
    raise ValueError("upstream response has no content")


class App:
    def __init__(self, config: Config) -> None:
        self.config = config
        self.store = JobStore(config.job_ttl, config.max_jobs, config.job_store)
        self.opencode: opencode_backend.OpenCodeClient | None = None
        if config.backend == "opencode":
            if config.opencode_directory:
                try:
                    os.makedirs(config.opencode_directory, exist_ok=True)
                except OSError as exc:
                    print(f"[proxy] could not create OPENCODE_DIRECTORY: {exc}", flush=True)
            self.opencode = opencode_backend.OpenCodeClient(
                config.opencode_url,
                config.opencode_password,
                config.opencode_username,
                timeout=min(30, max(5, config.opencode_timeout)),
            )

    def start(
        self,
        messages: list[dict[str, str]],
        model: str,
        max_tokens: int | None = None,
        auto_accept: bool | None = None,
        allow_permission: bool = False,
    ) -> str:
        job_id = self.store.create()
        target = self._run_opencode if self.config.backend == "opencode" else self._run_openai
        thread = threading.Thread(
            target=target, args=(job_id, messages, model, max_tokens, auto_accept, allow_permission), daemon=True
        )
        thread.start()
        return job_id

    @staticmethod
    def _prompt_from_messages(messages: list[dict[str, str]]) -> str:
        parts: list[str] = []
        for message in messages:
            role = message.get("role")
            content = message.get("content", "")
            if not isinstance(content, str) or not content:
                continue
            if role == "system":
                parts.append(f"Instructions: {content}")
            elif role == "user":
                parts.append(f"User: {content}")
            else:
                parts.append(f"Assistant: {content}")
        parts.append(
            "Respond to the last User message. Use web search or short code execution when it helps. "
            "Answer in the user's language, in plain text, concisely."
        )
        return "\n\n".join(parts)

    def _run_opencode(
        self,
        job_id: str,
        messages: list[dict[str, str]],
        model: str,
        max_tokens: int | None,
        auto_accept: bool | None,
        allow_permission: bool,
    ) -> None:
        del max_tokens
        cfg = self.config
        client = self.opencode
        if client is None:
            self.store.set_error(job_id, "OpenCode backend is not configured")
            return
        prompt = self._prompt_from_messages(messages)
        auto = cfg.auto_accept if auto_accept is None else bool(auto_accept)

        def on_permission(request: dict[str, Any]) -> str:
            if not allow_permission:
                raise opencode_backend.OpenCodeError(
                    "tool approval required; use a new task or enable Auto-accept"
                )
            request_id = str(request.get("id") or "")
            action = str(request.get("action") or "")
            resources = request.get("resources")
            resource = "; ".join(str(item) for item in resources) if isinstance(resources, list) else ""
            self.store.set_permission(job_id, request_id, action, resource)
            decision = self.store.wait_permission(job_id, cfg.opencode_permission_timeout)
            self.store.clear_permission(job_id)
            return decision if decision in ("once", "always", "reject") else "reject"

        try:
            text = opencode_backend.run_session(
                client,
                prompt=prompt,
                model=model,
                agent=cfg.opencode_agent,
                directory=cfg.opencode_directory,
                auto_accept=auto,
                timeout=cfg.opencode_timeout,
                should_stop=lambda: self.store.is_cancelled(job_id),
                on_permission=on_permission,
            )
            if self.store.is_cancelled(job_id):
                return
            text = text.replace("\r\n", "\n").replace("\r", "\n")
            if not text.strip():
                raise opencode_backend.OpenCodeError("OpenCode returned an empty answer")
            encoded = text.encode("utf-8")
            self.store.set_ready(job_id, truncate_utf8(encoded, cfg.max_answer_bytes))
        except Exception as exc:  # noqa: BLE001 - the job must receive a readable failure
            if not self.store.is_cancelled(job_id):
                message = str(exc) or exc.__class__.__name__
                print(f"[proxy] OpenCode job error: {message}", flush=True)
                self.store.set_error(job_id, message)

    def _run_openai(
        self,
        job_id: str,
        messages: list[dict[str, str]],
        model: str,
        max_tokens: int | None,
        auto_accept: bool | None,
        allow_permission: bool,
    ) -> None:
        del auto_accept, allow_permission
        cfg = self.config
        payload: dict[str, Any] = {
            "model": model or cfg.model,
            "messages": messages,
            "stream": False,
        }
        if max_tokens is not None:
            payload["max_tokens"] = max_tokens
        body = json.dumps(payload).encode("utf-8")
        headers = {"Content-Type": "application/json", "User-Agent": "crosspoint-ai-proxy"}
        if cfg.upstream_key:
            headers["Authorization"] = f"Bearer {cfg.upstream_key}"
        headers.update(cfg.upstream_headers)

        try:
            request = urllib.request.Request(cfg.upstream_url, data=body, headers=headers, method="POST")
            with urllib.request.urlopen(request, timeout=cfg.upstream_timeout) as response:
                raw = response.read(max(cfg.max_answer_bytes * 4, 1 << 20))
            doc = json.loads(raw)
            error = doc.get("error") if isinstance(doc, dict) else None
            if error:
                if isinstance(error, dict):
                    message = str(error.get("message") or error)
                else:
                    message = str(error)
                raise RuntimeError(message)
            content = extract_content(doc).replace("\r\n", "\n").replace("\r", "\n")
            if not content:
                raise RuntimeError("upstream returned an empty answer")
            encoded = content.encode("utf-8")
            self.store.set_ready(job_id, truncate_utf8(encoded, cfg.max_answer_bytes))
        except urllib.error.HTTPError as exc:
            try:
                raw_error = exc.read(8192)
                doc = json.loads(raw_error)
                error = doc.get("error") if isinstance(doc, dict) else None
                if isinstance(error, dict):
                    message = str(error.get("message") or error)
                else:
                    message = str(error or raw_error[:180].decode("utf-8", "replace"))
            except Exception:
                message = f"upstream HTTP {exc.code}"
            self.store.set_error(job_id, message)
        except Exception as exc:  # noqa: BLE001 - the job must receive a readable failure
            self.store.set_error(job_id, str(exc) or exc.__class__.__name__)

    def models(self) -> list[dict[str, str]]:
        if self.config.backend == "opencode" and self.opencode is not None:
            return [
                {"id": model.id, "name": model.name, "provider": model.provider}
                for model in self.opencode.models(
                    self.config.opencode_models_limit, self.config.opencode_directory
                )
            ]
        if self.config.model:
            return [{"id": self.config.model, "name": self.config.model, "provider": ""}]
        return []


class ProxyServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, address: tuple[str, int], app: App) -> None:
        self.app = app
        super().__init__(address, ProxyHandler)


class ProxyHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "CrossPointAIProxy/1.0"

    def setup(self) -> None:
        super().setup()
        # A stalled device or scanner must not pin a worker thread forever.
        self.connection.settimeout(30)
        # Log the TCP peer before parsing: this distinguishes "the device never
        # reached the proxy" from an HTTP/TLS or routing problem.
        print(f"[proxy] connection from {self.client_address[0]}:{self.client_address[1]}", flush=True)

    @property
    def app(self) -> App:
        return self.server.app  # type: ignore[attr-defined]

    def log_message(self, fmt: str, *args: Any) -> None:
        # Never log headers or bodies: they carry the token, question, answer.
        print(f"[proxy] {self.address_string()} {fmt % args}", flush=True)

    def _send_json(self, status: int, payload: dict[str, Any]) -> None:
        data = json.dumps(payload).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def _send_bytes(self, status: int, data: bytes) -> None:
        self.send_response(status)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        if data:
            self.wfile.write(data)

    def _authorized(self) -> bool:
        token = self.app.config.token
        if not token:
            return True
        supplied = self.headers.get("Authorization", "")
        return hmac.compare_digest(supplied.encode("utf-8", "ignore"), f"Bearer {token}".encode("utf-8"))

    def _require_auth(self) -> bool:
        if self._authorized():
            return True
        self._send_json(401, {"error": {"message": "unauthorized"}})
        return False

    def _read_body(self) -> bytes | None:
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            self._send_json(400, {"error": {"message": "bad content-length"}})
            return None
        if length <= 0 or length > self.app.config.max_request_bytes:
            self._send_json(413, {"error": {"message": "request too large"}})
            return None
        return self.rfile.read(length)

    def _job_path(self) -> tuple[str, str] | None:
        parts = [p for p in urlparse(self.path).path.split("/") if p]
        # /v1/jobs/<id>, /v1/jobs/<id>/chunk or /v1/jobs/<id>/permission
        if len(parts) < 3 or parts[0] != "v1" or parts[1] != "jobs":
            return None
        if len(parts) == 3:
            return parts[2], ""
        if len(parts) == 4 and parts[3] in ("chunk", "permission"):
            return parts[2], parts[3]
        return None

    def do_GET(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        parsed = urlparse(self.path)
        if parsed.path == "/health":
            self._send_json(200, {"ok": True})
            return
        if not self._require_auth():
            return
        if parsed.path == "/v1/models":
            try:
                self._send_json(200, {"models": self.app.models()})
            except Exception as exc:  # noqa: BLE001 - report the backend failure
                self._send_json(502, {"error": {"message": str(exc) or exc.__class__.__name__}})
            return
        route = self._job_path()
        if route is None:
            self._send_json(404, {"error": {"message": "not found"}})
            return
        job_id, suffix = route
        if suffix == "":
            status = self.app.store.status(job_id)
            if status is None:
                self._send_json(404, {"error": {"message": "no such job"}})
                return
            self._send_json(200, status)
            return
        if suffix != "chunk":
            self._send_json(404, {"error": {"message": "not found"}})
            return

        try:
            query = parse_qs(parsed.query)
            offset = int(query.get("offset", ["0"])[0])
            length = int(query.get("len", ["4096"])[0])
        except ValueError:
            self._send_json(400, {"error": {"message": "bad range"}})
            return
        result = self.app.store.chunk(job_id, offset, length)
        if result is None:
            self._send_json(404, {"error": {"message": "no such job"}})
            return
        status, data = result
        if status == 200:
            self._send_bytes(200, data)
        elif status == 416:
            self._send_json(416, {"error": {"message": "offset out of range"}})
        else:
            self._send_json(409, {"error": {"message": "job is not ready"}})

    def do_POST(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        path = urlparse(self.path).path
        if path == "/v1/ask":
            if not self._require_auth():
                return
            raw = self._read_body()
            if raw is None:
                return
            try:
                doc = json.loads(raw)
            except json.JSONDecodeError:
                self._send_json(400, {"error": {"message": "invalid JSON"}})
                return
            messages = doc.get("messages") if isinstance(doc, dict) else None
            if not isinstance(messages, list) or not messages:
                self._send_json(400, {"error": {"message": "messages must be a non-empty array"}})
                return
            for message in messages:
                if not isinstance(message, dict):
                    self._send_json(400, {"error": {"message": "bad message"}})
                    return
                if message.get("role") not in ("system", "user", "assistant"):
                    self._send_json(400, {"error": {"message": "bad role"}})
                    return
                if not isinstance(message.get("content"), str):
                    self._send_json(400, {"error": {"message": "bad content"}})
                    return
            model = doc.get("model") if isinstance(doc.get("model"), str) else ""
            if self.app.config.backend == "openai" and not (model or self.app.config.model):
                self._send_json(400, {"error": {"message": "model is required"}})
                return
            max_tokens = doc.get("max_tokens")
            if max_tokens is not None and (
                isinstance(max_tokens, bool) or not isinstance(max_tokens, int) or not 1 <= max_tokens <= 8192
            ):
                self._send_json(400, {"error": {"message": "bad max_tokens"}})
                return
            auto_accept = doc.get("auto_accept")
            if auto_accept is not None and not isinstance(auto_accept, bool):
                self._send_json(400, {"error": {"message": "bad auto_accept"}})
                return
            allow_permission = doc.get("task", False)
            if not isinstance(allow_permission, bool):
                self._send_json(400, {"error": {"message": "bad task"}})
                return
            job_id = self.app.start(messages, model, max_tokens, auto_accept, allow_permission)
            self._send_json(202, {"job": job_id})
            return

        route = self._job_path()
        if route is None or route[1] != "permission":
            self._send_json(404, {"error": {"message": "not found"}})
            return
        if not self._require_auth():
            return
        raw = self._read_body()
        if raw is None:
            return
        try:
            doc = json.loads(raw)
        except json.JSONDecodeError:
            self._send_json(400, {"error": {"message": "invalid JSON"}})
            return
        request_id = doc.get("requestId", doc.get("request_id")) if isinstance(doc, dict) else None
        decision = doc.get("decision") if isinstance(doc, dict) else None
        if not isinstance(request_id, str) or not request_id or decision not in ("once", "always", "reject"):
            self._send_json(400, {"error": {"message": "requestId and decision are required"}})
            return
        if not self.app.store.reply_permission(route[0], request_id, decision):
            self._send_json(409, {"error": {"message": "no such pending permission"}})
            return
        self.send_response(204)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_DELETE(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        if not self._require_auth():
            return
        route = self._job_path()
        if route is None or route[1] != "":
            self._send_json(404, {"error": {"message": "not found"}})
            return
        self.app.store.delete(route[0])
        self.send_response(204)
        self.send_header("Content-Length", "0")
        self.end_headers()


def create_server(config: Config) -> ProxyServer:
    if config.backend == "openai" and not config.upstream_url:
        raise ValueError("AI_UPSTREAM_URL is required for the OpenAI backend")
    app = App(config)
    server = ProxyServer((config.bind, config.port), app)

    def cleaner() -> None:
        while True:
            time.sleep(30)
            app.store.cleanup()

    threading.Thread(target=cleaner, daemon=True).start()
    return server


def main() -> int:
    config = Config.from_env()
    server = create_server(config)
    host, port = server.server_address
    if config.backend == "opencode":
        print(f"[proxy] listening on {host}:{port}; backend=opencode url={config.opencode_url}", flush=True)
    else:
        print(f"[proxy] listening on {host}:{port}; upstream={config.upstream_url}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
