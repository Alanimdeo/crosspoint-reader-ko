# LLM branch handoff

Last updated: 2026-12-07

- Repository: CrossPoint Reader Korean fork
- Branch: `llm`
- Base commit: `dbdbff35`
- Feature commit: `289293c3` (`feat: add Ask AI chat, proxy backend, and Korean IME`)
- This document is a follow-up commit on the same branch.
- Work is committed locally, **not pushed**.
- Hardware testing has not been done.

## 1. What this work adds

The branch adds three related feature areas for the Korean fork:

1. A fork-only **Ask AI** feature with a home-server or hotspot-phone proxy.
2. A **global Korean 2-beolsik IME** in the normal keyboard layout list.
3. Small shared changes needed by those features: Home entry, conversation
   history, recent/Library exclusion, TXT progress layout, docs and tests.

The upstream `SCOPE.md` closes new network connectors, so all AI code stays in
the fork under `src/ai/`, `src/activities/ai/`, and `server/ai-proxy/`.

## 2. Accepted product decisions

These were explicitly accepted by the human:

- The device talks to a **proxy**, either a home server or Termux on the
  hotspot phone, not directly to a provider.
- The real provider key and provider headers stay on the proxy host.
- The device stores only a backend token.
- WireGuard or a trusted LAN is recommended for the device-to-proxy link.
- Answers are downloaded in **4 KB chunks**, never as one large response string.
- Limits: 15 s connect, 15 s control/status read, 120 s chunk read, 180 s job
  wait, 256 KB answer cap.
- Korean IME is available on Text and Password fields.
- Password fields are **English-first**; `한/영` switches to Korean.
- Ask AI is available from **Home > Tools** and Settings > Connectivity.
- AI transcripts must not appear in **Home recents** or the **Library**.
- The AI answer is shown in a **chat view** with immediate follow-up input.
- The conversation picker order is:
  1. New conversation
  2. Continue conversation
  3. Remaining conversations, newest first
- The device-side extra-header fields are kept for reverse-proxy use.

## 3. Backend proxy

Location: `server/ai-proxy/`

- `proxy.py`: Python 3.10+, standard library only.
- `README.md`: configuration, systemd example, protocol, troubleshooting.
- `test_proxy.py`: 9 tests, including chunking, auth, errors, UTF-8 truncation,
  URL normalization and max-token validation.
- `start.sh.example`: safe template with placeholders.
- `start.sh`: **git-ignored**. It may contain a live provider key and session ID;
  do not commit it, and rotate any credential that was exposed.

Endpoints:

| Method | Path | Purpose |
| --- | --- | --- |
| `POST` | `/v1/ask` | Start a job; returns `202 {"job":"..."}` |
| `GET` | `/v1/jobs/<id>` | Status, byte count and error message |
| `GET` | `/v1/jobs/<id>/chunk?offset=&len=` | Download answer bytes |
| `DELETE` | `/v1/jobs/<id>` | Drop the stored answer |
| `GET` | `/health` | Liveness; no auth |

Important server behavior:

- `AI_UPSTREAM_URL` may be the full `/chat/completions` URL or a base ending in
  `/v1`; the proxy appends `/chat/completions` to a base.
- `AI_UPSTREAM_KEY` and `AI_UPSTREAM_HEADERS` stay server-side. For OpenCode Go,
  `x-opencode-session` belongs here, not in the device fields.
- `AI_PROXY_TOKEN` is the device token. If it is empty, the proxy is open to
  anyone who can reach it.
- Jobs are kept in memory and optionally persisted under `AI_JOB_STORE`;
  `AI_JOB_TTL` defaults to 3600 s. A job still pending at a proxy restart is
  marked failed so the device can resubmit.
- Answers are capped by `AI_MAX_ANSWER_BYTES` (default 256 KB), truncated on a
  UTF-8 boundary.
- The proxy logs the peer address and HTTP request line only. It does not log
  headers, questions or answers.

