"""Minimal client for the OpenCode v2 HTTP API.

The proxy owns one OpenCode session per Ask AI job.  It prompts the agent,
polls the session until it is idle, and extracts the final assistant text.
Permission requests are surfaced to the device unless auto-accept is enabled.
"""

from __future__ import annotations

import base64
import json
import urllib.error
import urllib.parse
import urllib.request
from dataclasses import dataclass
from typing import Any, Callable


class OpenCodeError(RuntimeError):
    pass


@dataclass(frozen=True)
class OpenCodeModel:
    id: str
    name: str
    provider: str


class OpenCodeClient:
    """Small stdlib-only client; no third-party dependencies."""

    def __init__(
        self, base_url: str, password: str = "", username: str = "opencode", timeout: int = 30
    ) -> None:
        self.base_url = base_url.strip().rstrip("/")
        if not self.base_url:
            raise ValueError("OPENCODE_URL is required")
        self.username = username.strip() or "opencode"
        self.password = password.strip()
        self.timeout = max(1, timeout)

    def _request(
        self,
        method: str,
        path: str,
        payload: dict[str, Any] | None = None,
        timeout: int | None = None,
        max_bytes: int = 2 * 1024 * 1024,
    ) -> Any:
        body = json.dumps(payload).encode("utf-8") if payload is not None else None
        headers = {
            "Accept": "application/json",
            "User-Agent": "crosspoint-ai-proxy",
        }
        if body is not None:
            headers["Content-Type"] = "application/json"
        if self.password:
            # The local OpenCode service uses HTTP Basic with the password in
            # ~/.local/state/opencode/service.json and the fixed user "opencode".
            token = base64.b64encode(f"{self.username}:{self.password}".encode()).decode("ascii")
            headers["Authorization"] = f"Basic {token}"
        request = urllib.request.Request(self.base_url + path, data=body, headers=headers, method=method)
        try:
            with urllib.request.urlopen(request, timeout=timeout or self.timeout) as response:
                raw = response.read(max_bytes)
                if not raw:
                    return None
                return json.loads(raw)
        except urllib.error.HTTPError as exc:
            message = f"OpenCode HTTP {exc.code}"
            try:
                doc = json.loads(exc.read(8192))
                err = doc.get("error") if isinstance(doc, dict) else None
                if isinstance(err, dict):
                    message = str(err.get("message") or err)
                elif err:
                    message = str(err)
            except Exception:
                pass
            raise OpenCodeError(message) from exc
        except (urllib.error.URLError, TimeoutError, json.JSONDecodeError) as exc:
            raise OpenCodeError(str(exc) or exc.__class__.__name__) from exc

    @staticmethod
    def _quote(value: str) -> str:
        return urllib.parse.quote(value, safe="")

    def models(self, limit: int = 40, location: str = "") -> list[OpenCodeModel]:
        path = "/api/model?types=chat"
        if location:
            path += "&location=" + urllib.parse.quote(location, safe="")
        doc = self._request("GET", path)
        data = doc.get("data") if isinstance(doc, dict) else None
        if not isinstance(data, list):
            raise OpenCodeError("OpenCode returned no model list")
        seen: set[str] = set()
        result: list[OpenCodeModel] = []
        for item in data:
            if not isinstance(item, dict) or not item.get("enabled", True):
                continue
            if item.get("status") == "deprecated":
                continue
            capabilities = item.get("capabilities")
            if isinstance(capabilities, dict) and capabilities.get("tools") is False:
                continue
            provider = str(item.get("providerID") or "")
            model_id = str(item.get("modelID") or item.get("id") or "")
            if not provider or not model_id:
                continue
            public_id = f"{provider}/{model_id}"
            if public_id in seen:
                continue
            seen.add(public_id)
            name = str(item.get("name") or model_id)
            if len(public_id) > 96:
                continue
            if len(name) > 96:
                name = name.encode("utf-8")[:96].decode("utf-8", "ignore")
            result.append(OpenCodeModel(public_id, name, provider))
        result.sort(key=lambda model: (model.name.lower(), model.id))
        return result[: max(1, limit)]

    def create_session(self, title: str, model: str, agent: str, directory: str) -> str:
        payload: dict[str, Any] = {"title": title, "agent": agent}
        if directory:
            payload["location"] = {"directory": directory}
        if model:
            provider, _, model_id = model.partition("/")
            if not provider or not model_id:
                raise OpenCodeError("model must be provider/model")
            payload["model"] = {"providerID": provider, "id": model_id}
        doc = self._request("POST", "/api/session", payload)
        session = doc.get("data", {}).get("id") if isinstance(doc, dict) else None
        if not isinstance(session, str) or not session:
            raise OpenCodeError("OpenCode did not return a session")
        return session

    def prompt(self, session: str, text: str) -> None:
        self._request("POST", f"/api/session/{self._quote(session)}/prompt", {"text": text})

    def session(self, session: str) -> dict[str, Any]:
        doc = self._request("GET", f"/api/session/{self._quote(session)}")
        data = doc.get("data") if isinstance(doc, dict) else None
        if not isinstance(data, dict):
            raise OpenCodeError("OpenCode returned no session")
        return data

    def active_sessions(self) -> set[str]:
        doc = self._request("GET", "/api/session/active")
        data = doc.get("data") if isinstance(doc, dict) else None
        return set(data.keys()) if isinstance(data, dict) else set()

    def permissions(self, session: str) -> list[dict[str, Any]]:
        doc = self._request("GET", f"/api/session/{self._quote(session)}/permission")
        data = doc.get("data") if isinstance(doc, dict) else None
        if not isinstance(data, list):
            return []
        return [item for item in data if isinstance(item, dict)]

    def reply_permission(self, session: str, request_id: str, decision: str) -> None:
        self._request(
            "POST",
            f"/api/session/{self._quote(session)}/permission/{self._quote(request_id)}/reply",
            {"decision": decision},
        )

    def messages(self, session: str) -> list[dict[str, Any]]:
        doc = self._request(
            "GET",
            f"/api/session/{self._quote(session)}/message?limit=40&order=desc",
            max_bytes=4 * 1024 * 1024,
        )
        data = doc.get("data") if isinstance(doc, dict) else None
        if not isinstance(data, list):
            raise OpenCodeError("OpenCode returned no messages")
        return [item for item in data if isinstance(item, dict)]

    def interrupt(self, session: str) -> None:
        try:
            self._request("POST", f"/api/session/{self._quote(session)}/interrupt")
        except OpenCodeError:
            pass

    def delete_session(self, session: str) -> None:
        try:
            self._request("DELETE", f"/api/session/{self._quote(session)}")
        except OpenCodeError:
            pass


