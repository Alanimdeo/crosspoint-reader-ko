from __future__ import annotations

import json
import os
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from unittest import mock

import proxy


class _FakeUpstream(BaseHTTPRequestHandler):
    answer = "안녕\nworld"
    fail = False

    def log_message(self, *_args):  # silence the fake server
        pass

    def do_POST(self):  # noqa: N802
        length = int(self.headers.get("Content-Length", "0"))
        body = json.loads(self.rfile.read(length))
        content = body["messages"][-1]["content"]
        if self.fail or "fail" in content:
            payload = json.dumps({"error": {"message": "upstream rejected the request"}}).encode()
            self.send_response(401)
        else:
            payload = json.dumps(
                {"choices": [{"message": {"role": "assistant", "content": self.answer}}]}
            ).encode()
            self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def _request(method: str, url: str, token: str | None = None, payload=None):
    data = json.dumps(payload).encode() if payload is not None else None
    req = urllib.request.Request(url, data=data, method=method)
    if payload is not None:
        req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", f"Bearer {token}")
    try:
        with urllib.request.urlopen(req, timeout=5) as response:
            return response.status, response.read()
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read()


class ProxyUnitTest(unittest.TestCase):
    def test_truncate_on_codepoint(self):
        text = "가" * 10  # 30 bytes
        out = proxy.truncate_utf8(text.encode(), 10)
        self.assertTrue(out.endswith("\u2026".encode()))
        self.assertLessEqual(len(out), 10)
        out.decode("utf-8")  # must not split a codepoint

    def test_job_store_persists_completed_answer(self):
        with tempfile.TemporaryDirectory() as directory:
            store = proxy.JobStore(60, 4, directory)
            job = store.create()
            store.set_ready(job, "저장된 답변".encode())
            reopened = proxy.JobStore(60, 4, directory)
            doc = reopened.status(job)
            self.assertIsNotNone(doc)
            self.assertEqual(doc["status"], "ready")
            chunk = reopened.chunk(job, 0, 4096)
            self.assertEqual(chunk, (200, "저장된 답변".encode()))

            pending = reopened.create()
            after_restart = proxy.JobStore(60, 4, directory)
            doc = after_restart.status(pending)
            self.assertIsNotNone(doc)
            self.assertEqual(doc["status"], "error")
            self.assertIn("resubmit", doc["message"])

    def test_extract_content_accepts_parts(self):
        doc = {"choices": [{"message": {"content": [{"type": "text", "text": "a"}, {"text": "b"}]}}]}
        self.assertEqual(proxy.extract_content(doc), "ab")

    def test_extract_content_rejects_empty(self):
        with self.assertRaises(ValueError):
            proxy.extract_content({"choices": []})

    def test_normalize_upstream_url(self):
        self.assertEqual(
            proxy.normalize_upstream_url("https://opencode.ai/inference/go/openai/v1"),
            "https://opencode.ai/inference/go/openai/v1/chat/completions",
        )
        self.assertEqual(
            proxy.normalize_upstream_url("https://opencode.ai/inference/go/openai/v1/"),
            "https://opencode.ai/inference/go/openai/v1/chat/completions",
        )
        explicit = "https://api.example.com/v1/chat/completions"
        self.assertEqual(proxy.normalize_upstream_url(explicit), explicit)

    def test_default_port_and_bind_match_firmware_contract(self):
        # Firmware auto mode connects to <gateway>:8080; see
        # src/ai/LlmProtocol.h (kGatewayBackendPort).
        with mock.patch.dict(os.environ, {"AI_UPSTREAM_URL": "http://example.invalid/v1"}, clear=True):
            config = proxy.Config.from_env()
        self.assertEqual(config.port, 8080)
        self.assertEqual(config.bind, "0.0.0.0")


class ProxyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.upstream = ThreadingHTTPServer(("127.0.0.1", 0), _FakeUpstream)
        cls.upstream.daemon_threads = True
        cls.upstream_thread = threading.Thread(target=cls.upstream.serve_forever, daemon=True)
        cls.upstream_thread.start()

        config = proxy.Config(
            upstream_url=f"http://127.0.0.1:{cls.upstream.server_address[1]}/v1/chat/completions",
            token="device-token",
            bind="127.0.0.1",
            port=0,
            max_jobs=4,
        )
        cls.server = proxy.create_server(config)
        cls.base = f"http://127.0.0.1:{cls.server.server_address[1]}"
        cls.server_thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.server_thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.upstream.shutdown()
        cls.upstream.server_close()

    def _ask(self, content="question"):
        status, body = _request(
            "POST",
            f"{self.base}/v1/ask",
            "device-token",
            {"model": "test-model", "messages": [{"role": "user", "content": content}]},
        )
        self.assertEqual(status, 202)
        return json.loads(body)["job"]

    def _wait(self, job):
        for _ in range(100):
            status, body = _request("GET", f"{self.base}/v1/jobs/{job}", "device-token")
            self.assertEqual(status, 200)
            doc = json.loads(body)
            if doc["status"] != "pending":
                return doc
            time.sleep(0.02)
        self.fail("job did not finish")

    def test_chunked_answer(self):
        job = self._ask()
        doc = self._wait(job)
        self.assertEqual(doc["status"], "ready")
        total = doc["bytes"]
        self.assertEqual(total, len("안녕\nworld".encode()))

        chunks = []
        offset = 0
        while offset < total:
            status, body = _request(
                "GET", f"{self.base}/v1/jobs/{job}/chunk?offset={offset}&len=4", "device-token"
            )
            self.assertEqual(status, 200)
            self.assertTrue(body)
            chunks.append(body)
            offset += len(body)
        self.assertEqual(b"".join(chunks).decode(), "안녕\nworld")

        status, _ = _request("DELETE", f"{self.base}/v1/jobs/{job}", "device-token")
        self.assertEqual(status, 204)
        status, _ = _request("GET", f"{self.base}/v1/jobs/{job}", "device-token")
        self.assertEqual(status, 404)

    def test_upstream_error_is_reported(self):
        job = self._ask("please fail")
        doc = self._wait(job)
        self.assertEqual(doc["status"], "error")
        self.assertIn("upstream rejected", doc["message"])

    def test_token_is_required(self):
        status, _ = _request("GET", f"{self.base}/v1/jobs/nope")
        self.assertEqual(status, 401)

    def test_chunk_range(self):
        job = self._ask()
        self._wait(job)
        status, _ = _request(
            "GET", f"{self.base}/v1/jobs/{job}/chunk?offset=9999&len=4", "device-token"
        )
        self.assertEqual(status, 416)

    def test_bad_max_tokens(self):
        status, _ = _request(
            "POST",
            f"{self.base}/v1/ask",
            "device-token",
            {"messages": [{"role": "user", "content": "q"}], "max_tokens": 0},
        )
        self.assertEqual(status, 400)


if __name__ == "__main__":
    unittest.main()


