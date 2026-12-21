# CrossPoint AI proxy

A small backend proxy for the fork's **Ask AI** feature, running on a home
server or in Termux on the hotspot phone. The e-reader sends a request, the
proxy runs either an OpenAI-compatible endpoint or a local **OpenCode** agent,
stores the answer, and the device downloads it in chunks. The provider key stays
on the proxy host and the C3 never holds the whole answer in one RAM string.

The OpenCode backend adds web search and short shell/code execution. It is the
recommended mode for the remote-task workflow.

## Quick start (OpenAI-compatible)

```sh
cd server/ai-proxy
AI_BACKEND=openai \
AI_UPSTREAM_URL="https://api.example.com/v1/chat/completions" \
AI_UPSTREAM_KEY="provider-key" \
AI_MODEL="deepseek-v4.1-flash" \
AI_PROXY_TOKEN="a-long-random-device-token" \
AI_PORT=8080 \
python3 proxy.py
```

`AI_UPSTREAM_URL` may be either the full POST endpoint or a base ending in
`/v1`; the proxy appends `/chat/completions` to the base. For example,
`https://opencode.ai/inference/go/openai/v1` becomes
`https://opencode.ai/inference/go/openai/v1/chat/completions`.

No third-party packages are needed (Python 3.10+). Bind it to the WireGuard
address or a trusted LAN; do not expose it to the public internet without a TLS
reverse proxy and a strong token.

Keep the provider key out of git: copy `start.sh.example` to `start.sh`, fill
it in, and `chmod 600 start.sh`. `start.sh` and `.env` are git-ignored.

## OpenCode agent backend

Use this when the e-reader should ask an agent on the phone, with web search and
short code execution, rather than call a provider directly.

### 1. Install the e-reader agent

Copy the example agent to OpenCode's global agent directory and create its
working directory:

```sh
mkdir -p ~/.config/opencode/agents ~/ereader-agent
cp server/ai-proxy/ereader-agent.md ~/.config/opencode/agents/ereader.md
```

The agent answers in the user's language, uses `websearch`/`webfetch`, asks
before shell commands, and denies edits. Edit the Markdown file if you want
different permissions. The `ereader` ID must match `OPENCODE_AGENT`.

### 2. Start OpenCode

Start OpenCode before the proxy. The proxy reads the local service URL and
Basic-auth password from `~/.local/state/opencode/service.json` (the password is
used with the fixed user `opencode`). If discovery fails, set `OPENCODE_URL` and
`OPENCODE_PASSWORD` explicitly. The provider key stays in OpenCode; do not put
it in this proxy.

### 3. Start the proxy

```sh
cd server/ai-proxy
AI_BACKEND=opencode \
OPENCODE_AGENT=ereader \
OPENCODE_DIRECTORY="$HOME/ereader-agent" \
OPENCODE_TIMEOUT=1800 \
OPENCODE_PERMISSION_TIMEOUT=3600 \
AI_PROXY_TOKEN="a-long-random-device-token" \
AI_AUTO_ACCEPT=0 \
AI_JOB_TTL=86400 \
AI_JOB_STORE="$HOME/.crosspoint-ai/jobs" \
AI_PORT=8080 \
python3 proxy.py
```

`start.sh.example` contains this form and the OpenAI form as comments.

- `OPENCODE_TIMEOUT` bounds one agent run. The example uses 30 minutes; shorten
  it if you want faster failures.
- `OPENCODE_PERMISSION_TIMEOUT` bounds how long a task waits for a device
  approval (default 1800 s). It is independent of the agent run budget; keep
  `AI_JOB_TTL` larger than `OPENCODE_PERMISSION_TIMEOUT + OPENCODE_TIMEOUT`.
- `AI_JOB_TTL` keeps finished results available after the e-reader leaves
  (default 3600 s; the example uses 86400 s). Keep it larger than
  `OPENCODE_PERMISSION_TIMEOUT + OPENCODE_TIMEOUT`.
- `OPENCODE_MODELS_LIMIT` caps the model dropdown (default 40).
- `AI_JOB_STORE` persists results across proxy restarts. A job that was still
  pending at restart becomes an error telling the device to resubmit.
- The e-reader always sends its **Auto-accept tool permissions** setting as
  `auto_accept`. The device setting is authoritative; `AI_AUTO_ACCEPT` is only
  the fallback for clients that omit the field. The default is off so tasks can
  show an approval screen.

### Model selection