## 4. Device transport

Files:

- `src/ai/LlmConfig.{h,cpp}`: `/.crosspoint/ai.json`; endpoint, model, token,
  two headers, current session TXT. Credentials are obfuscated with the device
  MAC, like OPDS credentials.
- `src/ai/LlmClient.{h,cpp}`: job start/status/chunk/delete over
  `SecureHttpClient`; HTTP timeouts and TLS teardown.
- `src/ai/LlmProtocol.{h,cpp}`: JSON request building, context selection,
  endpoint validation, UTF-8 helpers.

Behavior:

- Chat body = system prompt + bounded context + current question.
- An empty **Backend URL** builds `http://<DHCP gateway>:8080` after Wi-Fi
  connects; an explicit URL wins. A hotspot subnet change needs no device edit.
- Answer chunks stream directly into `/.crosspoint/ai_answer.tmp`.
- The TLS session is closed before the transcript/SD work.
- `WifiPowerSaveGuard` surrounds the transfer.
- The answer is appended to TXT and then the chat view loads a bounded preview.
- The context JSONL keeps the last two turns and truncates answers to 2 KB.

## 5. Conversation and chat UI

Files:

- `src/ai/AiConversation.{h,cpp}`: TXT transcript + JSONL context.
- `src/activities/ai/AskAiActivity.{h,cpp}`: chat view.
- `src/activities/ai/AiSessionActivity.{h,cpp}`: conversation picker.

Transcript format:

- `/ai/ai-NNNN <question>.txt`
- `/.crosspoint/ai/ai-NNNN.ctx.jsonl`
- New TXT labels use fixed `[Question]` / `[Answer]` markers. Old English and
  Korean labels are still read for backward compatibility.
- The context path is derived from the `ai-NNNN` prefix.
- A new conversation reserves its path but does not commit the session until
  the first turn is appended. A failed first append removes the new TXT and
  leaves the previous session untouched.

Chat behavior:

- `AskAiActivity` states: `Chat`, `Sending`, `Error`.
- It shows up to the last two turns when they fit in a 16 KB preview; otherwise
  the latest turn. The preview is capped at 512 display lines.
- OK/Confirm opens the keyboard for another question without leaving the chat.
- Up/Down and swipes scroll; Back returns to the picker.
- Back during a request cancels and returns to the chat; Home gesture goes Home.
- Error screen offers Retry with the stored question.
- Long answers show a partial-preview note; the full text remains in the TXT.
- The TXT archive can still be opened from the file browser, but it is filtered
  out of recents and the Library.

Conversation picker:

- `New conversation` is always first.
- `Continue conversation` is second: the last selected session, or the newest
  transcript if the session pointer is missing.
- Remaining `/ai/ai-*.txt` files follow, newest index first, up to 30 rows.
- Selecting a history row makes it the current session.
- The list is refreshed after returning from chat.

## 6. Home, recents and Library

- Home has a Tools entry before Settings; it opens Ask AI and Notes (section 13).
- Classic Home menu fits six rows by tightening row spacing; DOS has a six-row
  geometry cap; RoundedRaff omits the duplicate Continue row when the optional
  Library slot is present.
- `src/components/themes/BaseTheme.*` exposes the effective menu row step so
  touch hit bands match the drawn rows.
- `src/RecentBooksStore.*` rejects `/ai/` paths on load and add.
- `lib/LibraryIndex/LibraryBuilder.cpp` excludes `/ai/` from the Library index.
- The `/ai` directory is feature-owned; moving a transcript outside it makes it
  an ordinary book.

## 7. Korean IME

Files:

- `src/activities/util/KeyboardLayoutSet.h`: app-owned sentinel
  `KOREAN_LAYOUT_ID = 255`, appended as the "Korean" layout.
- `src/activities/util/KeyboardEntryActivity.*`: Korean layers, `한/영`, globe,
  Shift, composer integration, password Latin-first behavior.