def newest_assistant(messages: list[dict[str, Any]]) -> dict[str, Any] | None:
    best: dict[str, Any] | None = None
    best_created = -1.0
    for message in messages:
        if message.get("type") != "assistant":
            continue
        created = message.get("time", {}).get("created", 0) if isinstance(message.get("time"), dict) else 0
        try:
            created_value = float(created)
        except (TypeError, ValueError):
            created_value = 0.0
        if best is None or created_value >= best_created:
            best = message
            best_created = created_value
    return best


def assistant_error_text(messages: list[dict[str, Any]]) -> str:
    """Readable provider/assistant error from the newest assistant message."""
    message = newest_assistant(messages)
    if message is None:
        return ""
    error = message.get("error")
    if isinstance(error, dict):
        text = str(error.get("message") or error.get("type") or "assistant error")
        status = error.get("status")
        if status:
            text += f" (HTTP {status})"
        return text
    if error:
        return str(error)
    if message.get("finish") == "error":
        return "assistant error"
    return ""


def extract_final_text(messages: list[dict[str, Any]]) -> str:
    """Return text from the newest assistant message only.

    Falling back to an older assistant message would report an interim
    "I'll search..." line as the final answer when the newest message is a
    tool call or an error.
    """
    message = newest_assistant(messages)
    if message is None:
        return ""
    parts = message.get("content")
    if not isinstance(parts, list):
        return ""
    texts = []
    for part in parts:
        if isinstance(part, dict) and part.get("type") == "text" and isinstance(part.get("text"), str):
            texts.append(part["text"])
    return "\n".join(texts).strip()


