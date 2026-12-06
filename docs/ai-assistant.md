# AI Assistant (fork-only)

Ask AI sends a question through a small **home-server proxy** to an
OpenAI-compatible endpoint, then downloads the stored answer in 4 KB chunks and
shows it in a chat view on the device. The provider key stays on the server; the
C3 never holds the full answer in one RAM string, though the SD transcript does
contain it.

The feature is part of the Korean fork; upstream CrossPoint's `SCOPE.md` closes
new external network connectors.

## 1. Run the proxy

See [server/ai-proxy/README.md](../server/ai-proxy/README.md) for the full
contract. The short version:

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

- The real provider key and provider-specific headers (for example
  `x-opencode-session`) live on the server.
- `AI_UPSTREAM_URL` can be the base ending in `/v1` (for example
  `https://opencode.ai/inference/go/openai/v1`); the proxy appends
  `/chat/completions`. A full `.../chat/completions` URL also works.
- `AI_PROXY_TOKEN` is the token the device sends; restart the proxy with a new
  value and update the device token to rotate it.
- Bind the proxy to WireGuard or a trusted LAN. Do not expose it to the public
  internet without a TLS reverse proxy.
- The proxy stores each answer in memory for `AI_JOB_TTL` seconds and serves
  `/v1/ask`, `/v1/jobs/<id>`, `/v1/jobs/<id>/chunk` and `DELETE`.

## 2. Configure the device

Open the device web settings page (`File Transfer` → Join a Network) and find
the **AI** group:

| Setting | Meaning |
| --- | --- |
| Backend URL | Proxy base, e.g. `http://home-server:8080` or `.../v1` |
| Model | Optional; overrides the proxy's `AI_MODEL` when set |
| Backend token | The same value as `AI_PROXY_TOKEN` |
| Extra header 1/2 | Optional headers for a reverse proxy in front of the AI proxy; standard headers are reserved |

The device token and header values are obfuscated with the device MAC on
`/.crosspoint/ai.json`. That prevents casual reading, not a determined attacker.

## 3. Ask

1. **Home → Ask AI** (or Settings → Connectivity → Ask AI).
2. Choose **New conversation**, **Continue conversation**, or any recent
   conversation listed below them.
3. Type the question. Korean input is available from the normal keyboard layout
   list: enable **Korean** under Settings → System → Keyboard layouts. The Korean
   layer starts with 2-beolsik and has a **한/영** key; the globe key reaches
   other enabled layouts. It works on Text and Password fields, not URLs;
   password fields start in English and 한/영 switches to Korean.
4. The device starts a proxy job, polls until it is ready, downloads the answer
   in chunks to `/.crosspoint/ai_answer.tmp`, appends the transcript, and shows
   the latest exchange in the chat view. Press **OK** to ask another question
   without leaving the chat; Back returns to the conversation picker.

The first turn creates two files:

- `/ai/ai-0001 <first question>.txt` — the readable transcript archive. The chat
  view reads up to the last two turns when they fit in its 16 KB preview,
  otherwise the latest turn; it is filtered out of Home recents and the Library.
- `/.crosspoint/ai/ai-0001.ctx.jsonl` — the bounded context sent with the next
  question (last two turns, answers truncated to 2 KB).

The conversation picker lists **New conversation** first, **Continue conversation**
second (the last selected TXT), then the remaining `/ai/ai-*.txt` transcripts
newest first. Selecting a history row makes it the current conversation.

Rename or delete the TXT/JSONL pair inside `/ai` to archive a conversation. The
whole `/ai` directory is treated as AI-owned and is excluded from Home recents
and the Library; moving a TXT outside it makes it an ordinary book. **New
conversation** uses the next available index (`ai-0002` while `ai-0001` remains).
The tail of the context file is repaired on resume if a power loss cut a line.

## Limits

- One request at a time; 15 s connect, 15 s for status/control reads, 120 s per
  chunk read, 180 s job wait. Back/Home cancels and deletes the job.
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
  The proxy keeps the answer in memory only for `AI_JOB_TTL`.
- The provider key and provider headers stay on the server. The device token is
  a separate credential.
- The device web settings page and HTTP endpoints are plain HTTP on the LAN.
  Configure on a trusted network.
- Device-to-proxy HTTPS is encrypted but peer verification is skipped
  (`SecureHttpClient` has no CA bundle in this firmware), the same posture as
  OPDS and plugin traffic. WireGuard on the phone's hotspot path protects a
  `http://` home-server endpoint.

## Troubleshooting

| Symptom | Check |
| --- | --- |
| “Set the AI backend URL…” | Configure the AI group in the web settings page. |
| `The AI backend rejected the token.` | The device **Backend token** matches `AI_PROXY_TOKEN`. |
| `The AI backend did not answer in time.` | The proxy/upstream is slow; check `AI_UPSTREAM_TIMEOUT` and the server. |
| `The AI backend no longer has the answer.` | The proxy restarted or the job TTL expired; retry. |
| `Could not connect to the AI backend.` | Wi-Fi, WireGuard, the proxy host/port, and the scheme. |
| `The response was cut off.` | Network/proxy interruption; retry. |
| `Memory error` | Close a book or reboot; the TLS session needs the same heap as OPDS. |
| `Could not write to the SD card.` | Free space, card health, and `/.crosspoint`. |
| Provider-specific error text | The upstream's message is shown (truncated); check the provider quota/status and the proxy host. |