- `src/util/HangulComposer.*`: 2-beolsik composition, compound vowels/tails,
  jamo-by-jamo backspace.
- `test/hangul_composer/`: host tests.

Behavior:

- The layout is selected through the normal keyboard layout list.
- It is available on Text and Password fields; URL fields stay Latin.
- Password fields start on the English layer. In a Korean UI this is the Korean
  layout's English layer, so `한/영` remains available.
- The Korean table uses compatibility jamo; the built-in Pretendard font covers
  U+3130..U+318F.
- The SDK layout enum is unchanged; `255` is only a runtime sentinel.

## 8. Shared TXT progress and docs

- `src/activities/reader/TxtProgress.h` centralizes `progress.bin` v2.
- `ProgressFile.h`, `TxtReaderActivity.cpp`, `BookProgress.cpp` use it.
- `AiConversation` also writes a TXT-reader start record after a turn; users who
  open the archive manually start at the latest turn.
- User docs: `docs/ai-assistant.md`, `USER_GUIDE.md`, `README.md`,
  `docs/webserver.md`.
- English and Korean strings are in `lib/I18n/translations/` and generated files
  stay ignored.

## 9. Verification performed

Commands used from the repository root:

```sh
./bin/clang-format-fix -g
pio run -e default
pio run -e gh_release
pio run -t unit-tests
python3 -m unittest -v          # in server/ai-proxy
python3 test/test_dos_home_layout.py
```

Results:

- Formatting: passed.
- Host tests: 901/901 passed.
- Proxy tests: 17/17 passed.
- DOS geometry: passed.
- `default` firmware: 5,459,488 bytes.
- `gh_release` firmware: 5,407,536 bytes.
- App partition limit used for verification: 6,946,816 bytes.

Artifacts (ignored by git):

- `dist/firmware_2.0.0-ko.1-dev.24.bin`
- The release environment is built for size checks but its image stays in
  `.pio/build/gh_release/firmware.bin`; a dev tree must not create a
  release-named `dist/firmware_2.0.0-ko.1.bin`.

Host tests need CMake. If `cmake` is not on `PATH`, add PlatformIO's
`tool-cmake` directory before running the unit-test target.

## 10. Reviews and open risks

- All four handoff reviews (correctness, architecture, embedded, i18n/docs)
  completed on this change; their findings were applied, and a post-review
  one-line retry hardening was main-verified.
- No hardware, heap, stack, orientation, or timing measurement has been done.
- Highest-risk hardware checks:
  - Classic/Lyra/DOS/RoundedRaff Home layout and touch rows.
  - RoundedRaff with a large SD UI system font (row paging/touch).
  - Korean jamo glyphs, key hit areas, composition, Shift double consonants,
    backspace decomposition, and cursor moves in four orientations.
  - Password fields in a Korean UI starting in English and switching with
    `한/영`.
  - Back/Home cancel during start, poll and chunk download.
  - Hotspot restart or subnet change with an empty **Backend URL**: the device
    must resolve the new gateway and reach the proxy without a settings edit.
  - No-gateway error: one Retry opens the Wi-Fi picker and re-runs DHCP.
  - Web settings: clear **Backend URL**, save, reload, and confirm it stays
    empty; then confirm the next question uses the gateway.
  - Low-heap entry with an SD system font.
  - Long 256 KB answer: chat preview, scroll, TXT archive, and no OOM.
  - Transcript archive excluded from recents and Library, including after
    opening the TXT manually.
  - Power loss between answer append and first-session commit.
- Deployment security:
  - A provider key/session was present in the local `start.sh`; that file is
    ignored. Rotate the credential if it may have been exposed.
  - Use `start.sh.example` as the template, keep `start.sh` at mode 600, and do
    not commit `.env`.
  - The proxy must be reachable from the device. Phone-hotspot clients often
    cannot reach the hotspot host or the home LAN; use the same LAN, a
    WireGuard/Tailscale travel router, or a TLS-protected VPS.