The browser calls the e-reader's `GET /api/ai/models`, which forwards to the
proxy's `GET /v1/models`; the web settings shows the result as a dropdown. The
value is `provider/model`; an empty value uses the backend default model
(OpenCode's current model, or the OpenAI mode's `AI_MODEL`). The list is kept
only in the page; reload the settings page to refresh it.

## Termux on the hotspot phone

When the proxy runs in Termux on the phone that provides the hotspot:

- Keep `AI_BIND=0.0.0.0` (the default) and `AI_PORT=8080`.
- Leave the device **Backend URL** empty. The firmware uses the IPv4 DHCP
  gateway (port 8080), which is the phone's hotspot address, so a new hotspot
  subnet needs no edit. This is not yet hardware-verified across hotspot
  restarts; an IPv6-only or gateway-less network needs an explicit URL.
- If you change the port, enter the full URL on the device, for example
  `http://192.168.43.1:9000`; you must update it when the subnet changes.
- Start OpenCode before the proxy so the service file has the current URL and
  password. If OpenCode restarts, restart the proxy (or set the env values).
- If Android suspends Termux when the screen is off, exempt Termux from battery
  optimization and run `termux-wake-lock` (or use the notification action).

## Device settings

In the device web settings, **AI** group:

- **Backend URL** — this proxy's base, e.g. `http://home-server:8080`
  (or `.../v1`; both are accepted). Leave it empty to use
  `http://<Wi-Fi gateway>:8080`; this is the recommended setting when the
  proxy runs on the hotspot phone.
- **Model** — a dropdown fetched from the proxy; `Default` uses the backend
  default (OpenCode's current model, or the OpenAI mode's `AI_MODEL`).
- **Auto-accept tool permissions** — when on, the proxy approves OpenCode
  `ask` requests without a device prompt. When off, a **task** shows an
  approval screen (Confirm = approve, Back = reject); a normal conversation
  fails fast and asks you to use a task or enable Auto-accept.
- **Backend token** — the same value as `AI_PROXY_TOKEN`.
- **Extra headers** — optional headers for a reverse proxy in front of this
  proxy; standard headers are reserved.

An empty **Backend URL** resolves the gateway after Wi-Fi connects. The
automatic path assumes port 8080 and a proxy bound to `0.0.0.0`; otherwise set
the full URL. The provider key stays on the proxy host. When the proxy is a
remote home server, WireGuard on the phone's hotspot path protects the
device-to-server leg; when it runs in Termux on the hotspot phone, that leg is
local. The firmware does not run a VPN.

## Tasks on the e-reader

Ask AI's entry screen has **New task** above the conversation list. A task is
submitted immediately and the e-reader returns to the list; the proxy/OpenCode
keeps working while the device sleeps. The task row shows the last known status
(`Running`, `Needs approval`, `Done`, `Failed`). Open it and press **Check status**
to fetch the latest state or download the result. **Back** leaves without
cancelling; the result remains on the proxy until `AI_JOB_TTL`.

