# Audio bridge protocol

This document defines the BLE link between the X3 e-reader (ESP32-C3, BLE central) and a
Raspberry Pi Pico 2 W audio bridge (BLE peripheral + Classic A2DP source). The C header
[`shared/audio_bridge/audio_bridge_protocol.h`](../shared/audio_bridge/audio_bridge_protocol.h)
is the single source of truth for both firmware projects.

```
X3 Music screen ── BLE GATT ──> Pico 2 W ── Classic A2DP ──> headphones
  reads compressed               MP3 decode -> SBC encode
  file from SD
```

The X3 sends the compressed file bytes (MP3) and never PCM. The Pico decodes and streams
the audio to the paired headphones.

## GATT service

Primary service UUID: `7d9a0001-2c4b-4e8f-9a51-6b0f2d3c4e01`.

| Characteristic | UUID | Properties | Direction |
| --- | --- | --- | --- |
| Control | `7d9a0002-2c4b-4e8f-9a51-6b0f2d3c4e01` | Write | X3 -> Pico |
| Data | `7d9a0003-2c4b-4e8f-9a51-6b0f2d3c4e01` | Write Without Response | X3 -> Pico |
| Status | `7d9a0004-2c4b-4e8f-9a51-6b0f2d3c4e01` | Notify | Pico -> X3 |

The Pico advertises the service UUID. The X3 connects as central, requests ATT MTU 247,
2M PHY, and data length extension. With MTU 247 a Write Command carries 244 bytes:
the 4-byte data header plus up to 240 payload bytes.

The BLE link is not encrypted or bonded in protocol version 4. The X3 filters scans by
the service UUID and stores the chosen bridge address.

## Control characteristic (X3 -> Pico)

Packet: `[opcode u8][payload_len u8][payload]`, maximum payload 32 bytes. Written with
response so control commands are reliable.

| Opcode | Name | Payload |
| --- | --- | --- |
| `0x01` | `HELLO` | `u16 protocol_version`, `u16 max_data_payload` |
| `0x02` | `STREAM_START` | `u8 codec`, `u8 flags`, `u16 stream_id` |
| `0x03` | `STREAM_STOP` | `u8 reason` (`0` EOF, `1` user, `2` error) |
| `0x04` | `STREAM_PAUSE` | none |
| `0x05` | `STREAM_RESUME` | none |
| `0x06` | `VOLUME_SET` | `u8 volume` (`0..100`); effective volume request (also pushed via AVRCP absolute volume when available) |
| `0x07` | `PAIRING_MODE` | `u8 enable` (`0` cancel, `1` enter headphone pairing) |
| `0x08` | `PING` | `u32 cookie` |

Protocol version 4 defines codec `1` = MP3. `STREAM_START` resets the decoder and the
per-stream playback timeline; the data characteristic then carries the MP3 byte
stream starting at the first MPEG audio frame. X3 skips leading ID3v2 tag(s) on the SD
card before sending, starting at the first MPEG frame when found (or at the tag end
when the probe finds no frame), so large embedded cover art never crosses BLE; Pico
still accepts and skips ID3v2 tags if a sender starts at byte 0. `stream_id` is a
16-bit little-endian identifier
chosen by the X3 (fresh/incrementing per accepted stream; wrap allowed) and echoed in
`POSITION` and `STREAM_DONE`. Pico accepts any `u16` id including `0`. If a new
`STREAM_START` arrives while a previous stream is still active or draining EOF, Pico
emits `STREAM_DONE(SUPERSEDED)` for the old stream id and starts the new stream cleanly.
Track changes are normally `STREAM_STOP` followed by `STREAM_START`.

## Data characteristic (X3 -> Pico)

Packet: `[seq u16][payload_len u16][payload]`, all fields little-endian. `payload_len`
is `1..240` and must match the packet length. `seq` increments for every data packet and
wraps at `0xffff`.

The stream is flow-controlled by packet credits. `CREDIT` notifications are deltas: each
one adds that many data packets to the sender's credit counter. The X3 decrements its
counter for every data packet it sends and sends only while the counter is positive. The
Pico grants the initial credits after `HELLO` and after each `STREAM_START`, and grants
more as its decoder consumes buffered bytes. Because deltas commute with local
decrements, a credit notification racing with a data write cannot overrun the buffer.

## Status characteristic (Pico -> X3)

Packet: `[event u8][payload_len u8][payload]`, maximum payload 16 bytes, sent as
notifications.