## 11. How another agent should continue

1. Read `AGENTS.md`, `.agents/rules/`, `docs/ai-assistant.md`, and
   `server/ai-proxy/README.md`.
2. Check `git status`, `git log --oneline -3`, and `git submodule status`.
3. Keep the fork-only AI code isolated; upstream `SCOPE.md` still closes new
   network connectors.
4. Do not commit `server/ai-proxy/start.sh`, `.env`, `dist/`, `.pio/`, or
   `__pycache__`.
5. Do not claim hardware verification; the human owns device testing.
6. Run the host tests and both firmware builds after any substantive edit.
7. The current commit is a single checkpoint. If a PR is prepared, consider
   splitting it into: AI backend/chat, Korean IME, and the Korean line-breaking
   test correction. The human owns the PR description.
8. Do not push, open a PR, or change release artifacts without explicit human
   approval.


## 12. OpenCode agent update (uncommitted)

This update adds an OpenCode-backed agent mode on top of the previous Ask AI
work. The previous auto-gateway change and its review results are still in the
working tree; this section describes the newer work.

### What it adds

- `server/ai-proxy/opencode_backend.py`: stdlib HTTP client for OpenCode v2.
  It uses Basic auth (`opencode:<service password>`) from
  `~/.local/state/opencode/service.json`, creates one session per proxy job,
  prompts the `ereader` agent, polls permissions, and extracts the newest
  assistant text.
- `server/ai-proxy/ereader-agent.md`: example global agent with web search,
  `webfetch`, shell-ask permissions, edit/subagent denial, and `steps: 8`.
- `GET /v1/models`: model list for the device web settings dropdown.
- `/v1/jobs/<id>/permission`: approve/reject an OpenCode tool request with
  `once` or `reject`.
- Job status includes a `permission` object while the agent waits.
- `AI_BACKEND=opencode`, `OPENCODE_AGENT`, `OPENCODE_DIRECTORY`,
  `OPENCODE_TIMEOUT`, `OPENCODE_URL`, `OPENCODE_PASSWORD`,
  `AI_AUTO_ACCEPT`, `AI_JOB_STORE`; the old OpenAI mode is still available.
- Persisted jobs (`AI_JOB_STORE`) survive a proxy restart; pending jobs become
  an error telling the device to resubmit.

### Device behavior

- The web settings **Model** field becomes a dropdown populated by
  `/api/ai/models` -> proxy `/v1/models`; **Default** leaves the model empty for
  OpenCode's default.
- The web settings **Auto-accept tool permissions** toggle is stored in
  `LlmConfig.autoAccept` and sent as `auto_accept` in `/v1/ask`.
- Normal Ask AI questions use the same job flow with tools. A normal chat does
  not block for a permission request: with Auto-accept off it reports that a
  new task or Auto-accept is needed. Tasks show Confirm=approve / Back=reject in
  a non-blocking `Permission` state, so auto-sleep and the power button work.
- **New task** starts an asynchronous job and returns to the picker. The task
  TXT is empty until the result arrives; `/ai/ai-NNNN.task.json` stores the
  job, status, and question (beside the transcript, not in the clearable
  cache). The picker shows Running, Needs
  approval, Done, or Failed. Opening a task and pressing **Check status** fetches
  the latest state, downloads the result, appends the turn, and marks it done.
- The picker order remains New conversation, Continue, New task, then history.
- Task mode does not use the 180 s initial job wait, but its result download
  has a separate 180 s cap. `AI_JOB_TTL`, `OPENCODE_TIMEOUT`, and
  `OPENCODE_PERMISSION_TIMEOUT` bound the proxy/agent. Completion is marked by
  a trailing `[Task end]` sentinel; a `downloading` sidecar plus that marker
  lets recovery discard a partial turn and re-fetch instead of duplicating or
  accepting a truncated answer.

