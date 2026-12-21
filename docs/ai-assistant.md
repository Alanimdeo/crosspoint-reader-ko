# AI Assistant (fork-only)

Ask AI sends a question through a small **home-server or hotspot-phone proxy**,
then downloads the stored answer in 4 KB chunks and shows it in a chat view on
the device. The proxy can use either an OpenAI-compatible endpoint or a local
**OpenCode agent** with web search and short shell/code execution. The provider
key stays on the proxy host; the C3 never holds the full answer in one RAM
string, though the SD transcript does contain it.

The feature is part of the Korean fork; upstream CrossPoint's `SCOPE.md` closes
new external network connectors.

## 1. Run the proxy

See [server/ai-proxy/README.md](../server/ai-proxy/README.md) for the full
contract, including OpenCode setup, authentication, model selection, tasks, and
troubleshooting. The short version:

```sh
cd server/ai-proxy
AI_UPSTREAM_URL="https://openrouter.ai/api/v1/chat/completions" \
AI_UPSTREAM_KEY="provider-key" \
AI_UPSTREAM_HEADERS='{"x-opencode-session":"..."}' \
AI_MODEL="deepseek-v4.1-flash" \
AI_PROXY_TOKEN="a-long-random-device-token" \
AI_PORT=8080 \
python3 proxy.py
```

The OpenCode mode is different: OpenCode owns the provider key and tools, and
the proxy talks to its local HTTP API. Install the example agent, start
OpenCode, then start the proxy:

```sh
mkdir -p ~/.config/opencode/agents ~/ereader-agent
cp server/ai-proxy/ereader-agent.md ~/.config/opencode/agents/ereader.md
cd server/ai-proxy
AI_BACKEND=opencode \
OPENCODE_AGENT=ereader \
OPENCODE_DIRECTORY="$HOME/ereader-agent" \
OPENCODE_TIMEOUT=1800 \
AI_PROXY_TOKEN="a-long-random-device-token" \
AI_AUTO_ACCEPT=0 \
AI_JOB_TTL=86400 \
AI_JOB_STORE="$HOME/.crosspoint-ai/jobs" \
AI_PORT=8080 \
python3 proxy.py
```

- The real provider key and provider-specific headers stay in OpenCode (or on
  an OpenAI-mode proxy host).
- `AI_PROXY_TOKEN` is the token the device sends; restart the proxy with a new
  value and update the device token to rotate it.
- Bind the proxy to WireGuard or a trusted LAN. Do not expose it to the public
  internet without a TLS reverse proxy.
- The proxy serves `/v1/ask`, `/v1/jobs/<id>`, `/v1/jobs/<id>/chunk`,
  `/v1/jobs/<id>/permission`, `/v1/models`, and `DELETE`.
- `AI_JOB_STORE` persists finished results on the proxy host; a job that was
  still running when the proxy restarted becomes a failed task.

## 2. Configure the device

Open the device web settings page (`File Transfer` → Join a Network) and find
the **AI** group:

| Setting | Meaning |
| --- | --- |
| Backend URL | Proxy base, e.g. `http://home-server:8080` or `.../v1`. Leave empty to use `http://<Wi-Fi gateway>:8080`. |
| Model | A dropdown fetched from the proxy; **Default** uses the backend default (OpenCode's current model, or the OpenAI mode's `AI_MODEL`). |
| Auto-accept tool permissions | When on, the proxy approves OpenCode `ask` requests without a device prompt; the device setting is sent with each request and overrides `AI_AUTO_ACCEPT`. |
| Backend token | The same value as `AI_PROXY_TOKEN` |
| Extra header 1/2 | Optional headers for a reverse proxy in front of the AI proxy; standard headers are reserved |

An empty **Backend URL** is resolved after the device connects, so a phone
hotspot can change its subnet on every start without a settings edit. This
automatic mode uses the IPv4 DHCP gateway and port 8080; it is not yet
hardware-verified across hotspot restarts. Enter the full URL for another port,
an IPv6-only network, or when the proxy is not on the gateway host. The proxy
must bind `0.0.0.0` so the hotspot interface is reachable.

Automatic mode trusts the current network's gateway: the backend token, question,
and any configured extra headers go to whatever host the DHCP server advertises.
Use an explicit URL on a home, hotel, or guest LAN you do not control.