class _FakeOpenCodeHandler(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    @property
    def state(self):
        return self.server.state  # type: ignore[attr-defined]

    def _json(self, status, payload):
        data = json.dumps(payload).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def _body(self):
        length = int(self.headers.get("Content-Length", "0"))
        return json.loads(self.rfile.read(length)) if length else {}

    def do_GET(self):  # noqa: N802
        path = urllib.parse.urlparse(self.path).path
        if path == "/api/session/active":
            self._json(200, {"data": {}})
            return
        if path == "/api/model":
            self._json(
                200,
                {
                    "location": {"directory": "/tmp"},
                    "data": [
                        {
                            "id": "m1",
                            "modelID": "m1",
                            "providerID": "open",
                            "name": "Model One",
                            "enabled": True,
                            "status": "active",
                            "type": "chat",
                        }
                    ],
                },
            )
            return
        parts = [p for p in path.split("/") if p]
        if len(parts) >= 3 and parts[0] == "api" and parts[1] == "session":
            session = self.state["sessions"].get(parts[2])
            if not session:
                self._json(404, {"error": {"message": "no session"}})
                return
            if len(parts) == 4 and parts[3] == "permission":
                if session["pending"]:
                    self._json(
                        200,
                        {
                            "data": [
                                {
                                    "id": "perm-1",
                                    "sessionID": parts[2],
                                    "action": "shell",
                                    "resources": ["echo hi"],
                                }
                            ]
                        },
                    )
                else:
                    self._json(200, {"data": []})
                return
            if len(parts) == 4 and parts[3] == "message":
                if self.state["mode"] == "failed":
                    data = [
                        {
                            "type": "assistant",
                            "time": {"created": 2},
                            "content": [],
                            "error": {"type": "provider", "message": "provider model unavailable"},
                            "finish": "error",
                        }
                    ]
                else:
                    data = [
                        {"type": "user", "time": {"created": 1}, "text": "question"},
                        {
                            "type": "assistant",
                            "time": {"created": 2},
                            "content": [{"type": "text", "text": "opencode answer"}],
                        },
                    ]
                self._json(200, {"data": data, "cursor": {}})
                return
            if len(parts) == 3:
                self._json(
                    200,
                    {
                        "data": {
                            "id": parts[2],
                            "outcome": "failed" if self.state["mode"] == "failed" else None,
                            "time": {"busy": 2 if session["pending"] else 1, "idle": 1 if session["pending"] else 2},
                        }
                    },
                )
                return
        self._json(404, {"error": {"message": "not found"}})

    def do_POST(self):  # noqa: N802
        path = urllib.parse.urlparse(self.path).path
        parts = [p for p in path.split("/") if p]
        if path == "/api/session":
            body = self._body()
            session_id = f"ses-{self.state['next_id']}"
            self.state["next_id"] += 1
            self.state["sessions"][session_id] = {
                "pending": False,
                "replied": False,
                "model": body.get("model"),
            }
            self._json(200, {"data": {"id": session_id}})
            return
        if len(parts) >= 4 and parts[0] == "api" and parts[1] == "session":
            session = self.state["sessions"].get(parts[2])
            if not session:
                self._json(404, {"error": {"message": "no session"}})
                return
            if len(parts) == 4 and parts[3] == "prompt":
                if self.state["mode"] == "permission":
                    session["pending"] = True
                self._json(200, {"data": {"id": "msg-1"}})
                return
            if len(parts) == 4 and parts[3] == "interrupt":
                self._json(200, {"data": {"interrupted": True}})
                return
            if len(parts) == 6 and parts[3] == "permission" and parts[5] == "reply":
                body = self._body()
                if body.get("decision") not in ("once", "always", "reject"):
                    self._json(400, {"error": {"message": "decision required"}})
                    return
                session["pending"] = False
                session["replied"] = True
                self.state["replied"] = True
                self.send_response(204)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
        self._json(404, {"error": {"message": "not found"}})

    def do_DELETE(self):  # noqa: N802
        path = urllib.parse.urlparse(self.path).path
        parts = [p for p in path.split("/") if p]
        if len(parts) == 3 and parts[0] == "api" and parts[1] == "session":
            self.state["sessions"].pop(parts[2], None)
            self.send_response(204)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        self._json(404, {"error": {"message": "not found"}})


class _FakeOpenCode(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        self.state = {"mode": "ok", "sessions": {}, "next_id": 1}
        super().__init__(("127.0.0.1", 0), _FakeOpenCodeHandler)


class OpenCodeProxyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.opencode = _FakeOpenCode()
        cls.opencode_thread = threading.Thread(target=cls.opencode.serve_forever, daemon=True)
        cls.opencode_thread.start()
        config = proxy.Config(
            upstream_url="",
            backend="opencode",
            opencode_url=f"http://127.0.0.1:{cls.opencode.server_address[1]}",
            opencode_agent="ereader",
            opencode_directory="/tmp",
            token="device-token",
            job_ttl=60,
            max_jobs=8,
            opencode_timeout=10,
        )
        cls.server = proxy.create_server(config)
        cls.base = f"http://127.0.0.1:{cls.server.server_address[1]}"
        cls.server_thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.server_thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.opencode.shutdown()
        cls.opencode.server_close()

    def setUp(self):
        self.opencode.state.update({"mode": "ok", "sessions": {}, "next_id": 1, "replied": False})

    def _ask(self, auto_accept=False, task=True):
        status, body = _request(
            "POST",
            f"{self.base}/v1/ask",
            "device-token",
            {
                "model": "open/m1",
                "auto_accept": auto_accept,
                "task": task,
                "messages": [{"role": "user", "content": "질문"}],
            },
        )
        self.assertEqual(status, 202)
        return json.loads(body)["job"]

    def _wait(self, job, until_permission=False):
        for _ in range(150):
            status, body = _request("GET", f"{self.base}/v1/jobs/{job}", "device-token")
            self.assertEqual(status, 200)
            doc = json.loads(body)
            if until_permission and "permission" in doc:
                return doc
            if doc["status"] != "pending":
                return doc
            time.sleep(0.02)
        self.fail("job did not finish")

    def test_models_are_listed(self):
        status, body = _request("GET", f"{self.base}/v1/models", "device-token")
        self.assertEqual(status, 200)
        models = json.loads(body)["models"]
        self.assertEqual(models[0]["id"], "open/m1")

    def test_ask_uses_opencode_and_returns_text(self):
        job = self._ask(auto_accept=True)
        doc = self._wait(job)
        self.assertEqual(doc["status"], "ready", doc.get("message"))
        status, body = _request("GET", f"{self.base}/v1/jobs/{job}/chunk?offset=0&len=4096", "device-token")
        self.assertEqual(status, 200)
        self.assertEqual(body.decode(), "opencode answer")

    def test_permission_is_surfaced_and_replied(self):
        self.opencode.state["mode"] = "permission"
        job = self._ask(auto_accept=False)
        doc = self._wait(job, until_permission=True)
        self.assertEqual(doc["permission"]["id"], "perm-1")
        self.assertEqual(doc["permission"]["action"], "shell")
        status, _ = _request(
            "POST",
            f"{self.base}/v1/jobs/{job}/permission",
            "device-token",
            {"requestId": "perm-1", "decision": "once"},
        )
        self.assertEqual(status, 204)
        doc = self._wait(job)
        self.assertEqual(doc["status"], "ready")

    def test_session_failure_detail_is_surfaced(self):
        self.opencode.state["mode"] = "failed"
        job = self._ask(auto_accept=True)
        doc = self._wait(job)
        self.assertEqual(doc["status"], "error")
        self.assertIn("provider model unavailable", doc["message"])

    def test_normal_chat_does_not_wait_for_permission(self):
        self.opencode.state["mode"] = "permission"
        job = self._ask(auto_accept=False, task=False)
        doc = self._wait(job)
        self.assertEqual(doc["status"], "error")
        self.assertIn("approval", doc["message"].lower())

    def test_auto_accept_replies_without_surfacing(self):
        self.opencode.state["mode"] = "permission"
        job = self._ask(auto_accept=True)
        doc = self._wait(job)
        self.assertEqual(doc["status"], "ready", doc.get("message"))
        self.assertTrue(self.opencode.state["replied"])