### Security notes

- The installed `ereader` agent asks before shell commands; Auto-accept is off
  by default. Shell runs with Termux authority and can read the OpenCode
  environment, including provider keys. Use a dedicated OpenCode config or
  container and a narrow shell allowlist before enabling auto-accept.
- OpenCode's session API is experimental; the proxy pins no version, so keep
  OpenCode 2.4.x and rerun the proxy tests after upgrades.
- The proxy reads the local service password; it does not log it.

### Verification and pending work

- Host tests: 901/901.
- Proxy tests: 17/17 (fake OpenAI and fake OpenCode servers).
- DOS geometry: passed.
- `default` firmware: 5,459,488 bytes.
- `gh_release` firmware: 5,407,536 bytes.
- Real OpenCode 2.4.5 smoke checks: model list, Basic auth, a web-search
  answer, a shell permission reply with `{"decision":"once"}`, final text
  extraction, and a proxy `/v1/ask` round trip. The run used the installed
  `ereader` agent.
- Hardware is not tested: model dropdown fetch, task submit/leave/reopen,
  approval/auto-accept, long tasks, screen-off, hotspot subnet change, low-heap
  task paths, and OpenCode restart recovery.
- All four initial handoff reviews (correctness, architecture, embedded,
  i18n/docs) and their targeted follow-ups completed. The remaining findings
  from the follow-ups (heap-check ordering, partial-turn recovery, queued-session
  detection, permission/status cancellation, recoverable chunk failures,
  translated approval errors, and model-id handling) were fixed and verified
  with the final checks. No third review round was started.

## 13. Notes and the Tools menu (uncommitted)

Fork-only: `SCOPE.md` excludes notepads upstream. User guide: `docs/notes.md`.
HTTP API: `docs/webserver-endpoints.md`.

### What it adds

- Home shows one **Tools** row instead of Ask AI. `src/activities/tools/` lists Ask
  AI and Notes. It replaces Home, so the cover buffers are freed first. Ask AI also
  stays in Settings > Connectivity.
- `src/notes/NoteText.*`: text rules without hardware access (UTF-8 check, title,
  names, revision hash, line wrapping). Host tests: `test/note_text/`.
- `src/notes/NoteStore.*`: files in `/notes`. A save writes a temp file and then
  replaces the note; `list()` restores a temp file left by a power cut.
- `src/activities/notes/`: the list and the editor. The editor derives from
  `KeyboardEntryActivity` and overrides its field hooks.
- `NotesPage.html` and `/api/notes*`. A save carries the revision it was loaded with;
  a mismatch returns 409 and the page offers a new note.
- `FsHelpers::isAppTextFile()` keeps `/ai` and `/notes/*.txt` out of Recent Books and
  the Library.
- The Bluetooth keyboard mode "AI only" is now "AI and notes". The stored value and
  the name `isAiTextEntry()` did not change.

### Rules to keep

- `NoteEditorActivity::textMutex` protects the text between `loop()` and `render()`.
  Take the `RenderLock` first, never while holding the mutex.
- `handleNoteSave()` compares the body length with `Content-Length`. Without this
  check, a failed `String` allocation in `WebServer` would save an empty note.

### Verification and open risks

- Host tests 931/931, DOS geometry, `default` and `gh_release` builds. Screens, the
  web page, and the API were checked in the X3 simulator.
- Hardware is not tested: a Bluetooth keyboard in a note, heap with the radio on,
  sleep during editing, and refresh speed.
- Line wrapping has no cache. One 8 KB paragraph without a line break measures tens
  of thousands of characters per repaint; check its speed on the device.
- If the SD card cannot be written, sleep loses unsaved text.
- Review proposals not done: composing the two editors from one keyboard host,
  renaming `isAiTextEntry()`, and moving the revision check into `NoteStore`.