def run_session(
    client: OpenCodeClient,
    *,
    prompt: str,
    model: str,
    agent: str,
    directory: str,
    auto_accept: bool,
    timeout: int,
    should_stop: Callable[[], bool],
    on_permission: Callable[[dict[str, Any]], str],
) -> str:
    """Run one prompt to completion and return the final assistant text.

    ``on_permission`` returns ``once`` or ``reject`` and is called only when
    auto-accept is off.  It must block until the device decides.
    """
    import time

    session = client.create_session(prompt[:120], model, agent, directory)
    try:
        client.prompt(session, prompt)
        deadline = time.monotonic() + max(1, timeout)
        started = time.monotonic()
        run_started = False
        inactive_since: float | None = None
        while True:
            if should_stop():
                client.interrupt(session)
                raise OpenCodeError("cancelled")
            if time.monotonic() > deadline:
                client.interrupt(session)
                raise OpenCodeError("OpenCode task timed out")

            pending = client.permissions(session)
            if pending:
                request = pending[0]
                request_id = str(request.get("id") or "")
                if not request_id:
                    raise OpenCodeError("OpenCode returned a permission request without an id")
                if auto_accept:
                    decision = "once"
                else:
                    wait_start = time.monotonic()
                    decision = on_permission(request)
                    # Human approval time is not part of the agent's run budget.
                    deadline += time.monotonic() - wait_start
                if decision not in ("once", "always", "reject"):
                    decision = "reject"
                client.reply_permission(session, request_id, decision)
                inactive_since = None
                continue

            info = client.session(session)
            outcome = info.get("outcome")
            if outcome in ("failed", "interrupted"):
                detail = ""
                try:
                    detail = assistant_error_text(client.messages(session))
                except OpenCodeError:
                    pass
                suffix = f": {detail}" if detail else ""
                raise OpenCodeError(f"OpenCode session {outcome}{suffix}")
            if outcome == "succeeded":
                break
            info_time = info.get("time", {}) if isinstance(info.get("time"), dict) else {}
            has_busy = "busy" in info_time
            has_idle = "idle" in info_time
            if has_busy or has_idle:
                run_started = True
            if has_busy and has_idle:
                try:
                    busy_value = float(info_time.get("busy", 0))
                    idle_value = float(info_time.get("idle", 0))
                except (TypeError, ValueError):
                    busy_value = idle_value = 0.0
                if idle_value >= busy_value:
                    break
                # The run is still busy. Do not use the experimental active
                # map to declare it finished during a long tool step.
                inactive_since = None
                time.sleep(0.4)
                continue
            if has_busy and not has_idle:
                # Busy without a published idle boundary means the agent is
                # still running (or has not settled yet); wait for the next
                # status/outcome instead of guessing from the active map.
                inactive_since = None
                time.sleep(0.4)
                continue

            active: bool | None = None
            try:
                active = session in client.active_sessions()
            except OpenCodeError:
                # The active map is experimental; a transient error must not
                # turn a running job into a failed one.
                active = None
            if active is True:
                run_started = True
                inactive_since = None
            elif active is False and run_started:
                now = time.monotonic()
                if inactive_since is None:
                    inactive_since = now
                elif now - inactive_since >= 0.6:
                    break
            else:
                inactive_since = None
            if not run_started and time.monotonic() - started >= 2.0:
                # A very fast run can finish before the first status poll and
                # may not publish a busy/idle window; an assistant message is
                # evidence that it ran. A queued session has none.
                if newest_assistant(client.messages(session)) is not None:
                    run_started = True
            # A queued session is neither active nor has a busy/idle window;
            # keep waiting for the server to admit it instead of treating that
            # as a completed empty answer.
            time.sleep(0.4)

        messages = client.messages(session)
        latest = newest_assistant(messages)
        if latest is not None:
            err = latest.get("error")
            if err:
                message = err.get("message") if isinstance(err, dict) else str(err)
                raise OpenCodeError(str(message or "OpenCode assistant error"))
            if latest.get("finish") == "error":
                raise OpenCodeError("OpenCode assistant error")
        text = extract_final_text(messages)
        if not text:
            raise OpenCodeError("OpenCode returned no final text")
        return text
    finally:
        client.delete_session(session)