The browser calls the e-reader's `GET /api/ai/models`, which forwards to the
proxy's `GET /v1/models`. If the proxy is down or the OpenCode model list is
unavailable, the setting remains a text field with the stored value. The device token and header values are obfuscated with the
device MAC on `/.crosspoint/ai.json`. That prevents casual reading, not a
determined attacker.

## 3. Ask or submit a task

1. **Home → Tools → Ask AI** (or Settings → Connectivity → Ask AI).
2. Choose **New conversation**, **Continue conversation**, **New task**, or a
   recent conversation. **New task** submits work and returns immediately;
   conversations use the normal chat flow.
3. Type the question/task. Korean input is available from the normal keyboard
   layout list: enable **Korean** under Settings → System → Keyboard layouts.
   The Korean layer starts with 2-beolsik and has a **한/영** key; the globe key
   reaches other enabled layouts. It works on Text and Password fields, not
   URLs; password fields start in English and 한/영 switches to Korean. A paired
   BLE keyboard types the same question into this field; set **Settings →
   Connectivity → Bluetooth Devices → Bluetooth Keyboard** to **AI and notes** to
   start the radio only here. See [Bluetooth keyboard](bluetooth-input.md).
4. **New conversation** starts a proxy job, polls until it is ready, downloads
   the answer in chunks to `/.crosspoint/ai_answer.tmp`, appends the transcript,
   and shows the latest exchange. Press **OK** to ask another question without
   leaving the chat; Back returns to the picker.
5. **New task** stores the task and returns to the picker. The task row shows
   `Running`, `Needs approval`, `Done`, or `Failed`. Open it and press **Check
   status** to fetch the latest state or download the result. Back leaves
   without cancelling; the proxy job continues until it finishes or expires.

When a **task** reports a tool permission request, the device shows the action
and resource. **Confirm** approves it once; **Back** rejects it. Open the task
and press **Check status** to see a pending request; the main loop keeps
running, so auto-sleep and the power button still work. When Auto-accept is on,
the proxy approves requests itself and no screen appears. A normal conversation
with Auto-accept off fails fast with "Tool approval needs New task or
Auto-accept" instead of blocking the e-reader; use a task for approvals.

The first normal turn creates two files:

- `/ai/ai-0001 <first question>.txt` — the readable transcript archive. The chat
  view reads up to the last two turns when they fit in its 16 KB preview,
  otherwise the latest turn; it is filtered out of Home recents and the Library.
- `/.crosspoint/ai/ai-0001.ctx.jsonl` — the bounded context sent with the next
  question (last two turns, answers truncated to 2 KB).

A task also creates `/ai/ai-0001 <task>.txt` (empty until the result arrives)
and `/ai/ai-0001.task.json` with the job ID, status, and question. The sidecar
lives beside the transcript, so clearing the `/.crosspoint/ai` cache does not
lose the task link.

The picker lists **New conversation**, **Continue conversation** (the last
selected TXT), **New task**, then the remaining `/ai/ai-*.txt` transcripts
newest first. Selecting a history row makes it the current conversation. A task row
shows its last known status; opening it refreshes it on request.

Rename or delete the TXT/JSONL/task files inside `/ai` and
`/.crosspoint/ai` to archive a conversation. The whole `/ai` directory is
treated as AI-owned and is excluded from Home recents and the Library; moving a
TXT outside it makes it an ordinary book. **New conversation** uses the next
available index (`ai-0002` while `ai-0001` remains). The tail of the context
file is repaired on resume if a power loss cut a line.

## Limits

- Normal conversations: 15 s connect, 15 s status/control reads, 120 s per
  chunk read, 180 s job wait. Back/Home cancels and deletes the job.
- Tasks: the e-reader does not wait for the initial job. The proxy keeps the
  job until `AI_JOB_TTL` (default 3600 s); the agent run is bounded by
  `OPENCODE_TIMEOUT`, and a pending approval by `OPENCODE_PERMISSION_TIMEOUT`.
  The result download has its own 180 s cap and can be retried with Check
  status. A task that outlives the proxy job TTL is reported as failed; a task
  that was running when the proxy restarted is also failed. A terminal Failed
  task cannot be resumed; start a new task or delete the empty TXT. A chunk
  network interruption keeps the task Running so Check status can retry.
- The proxy caps each answer at `AI_MAX_ANSWER_BYTES` (default 256 KB); the
  device also guards at 256 KB. Answers are downloaded in 4 KB chunks, so the
  full answer never sits in one RAM string.
