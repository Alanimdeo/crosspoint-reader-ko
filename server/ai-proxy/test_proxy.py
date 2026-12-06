from __future__ import annotations

import json
import threading
import time
import unittest
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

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