Short questions use the normal conversation flow and wait for the answer (the
device's job timeout is 180 s). Tool approvals belong to the task flow; a
normal conversation with Auto-accept off reports that a task or Auto-accept is
needed instead of blocking. Use a task for longer or approval-requiring work.

## Protocol

The device's automatic mode uses `http://<Wi-Fi gateway>:8080`. Keep the proxy
defaults (`AI_BIND=0.0.0.0`, `AI_PORT=8080`) or set an explicit **Backend URL**
on the device. The port is pinned on both sides: `LlmProtocol.h` has
`kGatewayBackendPort`, and `proxy.py` has the matching default.

All job endpoints require `Authorization: Bearer <AI_PROXY_TOKEN>` when the token
is configured. The request body is the same OpenAI shape the device builds, with
an optional `auto_accept` boolean.

| Method | Path | Meaning |
| --- | --- | --- |
| `POST` | `/v1/ask` | `{"model","messages":[...],"auto_accept":bool,"task":bool}` → `202 {"job":"..."}`; the backend call starts in the background. `task=true` lets a permission request wait for device approval; `task=false` fails fast instead of blocking. |
| `GET` | `/v1/jobs/<id>` | `{"status":"pending"|"ready"|"error","bytes":N,"message":"...","permission":{...}}` |
| `POST` | `/v1/jobs/<id>/permission` | `{"requestId":"...","decision":"once"|"reject"}`; approve/reject an OpenCode tool request |
| `GET` | `/v1/jobs/<id>/chunk?offset=0&len=4096` | `application/octet-stream` bytes; 409 if not ready; 416 if out of range |
| `DELETE` | `/v1/jobs/<id>` | Drop the stored answer and interrupt the agent |
| `GET` | `/v1/models` | `{"models":[{"id","name","provider"}]}`; used by the web settings |
| `GET` | `/health` | Liveness; no auth |

The device polls the status, downloads `bytes` in 4 KB chunks into
`/.crosspoint/ai_answer.tmp`, appends the transcript, and deletes the job. The
proxy also expires jobs after `AI_JOB_TTL` seconds and keeps at most
`AI_MAX_JOBS`.

## Security and limits

- Set `AI_PROXY_TOKEN` before binding beyond localhost. Without it the proxy is
  open to anyone who can reach the port and will spend your provider quota.
- OpenCode's `shell` permission runs with the Termux user's filesystem and
  network authority. The example agent asks first, and auto-accept is off by
  default. A web page fetched by the agent can contain prompt injection; use a
  dedicated OpenCode config/container and a narrow shell allowlist if you turn
  auto-accept on. Never put unrelated secrets in that environment.
- The proxy never logs request headers, questions, answers, or the OpenCode
  password. It logs the peer address on connect and the HTTP request line only.
- Answers are held in memory and, when `AI_JOB_STORE` is set, on disk for
  `AI_JOB_TTL`. A restart marks running jobs failed; completed results survive.
- `AI_MAX_ANSWER_BYTES` defaults to 256 KB. Longer answers are cut on a UTF-8
  boundary and end with `…`.
- The OpenCode session API used here is experimental. The adapter was checked
  against OpenCode 2.4.5 (including Basic auth, model list, shell approval, and
  a real web search); pin 2.4.x and re-run the proxy tests after upgrading.
- This is not a general-purpose relay: it only exposes the routes above and does
  not accept arbitrary upstream URLs from the device.

## Troubleshooting

- **Device says it cannot connect and the proxy logs nothing.** The TCP
  connection never arrived. Check `ss -ltnp | grep 8080` on the server, use the
  server's LAN IP (not `localhost` or a `.local` name), confirm the device is on
  the same network, and allow port 8080 through the firewall. Docker/WSL users
  must publish the port on the host's LAN interface, not only loopback.
- **OpenCode returns 401.** The proxy is using a stale service password. Start
  OpenCode, then restart the proxy; or set `OPENCODE_URL` and
  `OPENCODE_PASSWORD` from `~/.local/state/opencode/service.json`.
- **`OpenCode returned no model list`.** Check that OpenCode is running and a
  provider is connected. Web search also needs an OpenCode search provider
  (Exa, Tavily, Firecrawl, Parallel, TinyFish, or Claude Agent). The e-reader
  keeps the text field if the list fails.
- **`agent not found` / session creation fails.** Copy `ereader-agent.md` to
  `~/.config/opencode/agents/ereader.md` and confirm `OPENCODE_AGENT=ereader`.
- **A task stays at `Needs approval`.** Approve it on the e-reader (open the
  task, press Check status, then Confirm/Back), or enable **Auto-accept tool
  permissions**. The proxy waits `OPENCODE_PERMISSION_TIMEOUT`.
- **A normal question says tool approval is required.** Use **New task** for
  the approval flow, or enable **Auto-accept tool permissions**.
- **`OpenCode session failed`.** The proxy now includes the newest assistant
  error (and logs `[proxy] OpenCode job error: ...`). Check that the `ereader`
  agent is installed on the phone, the selected model is available and
  tool-capable, and the provider credential in OpenCode is connected. Run
  `opencode run --agent ereader "Reply with exactly: ok"` on the phone to
  reproduce the provider error directly.
- **A task is `Running` with an error detail after a chunk network error.**
  The proxy still has the ready answer; open the task and press Check status
  again. A transport error keeps the previous status; only an SD-write,
  missing, or terminal job is persisted as failed.
- **The proxy exits at startup.** The OpenAI backend requires
  `AI_UPSTREAM_URL`. The OpenCode backend starts with a default/local URL; a
  down OpenCode service shows up later as `/v1/models` or job errors. Check the
  terminal/journal; environment variables in a `.env` file are not read
  automatically.
- **`upstream HTTP 404` (OpenAI mode).** Set `AI_UPSTREAM_URL` to the base
  ending in `/v1` (the proxy appends `/chat/completions`) or to the full
  `.../chat/completions` URL.

## Tests

```sh
cd server/ai-proxy
python3 -m unittest -v
```

The tests start a fake OpenAI upstream and a fake OpenCode server on ephemeral
ports; they need no network access or provider quota.