- The transcript and context live on the SD card. The request body (system
  prompt + last two turns + question, about 5–7 KB) is in RAM while it is sent;
  the TLS session needs the same heap floor as OPDS (about 40 KB free and a
  20 KB largest block), plus the request body and a 4 KB margin.
- The context keeps the last two turns and truncates each answer to 2 KB; the
  full answer is always in the TXT. The chat view keeps a 16 KB preview of the
  latest turn in RAM and marks a longer answer as partial; the TXT archive has
  the rest.
- AI transcripts are excluded from Home recents even if opened later from the
  file browser.

## Privacy and security

- The question and answer pass through the proxy and are stored on the SD card.
  The proxy keeps the answer in memory/its job store for `AI_JOB_TTL`.
- The provider key and provider headers stay on the proxy host or in OpenCode.
  The device token is a separate credential.
- The device web settings page and HTTP endpoints are plain HTTP on the LAN.
  Configure on a trusted network.
- With an empty **Backend URL**, the backend token, question, and any configured
  extra headers go to the current network's gateway on port 8080. Use an explicit
  URL on networks you do not control.
- OpenCode tools run with the Termux user's authority. Shell/code execution can
  read the OpenCode environment (including provider keys) and phone files. Keep
  Auto-accept off unless you trust the prompt and the sandbox; use a dedicated
  OpenCode config/container and a narrow shell allowlist. Web pages fetched by
  the agent are untrusted input and can contain prompt injection.
- Device-to-proxy HTTPS is encrypted but peer verification is skipped
  (`SecureHttpClient` has no CA bundle in this firmware), the same posture as
  OPDS and plugin traffic. WireGuard on the phone's hotspot path protects a
  `http://` home-server endpoint.
- The OpenCode session API used by the proxy is experimental. The adapter was
  checked against OpenCode 2.4.5 (Basic auth, model list, a real web-search
  answer, and a shell approval round trip); pin 2.4.x and re-run the proxy tests
  after upgrading. Web search needs a search provider configured in OpenCode.

## Troubleshooting

| Symptom | Check |
| --- | --- |
| “The AI backend URL is invalid…” | Correct the **Backend URL**, or clear it to use the Wi-Fi gateway. |
| “Could not determine the Wi-Fi gateway…” | Reconnect to the Wi-Fi/hotspot and confirm it assigns a default gateway, or set an explicit **Backend URL**. |
| `The AI backend rejected the token.` | The device **Backend token** matches `AI_PROXY_TOKEN`. |
| `The AI backend did not answer in time.` | The proxy/upstream is slow; check `AI_UPSTREAM_TIMEOUT`/`OPENCODE_TIMEOUT` and the server. |
| `The AI backend no longer has the answer.` | The proxy restarted or the job TTL expired; resubmit the task. |
| `Could not connect to the AI backend.` | Wi-Fi, WireGuard, the proxy host/port, and the scheme. In automatic mode, confirm the proxy binds `0.0.0.0` on port 8080. |
| `The response was cut off.` | Network/proxy interruption; retry. |
| `Memory error` | Close a book or reboot; the TLS session needs the same heap as OPDS. |
| `Could not write to the SD card.` | Free space, card health, and `/.crosspoint`. |
| A task stays at `Needs approval` | Open it, press **Check status**, then Confirm/Back; or enable **Auto-accept tool permissions**. |
| A normal question says tool approval is required | Use **New task** for the approval flow, or enable Auto-accept. |
| A task shows Running with an error detail after a chunk network error | Open it and press Check status again; the proxy still has the ready answer. Only an SD-write, missing, or terminal job is persisted as Failed. |
| Model list is empty or the field stays text | Check OpenCode is running, its provider/model list is available, and the proxy can reach it. |
| OpenCode returns 401 | Restart OpenCode, then restart the proxy so it re-reads `~/.local/state/opencode/service.json`, or set `OPENCODE_URL`/`OPENCODE_PASSWORD`. |
| `OpenCode session failed` | The proxy now appends the newest assistant error and logs it. Verify the `ereader` agent is installed on the phone, the selected model is available and supports tools, and the OpenCode provider credential is connected. Reproduce with `opencode run --agent ereader "Reply with exactly: ok"` on the phone. |
| Agent/session creation fails | Copy `ereader-agent.md` to `~/.config/opencode/agents/ereader.md` and confirm `OPENCODE_AGENT=ereader`. |
| Provider-specific error text | The upstream's message is shown (truncated); check the provider quota/status and the proxy host. |