| Event | Name | Payload |
| --- | --- | --- |
| `0x01` | `STATUS` | `u16 protocol_version`, `u8 a2dp_state`, `u8 error`, `u16 reserved` |
| `0x02` | `CREDIT` | `u16 credits_granted` (delta) |
| `0x03` | `ERROR` | `u8 code`, `u8 detail` |
| `0x04` | `PONG` | `u32 cookie` |
| `0x05` | `POSITION` | `u16 stream_id`, `u16 reserved` (0), `u32 position_ms` |
| `0x06` | `STREAM_DONE` | `u16 stream_id`, `u8 reason`, `u8 reserved` (0), `u32 final_position_ms` |
| `0x07` | `VOLUME` | `u8 volume` (`0..100`, effective volume) |
| `0x08` | `MEDIA_CONTROL` | `u8 action` (`ab_media_action_t`: 1 PLAY, 2 PAUSE, 3 NEXT, 4 PREV, 5 STOP) |

`POSITION` and `STREAM_DONE` payloads are 8 bytes; `VOLUME` and `MEDIA_CONTROL` payloads
are 1 byte (event packet `07 01 vv` / `08 01 aa`, total 3 bytes). All fields are
little-endian; reserved bytes are always 0.

`a2dp_state`: `0` idle, `1` pairing, `2` connected, `3` streaming, `4` error.

Error codes: `0` none, `1` bad packet, `2` unsupported codec, `3` busy, `4` no
headphones, `5` buffer overflow, `6` decoder error, `7` A2DP error, `8` protocol version
mismatch, `9` not ready, `10` local BLE link error.

### Playback timeline (`POSITION`, protocol v2)

`position_ms` is the submitted A2DP PCM timeline for the current `stream_id`:
`floor(submitted_sbc_frames * sbc_frame_samples * 1000 / sbc_sample_rate)`, where
`submitted_sbc_frames` counts SBC frames successfully handed to the A2DP media send path
(same accounting as the RTP timestamp). It starts at 0 for each `STREAM_START`, is
monotonic within the stream, and resets to 0 on the next `STREAM_START`. Pico emits the
first `POSITION` when the stream becomes actively streaming (position 0 on fresh start,
the preserved position on resume) and then every `AB_POSITION_INTERVAL_MS` = **250 ms**
while actively streaming. During prebuffer, pause and A2DP suspend no samples are
submitted, so `position_ms` does not advance and no `POSITION` notifications are sent;
positions resume from the same timeline after resume.

Pico primes its A2DP jitter buffer with a 64-SBC-frame lead (~186 ms at 44.1 kHz / 128
samples per frame) at each active segment start/resume. This lead is part of the
submitted timeline, so `POSITION` reflects all audio submitted to A2DP and can lead
audible headphone playback by the jitter lead plus the headphone's own buffering
(~0.2-0.3 s). Pause does not skip audio; the next position after resume continues from
the paused timeline and may briefly advance faster while the lead refills.

### Stream completion (`STREAM_DONE`, protocol v2)

Pico emits exactly one `STREAM_DONE` for each accepted `STREAM_START` that terminates
while the BLE connection is up, carrying that stream's `stream_id` and
`final_position_ms` (same submitted timeline as `POSITION`, including final SBC frame
padding of less than one frame):

| reason | Name | Meaning |
| ---: | --- | --- |
| `1` | `AB_DONE_EOS` | `STREAM_STOP(EOF)` drain completed: all compressed bytes decoded, PCM/SBC drained, final SBC media payload successfully submitted to A2DP. |
| `2` | `AB_DONE_USER` | `STREAM_STOP(USER)` processed; buffers flushed immediately. |
| `3` | `AB_DONE_ERROR` | `STREAM_STOP(ERROR)` processed; buffers flushed immediately. |
| `4` | `AB_DONE_SUPERSEDED` | A new `STREAM_START` arrived while the previous stream was still active/draining; emitted for the old id before the new stream starts. |

Reason `0` and values `5..255` are reserved. For `EOS`, the event is emitted once the
final media payload has been accepted by the A2DP send path (slightly before the last
~0.1 s finishes playing in the headphone, since Pico has no playback-complete feedback),
before A2DP is suspended; a `STATUS` notification may follow. On BLE disconnect no
`STREAM_DONE` can be delivered; the X3 resets its stream state on disconnect. A
`STREAM_START` rejected before acceptance emits no `STREAM_DONE`. The X3 should filter
`POSITION` and `STREAM_DONE` by its current `stream_id` and must receive the matching
`STREAM_DONE(EOS)` before sending the next track's `STREAM_START` for auto-next.
Manual skip/stop may send `STREAM_STOP(USER)` and then a new `STREAM_START` with a fresh
id; old-id `STREAM_DONE` events are ignored.

