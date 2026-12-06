# CrossPoint AI proxy

A small home-server companion for the fork's **Ask AI** feature. The e-reader
sends an OpenAI-compatible `messages` request, the proxy calls the real provider,
stores the answer for a short time, and the device downloads it in chunks. This
keeps the full answer out of the C3's RAM and keeps the provider key on the
server.

## Quick start

```sh
cd server/ai-proxy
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

Example environment file for systemd:

```ini
AI_UPSTREAM_URL=https://api.example.com/v1/chat/completions
AI_UPSTREAM_KEY=...
AI_MODEL=deepseek-v4.1-flash
# Optional provider headers, e.g. OpenCode Go's session header:
AI_UPSTREAM_HEADERS={"x-opencode-session":"..."}
AI_PROXY_TOKEN=...
AI_BIND=0.0.0.0
AI_PORT=8080
AI_MAX_ANSWER_BYTES=262144
AI_JOB_TTL=600
```

```ini
[Unit]
Description=CrossPoint AI proxy
After=network-online.target

[Service]
WorkingDirectory=/opt/crosspoint-ai-proxy
EnvironmentFile=/etc/crosspoint-ai-proxy.env
ExecStart=/usr/bin/python3 /opt/crosspoint-ai-proxy/proxy.py
Restart=on-failure

[Install]
WantedBy=multi-user.target
```

## Device settings

In the device web settings, **AI** group:

- **Backend URL** — this proxy's base, e.g. `http://home-server:8080`
  (or `.../v1`; both are accepted).
- **Model** — optional; when set it overrides the proxy's `AI_MODEL` for this
  request.
- **Backend token** — the same value as `AI_PROXY_TOKEN`.
- **Extra headers** — optional headers for a reverse proxy in front of this
  proxy; standard headers are reserved. Provider headers belong in
  `AI_UPSTREAM_HEADERS` on the server.

The real provider key stays on the server. WireGuard on the phone's hotspot path
protects the device-to-home-server leg; the firmware does not run a VPN.

## Protocol

All job endpoints require `Authorization: Bearer <AI_PROXY_TOKEN>` when the token
is configured. The request body is the same OpenAI shape the device builds.

| Method | Path | Meaning |
| --- | --- | --- |
| `POST` | `/v1/ask` | `{"model","messages":[...]}` → `202 {"job":"..."}`; the upstream call starts in the background |
| `GET` | `/v1/jobs/<id>` | `{"status":"pending"|"ready"|"error","bytes":N,"message":"..."}` |
| `GET` | `/v1/jobs/<id>/chunk?offset=0&len=4096` | `application/octet-stream` bytes; 409 if not ready; 416 if out of range |
| `DELETE` | `/v1/jobs/<id>` | Drop the stored answer |
| `GET` | `/health` | Liveness; no auth |

The device polls the status, downloads `bytes` in 4 KB chunks into
`/.crosspoint/ai_answer.tmp`, appends the transcript, and deletes the job. The
proxy also expires jobs after `AI_JOB_TTL` seconds and keeps at most
`AI_MAX_JOBS`.

## Security and limits

- Set `AI_PROXY_TOKEN` before binding beyond localhost. Without it the proxy is
  open to anyone who can reach the port and will spend your provider quota.
- The proxy never logs request headers, questions, or answers. It logs the
  peer address on connect and the HTTP request line only.
- The answer is held in process memory only, for `AI_JOB_TTL` seconds. A restart
  drops all jobs; the device sees a 404/connection error and can retry.
- `AI_MAX_ANSWER_BYTES` defaults to 256 KB. Longer upstream answers are cut on a
  UTF-8 boundary and end with `…`.
- `AI_UPSTREAM_TIMEOUT` defaults to 180 s; the device polls with its own timeout.
- The provider key and headers are server-side. The device token is a separate
  credential; rotate it by restarting the proxy with a new value and updating
  the device **Backend token**.
- This is not a general-purpose relay: it only exposes `/v1/ask` and the job
  endpoints, and it does not accept arbitrary upstream URLs from the device.

## Troubleshooting

- **Device says it cannot connect and the proxy logs nothing.** The TCP
  connection never arrived. Check `ss -ltnp | grep 8080` on the server, use the
  server's LAN IP (not `localhost` or a `.local` name), confirm the device is on
  the same network, and allow port 8080 through the firewall. Docker/WSL users
  must publish the port on the host's LAN interface, not only loopback.
- **The proxy logs a connection but no request line.** Something reached the
  port but sent a non-HTTP or TLS handshake (for example `https://` against this
  plain-HTTP proxy). Use `http://` for the proxy, or put a TLS reverse proxy in
  front and set its URL on the device.
- **The proxy logs a request and the device reports an HTTP error.** Check the
  device **Backend token** against `AI_PROXY_TOKEN` and the upstream URL/key in
  the proxy environment.
- **`upstream HTTP 404`.** The provider expects a different path. For
  OpenAI-compatible providers set `AI_UPSTREAM_URL` to the base ending in `/v1`
  (the proxy appends `/chat/completions`) or to the full
  `.../chat/completions` URL. A bare host or a `/v1/responses` URL is not a chat
  completions endpoint.
- **The proxy exits at startup.** `AI_UPSTREAM_URL` is required. Check the
  terminal/journal for the traceback; environment variables set in a `.env`
  file are not read automatically.

## Tests

```sh
cd server/ai-proxy
python3 -m unittest -v
```

The test starts a fake upstream and the proxy on ephemeral ports; it needs no
network access.
