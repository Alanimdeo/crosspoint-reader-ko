#pragma once

#include <cstddef>
#include <cstdint>

#include "audio_bridge_protocol.h"

// BLE link from the X3 to the Pico 2 W audio bridge. The music screen owns the radio:
// ActivityManager stops the HID page-turner via bleturner::beforeScreenChange before this
// screen is pushed, and the main loop keeps the HID host stopped while Music is in front.
// One connection, central role, no bonding in protocol version 3. The protocol
// adds stream-scoped playback feedback and AVRCP/headphone volume sync events.
namespace audiobridge {

struct FoundDevice {
  char addr[18];
  char name[32];
  uint8_t addrType;
  int8_t rssi;
};

enum class State : uint8_t { Idle, Scanning, Connecting, Discovering, Ready, Error };

enum class A2dpState : uint8_t {
  Idle = AB_A2DP_IDLE,
  Pairing = AB_A2DP_PAIRING,
  Connected = AB_A2DP_CONNECTED,
  Streaming = AB_A2DP_STREAMING,
  Error = AB_A2DP_ERROR,
};

struct Status {
  State state;
  A2dpState a2dp;
  bool connected;
  bool ready;
  bool scanning;
  uint16_t credits;
  uint8_t error;
  char peerAddr[18];
  char peerName[32];
};

struct StreamDone {
  uint16_t streamId;
  uint8_t reason;
  uint32_t finalPositionMs;
};

bool compiledIn();
// Starts NimBLE. Refused while another owner (the HID host) still has NimBLE initialized.
bool begin(const char* hostName = "CrossPoint");
// Stops the link, deletes the client and deinitializes NimBLE so the heap returns to the app.
bool end(uint32_t timeoutMs = 1000);
bool running();
void poll();

bool startScan(uint32_t durationMs);
void stopScan();
bool scanning();
uint8_t foundCount();
FoundDevice found(uint8_t index);

bool connect(const char* addr, uint8_t addrType);
void disconnect();
bool connected();
bool ready();

// Persisted bridge address (NVS namespace "abridge").
const char* savedPeerAddr();
const char* savedPeerName();
uint8_t savedPeerType();
bool savePeer(const char* addr, const char* name, uint8_t addrType);
void forgetPeer();

// Control characteristic commands.
bool hello();
bool startStream(uint8_t codec = AB_CODEC_MP3);
bool stopStream(uint8_t reason = AB_STOP_USER);
bool setPaused(bool paused);
// Coalesces rapid volume changes and sends the latest value after the burst
// settles; headphone-originated VOLUME events cancel any pending local burst.
void requestVolume(uint8_t volume);
bool requestPairing(bool enable);
bool ping(uint32_t cookie);

// Protocol v2 stream identity and playback feedback. startStream() allocates a
// fresh stream_id; POSITION/DONE events for other ids are ignored.
uint16_t currentStreamId();
uint32_t playbackPositionMs();
bool takeStreamDone(StreamDone& out);
// Protocol v3: latest effective volume reported by the Pico (headphone AVRCP or
// cached HELLO sync). Returns false when no new value is pending.
bool takeVolumeEvent(uint8_t& volume);
// Protocol v4: queued headphone media-button action (ab_media_action_t).
bool takeMediaControlEvent(uint8_t& action);

// Flow control and data characteristic. Returns the number of input bytes consumed; 0 when
// no credit is available or the link is not ready. Chunks to the negotiated MTU.
uint16_t credits();
size_t sendAudio(const uint8_t* data, size_t len);

Status status();
// One-shot error from the Pico (ERROR event) or local link failure.
bool takeError(uint8_t& code, uint8_t& detail);

}  // namespace audiobridge