### Volume synchronization (`VOLUME`, protocol v3)

Pico also runs an AVRCP Controller (`AVCTP`/L2CAP) link to the same Classic headphone
and registers AVRCP Absolute Volume (`AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED`, 0x0D,
AVRCP 1.4+). The effective volume domain shared with the X3 UI is `0..100`. Mapping to
the headphone's `0..127` absolute-volume scale is round-to-nearest:
`v127 = (percent * 127 + 50) / 100`, `percent = (v127 * 100 + 63) / 127` (roundtrip is
stable for every percent `0..100`).

- `VOLUME_SET(volume)` (X3 -> Pico) sets the effective volume and updates the UI
  request path. When AVRCP Absolute Volume is registered/active, Pico leaves its PCM
  software gain at unity (100%) and sends `SetAbsoluteVolume(v127)` to the headphone,
  coalescing rapid slider updates to the latest target. When AVRCP is unavailable,
  unsupported, or `SetAbsoluteVolume` is rejected, Pico falls back to applying the
  requested percent as its PCM software gain (the existing behavior).
- `VOLUME` (Pico -> X3, `0x07`) reports an authoritative effective-volume change
  observed from the headphone: the initial volume notification after AVRCP registration
  (including a first sync even if the value equals Pico's current value) and subsequent
  headphone-originated changes or corrections whose resulting percent differs from the
  current effective volume. Pico does not emit a direct echo for the X3's own
  `VOLUME_SET`; headphone echo notifications matching a value Pico just commanded are
  suppressed. Pico never sends `SetAbsoluteVolume` in response to a headphone
  notification (no feedback loop).
- Pico caches the current effective volume. On every valid `HELLO`, Pico emits one
  `VOLUME` event after `STATUS` carrying the current effective volume: the headphone
  absolute volume if known, otherwise the current local/fallback volume (`100` at boot
  until changed by `VOLUME_SET` or a headphone report). X3 should synchronize its UI
  from this event and must not blindly send `VOLUME_SET(100)` on ready, which would
  overwrite the headphone's real volume. A user-initiated `VOLUME_SET` is still sent
  immediately/coalesced as described above.
- On AVRCP disconnect, Pico applies the last effective percent as PCM software gain
  (fallback) until a new absolute-volume session is registered. If the headphone does
  not support AVRCP Absolute Volume, Pico cannot observe local headphone gestures or
  control the headphone's hardware volume; `VOLUME` events are not sent and
  `VOLUME_SET` only changes Pico's software gain.
- X3 should treat a received `VOLUME` as the authoritative effective volume and update
  its UI/local volume. After sending `VOLUME_SET`, an incoming event with the same
  value is a duplicate and may be ignored; a different value is a headphone-originated
  change or correction and should win over any pending slider burst.

### Headphone media buttons (`MEDIA_CONTROL`, protocol v4)

Pico also serves the AVRCP Target (TG) role on the same AVCTP connection to the
headphone's AVRCP Controller (CT): the headphone's Play/Pause/Next/Previous (and Stop)
buttons arrive as AVRCP PASS THROUGH operations. Pico advertises the AVRCP Target
Category 1 (Player/Recorder) SDP record, supports `PLAYBACK_STATUS_CHANGED` notifications
and answers `GetPlayStatus` from its current stream/pause state (PLAYING / PAUSED /
STOPPED) so state-aware controllers can choose PLAY vs PAUSE.

When Pico receives a PASS THROUGH operation for a mapped media key, it accepts the
command (BTstack's target role sends the AVRCP ACCEPTED response) and emits
`AB_EVENT_MEDIA_CONTROL` with one `ab_media_action_t` byte:

| Action | Name | AVRCP PASS THROUGH operation | Notes |
| ---: | --- | --- | --- |
| `1` | `PLAY` | `PLAY` (`0x44`) | resume/play; X3 no-ops if already playing |
| `2` | `PAUSE` | `PAUSE` (`0x46`) | pause if playing |
| `3` | `NEXT` | `FORWARD` (`0x4B`), compatibility alias `SKIP` (`0x3C`) | skip track +1 |
| `4` | `PREV` | `BACKWARD` (`0x4C`) | skip track -1 |
| `5` | `STOP` | `STOP` (`0x45`) | optional; X3 stops playback (current track remains selected) |

Press/release handling: only a button **press** (`button_pressed=1`) can emit an event;
the matching release clears the pressed latch and never emits. Exactly one event is
emitted per press: repeated/duplicate press frames for the same operation while the
latch is down are ignored (long-press auto-repeat cannot spam NEXT/PREV), a press of a
different mapped operation while a latch is down is treated as a new press, and a stale
latch with no release/repeat for 2000 ms re-arms so a lost release cannot wedge the
button. The latch resets on AVRCP disconnect. Unmapped PASS THROUGH operations
(rewind/fast-forward/volume relative/vendor unique/etc.) are ignored. Events are sent
only after a valid `HELLO`; there is no `stream_id` field—X3 applies the action to its
current UI/player state (including modal/explorer screens), e.g. `PLAY` resumes if
paused or starts the current track if stopped, and no-ops when already playing,
draining EOF, or when the queue is empty.

AVRCP standard has no combined `PLAY_PAUSE` PASS THROUGH operation ID: a controller
with a single toggle button normally tracks `PLAYBACK_STATUS_CHANGED`/`GetPlayStatus`
and sends PLAY or PAUSE appropriately, or sends separate PLAY/PAUSE commands. A
non-standard headset that always sends PLAY (expecting toggle) is indistinguishable
from a genuine PLAY and will no-op while already playing under the semantics above.
Headphones that do not send AVRCP PASS THROUGH (HID keyboard buttons, HFP-only headsets,
proprietary local button handling, or multipoint routed to another host) cannot be
observed or controlled by Pico.

## Session flow

1. X3 scans for the service UUID, connects, negotiates MTU/PHY, subscribes to Status,
   and writes `HELLO`.
2. Pico answers with `STATUS` carrying its protocol version and A2DP state, and grants
   initial credits with a `CREDIT` event. If no headphones are linked, A2DP state is
   `idle` or `pairing`; X3 can send `PAIRING_MODE` or wait for auto-reconnect.
3. X3 opens the track, seeks past leading ID3v2 tag(s) to the first MPEG frame (or
   the tag end if no frame is found in the probe), and sends
   `STREAM_START(MP3, flags, stream_id=N)`. The Pico resets its decoder and
   timeline (position 0) and grants credits for the new stream; X3 then sends data
   packets while credits remain. Pico emits `POSITION` every 250 ms while actively
   streaming.
4. X3 sends `STREAM_STOP(EOF)` at end of file. Pico drains buffered audio, submits the
   final media payload, and emits `STREAM_DONE(EOS, final_position_ms)` for the stream
   id. X3 waits for that matching event before sending the next track's `STREAM_START`
   with a fresh id. Pause/resume and volume use their control opcodes without resetting
   the decoder or timeline.
5. Manual stop/skip sends `STREAM_STOP(USER)` (Pico emits `STREAM_DONE(USER)` with the
   current final position and flushes immediately); X3 may send the next `STREAM_START`
   with a new id and ignore old-id `STREAM_DONE` events.
6. Volume uses `VOLUME_SET` and `VOLUME` events as described above; pause/resume does
   not reset the decoder or timeline.
7. Headphone Play/Pause/Next/Previous buttons arrive over AVRCP as
   `AB_EVENT_MEDIA_CONTROL`; X3 maps them to its player/UI state.
8. Leaving the music screen sends `STREAM_STOP`, disconnects, and stops the BLE stack.

## Sharing with the Pico firmware workspace

The Pico project includes this header directly instead of copying it. For a sibling checkout
at `~/dev/pico-audio-bridge`, link the directory once:

```sh
mkdir -p ~/dev/pico-audio-bridge/shared
ln -s ../../crosspoint-reader-ko/shared/audio_bridge \
  ~/dev/pico-audio-bridge/shared/audio_bridge
```

Then add the include path to the Pico target:

```cmake
target_include_directories(pico_audio_bridge PRIVATE
  ${CMAKE_CURRENT_LIST_DIR}/shared/audio_bridge)
```

A CMake cache variable (`CROSSPOINT_AUDIO_PROTOCOL_DIR`) works too when the two checkouts
are not siblings. Both sides must compile against the same `AB_PROTOCOL_VERSION`. Increment
the version and update this document whenever packet layouts, UUIDs, or state semantics
change.
