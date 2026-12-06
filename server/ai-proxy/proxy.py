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
    port: int = 8080
    max_answer_bytes: int = 256 * 1024
    max_request_bytes: int = 64 * 1024
    upstream_timeout: int = 180
    job_ttl: int = 600
    max_jobs: int = 16

    @classmethod
    def from_env(cls) -> "Config":
        headers: dict[str, str] = {}
        raw_headers = os.environ.get("AI_UPSTREAM_HEADERS", "").strip()
        if raw_headers:
            parsed = json.loads(raw_headers)
            if not isinstance(parsed, dict):
                raise ValueError("AI_UPSTREAM_HEADERS must be a JSON object")
            headers = {str(k): str(v) for k, v in parsed.items()}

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
            job_ttl=int(os.environ.get("AI_JOB_TTL", "600")),
            max_jobs=int(os.environ.get("AI_MAX_JOBS", "16")),
        )


@dataclass
class Job:
    id: str
    status: str = "pending"  # pending | ready | error
    content: bytes = b""
    error: str = ""
    created: float = field(default_factory=time.monotonic)
    accessed: float = field(default_factory=time.monotonic)


class JobStore:
    def __init__(self, ttl: int, max_jobs: int) -> None:
        self._ttl = max(1, ttl)
        self._max_jobs = max(1, max_jobs)
        self._lock = threading.Lock()
        self._jobs: dict[str, Job] = {}

    def _cleanup_locked(self) -> None:
        now = time.monotonic()
        expired = [k for k, j in self._jobs.items() if now - j.accessed > self._ttl]
        for key in expired:
            del self._jobs[key]
        if len(self._jobs) < self._max_jobs:
            return
        # Drop the least recently used job that is already finished first; a
        # pending job can still be evicted, its worker then stores into nothing.
        finished = sorted((k for k, j in self._jobs.items() if j.status != "pending"),
                          key=lambda k: self._jobs[k].accessed)
        for key in finished:
            if len(self._jobs) < self._max_jobs:
                break
            del self._jobs[key]
        while len(self._jobs) >= self._max_jobs:
            oldest = min(self._jobs, key=lambda k: self._jobs[k].accessed)
            del self._jobs[oldest]

    def create(self) -> str:
        with self._lock:
            self._cleanup_locked()
            job_id = secrets.token_urlsafe(18)
            self._jobs[job_id] = Job(job_id)
            return job_id

    def set_ready(self, job_id: str, content: bytes) -> None:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job:
                return
            job.content = content
            job.status = "ready"
            job.error = ""
            job.accessed = time.monotonic()

    def set_error(self, job_id: str, message: str) -> None:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job:
                return
            job.status = "error"
            job.error = message[:512]
            job.accessed = time.monotonic()

    def status(self, job_id: str) -> dict[str, Any] | None:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job:
                return None
            job.accessed = time.monotonic()
            return {
                "status": job.status,
                "bytes": len(job.content),
                "message": job.error,
            }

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
            self._jobs.pop(job_id, None)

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
        self.store = JobStore(config.job_ttl, config.max_jobs)

    def start(self, messages: list[dict[str, str]], model: str, max_tokens: int | None = None) -> str:
        job_id = self.store.create()
        thread = threading.Thread(target=self._run, args=(job_id, messages, model, max_tokens), daemon=True)
        thread.start()
        return job_id

    def _run(self, job_id: str, messages: list[dict[str, str]], model: str, max_tokens: int | None) -> None:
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
        # /v1/jobs/<id> or /v1/jobs/<id>/chunk
        if len(parts) < 3 or parts[0] != "v1" or parts[1] != "jobs":
            return None
        if len(parts) == 3:
            return parts[2], ""
        if len(parts) == 4 and parts[3] == "chunk":
            return parts[2], "chunk"
        return None

    def do_GET(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        parsed = urlparse(self.path)
        if parsed.path == "/health":
            self._send_json(200, {"ok": True})
            return
        if not self._require_auth():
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
        if urlparse(self.path).path != "/v1/ask":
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
        if not (model or self.app.config.model):
            self._send_json(400, {"error": {"message": "model is required"}})
            return
        max_tokens = doc.get("max_tokens")
        if max_tokens is not None and (
            isinstance(max_tokens, bool) or not isinstance(max_tokens, int) or not 1 <= max_tokens <= 8192
        ):
            self._send_json(400, {"error": {"message": "bad max_tokens"}})
            return
        job_id = self.app.start(messages, model, max_tokens)
        self._send_json(202, {"job": job_id})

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
    if not config.upstream_url:
        raise ValueError("AI_UPSTREAM_URL is required")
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
