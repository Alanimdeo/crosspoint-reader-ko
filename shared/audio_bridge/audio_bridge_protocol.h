#ifndef AUDIO_BRIDGE_PROTOCOL_H
#define AUDIO_BRIDGE_PROTOCOL_H

/*
 * CrossPoint audio bridge: X3 (BLE central) -> Pico 2 W (BLE peripheral + A2DP source).
 *
 * Single source of truth for both firmware projects. Keep this file C11 and C++20
 * compatible and free of platform headers. See docs/audio-bridge-protocol.md.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AB_PROTOCOL_VERSION 4u

/* GATT UUIDs (canonical big-endian strings for NimBLE and documentation). */
#define AB_SERVICE_UUID "7d9a0001-2c4b-4e8f-9a51-6b0f2d3c4e01"
#define AB_CONTROL_CHAR_UUID "7d9a0002-2c4b-4e8f-9a51-6b0f2d3c4e01"
#define AB_DATA_CHAR_UUID "7d9a0003-2c4b-4e8f-9a51-6b0f2d3c4e01"
#define AB_STATUS_CHAR_UUID "7d9a0004-2c4b-4e8f-9a51-6b0f2d3c4e01"

/* Same UUIDs in BLE wire order (little-endian), for BTstack and other C APIs. */
static const uint8_t AB_SERVICE_UUID_LE[16] = {0x01, 0x4e, 0x3c, 0x2d, 0x0f, 0x6b, 0x51, 0x9a,
                                               0x8f, 0x4e, 0x4b, 0x2c, 0x01, 0x00, 0x9a, 0x7d};
static const uint8_t AB_CONTROL_CHAR_UUID_LE[16] = {0x01, 0x4e, 0x3c, 0x2d, 0x0f, 0x6b, 0x51, 0x9a,
                                                    0x8f, 0x4e, 0x4b, 0x2c, 0x02, 0x00, 0x9a, 0x7d};
static const uint8_t AB_DATA_CHAR_UUID_LE[16] = {0x01, 0x4e, 0x3c, 0x2d, 0x0f, 0x6b, 0x51, 0x9a,
                                                 0x8f, 0x4e, 0x4b, 0x2c, 0x03, 0x00, 0x9a, 0x7d};
static const uint8_t AB_STATUS_CHAR_UUID_LE[16] = {0x01, 0x4e, 0x3c, 0x2d, 0x0f, 0x6b, 0x51, 0x9a,
                                                   0x8f, 0x4e, 0x4b, 0x2c, 0x04, 0x00, 0x9a, 0x7d};

/* ATT MTU target (247) gives a 244-byte Write Command: 4-byte data header + 240 bytes. */
#define AB_TARGET_MTU 247u
#define AB_DATA_HEADER_SIZE 4u
#define AB_MAX_DATA_PAYLOAD 240u
#define AB_MAX_DATA_PACKET (AB_DATA_HEADER_SIZE + AB_MAX_DATA_PAYLOAD)

#define AB_CONTROL_HEADER_SIZE 2u
#define AB_MAX_CONTROL_PAYLOAD 32u
#define AB_MAX_CONTROL_PACKET (AB_CONTROL_HEADER_SIZE + AB_MAX_CONTROL_PAYLOAD)

#define AB_EVENT_HEADER_SIZE 2u
#define AB_MAX_EVENT_PAYLOAD 16u
#define AB_MAX_EVENT_PACKET (AB_EVENT_HEADER_SIZE + AB_MAX_EVENT_PAYLOAD)

/* Control characteristic writes (X3 -> Pico). */
typedef enum {
  AB_OP_HELLO = 0x01,         /* u16 protocol_version, u16 max_data_payload */
  AB_OP_STREAM_START = 0x02,  /* u8 codec, u8 flags, u16 stream_id */
  AB_OP_STREAM_STOP = 0x03,   /* u8 reason */
  AB_OP_STREAM_PAUSE = 0x04,  /* no payload */
  AB_OP_STREAM_RESUME = 0x05, /* no payload */
  AB_OP_VOLUME_SET = 0x06,    /* u8 volume 0..100 (effective volume; AVRCP absolute volume when available) */
  AB_OP_PAIRING_MODE = 0x07,  /* u8 enable */
  AB_OP_PING = 0x08,          /* u32 cookie */
} ab_opcode_t;

/* Status characteristic notifications (Pico -> X3). */
typedef enum {
  AB_EVENT_STATUS = 0x01,        /* u16 protocol_version, u8 a2dp_state, u8 error, u16 reserved */
  AB_EVENT_CREDIT = 0x02,        /* u16 credits_granted (delta; add to the sender's credit counter) */
  AB_EVENT_ERROR = 0x03,         /* u8 code, u8 detail */
  AB_EVENT_PONG = 0x04,          /* u32 cookie */
  AB_EVENT_POSITION = 0x05,      /* u16 stream_id, u16 reserved, u32 position_ms */
  AB_EVENT_STREAM_DONE = 0x06,   /* u16 stream_id, u8 reason, u8 reserved, u32 final_position_ms */
  AB_EVENT_VOLUME = 0x07,        /* u8 effective volume 0..100 (headphone AVRCP or cached sync) */
  AB_EVENT_MEDIA_CONTROL = 0x08, /* u8 action (ab_media_action_t) */
} ab_event_t;

typedef enum {
  AB_MEDIA_ACTION_PLAY = 1,
  AB_MEDIA_ACTION_PAUSE = 2,
  AB_MEDIA_ACTION_NEXT = 3,
  AB_MEDIA_ACTION_PREV = 4,
  AB_MEDIA_ACTION_STOP = 5,
} ab_media_action_t;

/* Interval between AB_EVENT_POSITION notifications while actively streaming. */
#define AB_POSITION_INTERVAL_MS 250u

typedef enum {
  AB_DONE_EOS = 1,        /* STREAM_STOP(EOF) drain completed and final media payload submitted */
  AB_DONE_USER = 2,       /* STREAM_STOP(USER) flushed immediately */
  AB_DONE_ERROR = 3,      /* STREAM_STOP(ERROR) flushed immediately */
  AB_DONE_SUPERSEDED = 4, /* replaced by a new STREAM_START before termination */
} ab_done_reason_t;

typedef enum {
  AB_CODEC_MP3 = 1,
} ab_codec_t;

typedef enum {
  AB_STOP_EOF = 0,
  AB_STOP_USER = 1,
  AB_STOP_ERROR = 2,
} ab_stop_reason_t;

typedef enum {
  AB_A2DP_IDLE = 0,
  AB_A2DP_PAIRING = 1,
  AB_A2DP_CONNECTED = 2,
  AB_A2DP_STREAMING = 3,
  AB_A2DP_ERROR = 4,
} ab_a2dp_state_t;

typedef enum {
  AB_ERROR_NONE = 0,
  AB_ERROR_BAD_PACKET = 1,
  AB_ERROR_UNSUPPORTED_CODEC = 2,
  AB_ERROR_BUSY = 3,
  AB_ERROR_NO_HEADPHONES = 4,
  AB_ERROR_BUFFER_OVERFLOW = 5,
  AB_ERROR_DECODER = 6,
  AB_ERROR_A2DP = 7,
  AB_ERROR_PROTOCOL_VERSION = 8,
  AB_ERROR_NOT_READY = 9,
  AB_ERROR_LINK = 10,
} ab_error_t;

static inline void ab_put_u16_le(uint8_t* out, uint16_t value) {
  out[0] = (uint8_t)(value & 0xffu);
  out[1] = (uint8_t)((value >> 8) & 0xffu);
}

static inline uint16_t ab_get_u16_le(const uint8_t* in) { return (uint16_t)((uint16_t)in[0] | ((uint16_t)in[1] << 8)); }

static inline void ab_put_u32_le(uint8_t* out, uint32_t value) {
  out[0] = (uint8_t)(value & 0xffu);
  out[1] = (uint8_t)((value >> 8) & 0xffu);
  out[2] = (uint8_t)((value >> 16) & 0xffu);
  out[3] = (uint8_t)((value >> 24) & 0xffu);
}

static inline uint32_t ab_get_u32_le(const uint8_t* in) {
  return (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24);
}

/* Data characteristic packet: [seq u16][len u16][payload len]. */
static inline size_t ab_encode_data_packet(uint8_t* out, size_t out_cap, uint16_t seq, const uint8_t* payload,
                                           size_t payload_len) {
  if (out == NULL || payload == NULL || payload_len == 0 || payload_len > AB_MAX_DATA_PAYLOAD ||
      out_cap < AB_DATA_HEADER_SIZE + payload_len) {
    return 0;
  }
  ab_put_u16_le(out, seq);
  ab_put_u16_le(out + 2, (uint16_t)payload_len);
  for (size_t i = 0; i < payload_len; ++i) out[AB_DATA_HEADER_SIZE + i] = payload[i];
  return AB_DATA_HEADER_SIZE + payload_len;
}

/* Returns true when the header and full payload are present and valid. */
static inline bool ab_decode_data_packet(const uint8_t* in, size_t in_len, uint16_t* seq, const uint8_t** payload,
                                         size_t* payload_len) {
  if (in == NULL || in_len < AB_DATA_HEADER_SIZE) return false;
  const uint16_t len = ab_get_u16_le(in + 2);
  if (len == 0 || len > AB_MAX_DATA_PAYLOAD || in_len < AB_DATA_HEADER_SIZE + (size_t)len) return false;
  if (seq != NULL) *seq = ab_get_u16_le(in);
  if (payload != NULL) *payload = in + AB_DATA_HEADER_SIZE;
  if (payload_len != NULL) *payload_len = len;
  return true;
}

/* Control characteristic packet: [opcode u8][len u8][payload len]. */
static inline size_t ab_encode_control_packet(uint8_t* out, size_t out_cap, uint8_t opcode, const uint8_t* payload,
                                              size_t payload_len) {
  if (out == NULL || (payload_len > 0 && payload == NULL) || payload_len > AB_MAX_CONTROL_PAYLOAD ||
      out_cap < AB_CONTROL_HEADER_SIZE + payload_len) {
    return 0;
  }
  out[0] = opcode;
  out[1] = (uint8_t)payload_len;
  for (size_t i = 0; i < payload_len; ++i) out[AB_CONTROL_HEADER_SIZE + i] = payload[i];
  return AB_CONTROL_HEADER_SIZE + payload_len;
}

static inline bool ab_decode_control_packet(const uint8_t* in, size_t in_len, uint8_t* opcode, const uint8_t** payload,
                                            size_t* payload_len) {
  if (in == NULL || in_len < AB_CONTROL_HEADER_SIZE) return false;
  const size_t len = in[1];
  if (len > AB_MAX_CONTROL_PAYLOAD || in_len < AB_CONTROL_HEADER_SIZE + len) return false;
  if (opcode != NULL) *opcode = in[0];
  if (payload != NULL) *payload = in + AB_CONTROL_HEADER_SIZE;
  if (payload_len != NULL) *payload_len = len;
  return true;
}

/* Status characteristic packet: [event u8][len u8][payload len]. */
static inline size_t ab_encode_event_packet(uint8_t* out, size_t out_cap, uint8_t event, const uint8_t* payload,
                                            size_t payload_len) {
  if (out == NULL || (payload_len > 0 && payload == NULL) || payload_len > AB_MAX_EVENT_PAYLOAD ||
      out_cap < AB_EVENT_HEADER_SIZE + payload_len) {
    return 0;
  }
  out[0] = event;
  out[1] = (uint8_t)payload_len;
  for (size_t i = 0; i < payload_len; ++i) out[AB_EVENT_HEADER_SIZE + i] = payload[i];
  return AB_EVENT_HEADER_SIZE + payload_len;
}

static inline bool ab_decode_event_packet(const uint8_t* in, size_t in_len, uint8_t* event, const uint8_t** payload,
                                          size_t* payload_len) {
  if (in == NULL || in_len < AB_EVENT_HEADER_SIZE) return false;
  const size_t len = in[1];
  if (len > AB_MAX_EVENT_PAYLOAD || in_len < AB_EVENT_HEADER_SIZE + len) return false;
  if (event != NULL) *event = in[0];
  if (payload != NULL) *payload = in + AB_EVENT_HEADER_SIZE;
  if (payload_len != NULL) *payload_len = len;
  return true;
}

static inline size_t ab_encode_status_event(uint8_t* out, size_t out_cap, uint16_t protocol_version, uint8_t a2dp_state,
                                            uint8_t error) {
  uint8_t payload[6];
  ab_put_u16_le(payload, protocol_version);
  payload[2] = a2dp_state;
  payload[3] = error;
  ab_put_u16_le(payload + 4, 0);
  return ab_encode_event_packet(out, out_cap, AB_EVENT_STATUS, payload, sizeof(payload));
}

static inline size_t ab_encode_credit_event(uint8_t* out, size_t out_cap, uint16_t credits_granted) {
  uint8_t payload[2];
  ab_put_u16_le(payload, credits_granted);
  return ab_encode_event_packet(out, out_cap, AB_EVENT_CREDIT, payload, sizeof(payload));
}

static inline size_t ab_encode_error_event(uint8_t* out, size_t out_cap, uint8_t code, uint8_t detail) {
  uint8_t payload[2] = {code, detail};
  return ab_encode_event_packet(out, out_cap, AB_EVENT_ERROR, payload, sizeof(payload));
}

static inline size_t ab_encode_pong_event(uint8_t* out, size_t out_cap, uint32_t cookie) {
  uint8_t payload[4];
  ab_put_u32_le(payload, cookie);
  return ab_encode_event_packet(out, out_cap, AB_EVENT_PONG, payload, sizeof(payload));
}

static inline size_t ab_encode_position_event(uint8_t* out, size_t out_cap, uint16_t stream_id, uint32_t position_ms) {
  uint8_t payload[8];
  ab_put_u16_le(payload, stream_id);
  ab_put_u16_le(payload + 2, 0);
  ab_put_u32_le(payload + 4, position_ms);
  return ab_encode_event_packet(out, out_cap, AB_EVENT_POSITION, payload, sizeof(payload));
}

static inline size_t ab_encode_stream_done_event(uint8_t* out, size_t out_cap, uint16_t stream_id, uint8_t reason,
                                                 uint32_t final_position_ms) {
  uint8_t payload[8];
  ab_put_u16_le(payload, stream_id);
  payload[2] = reason;
  payload[3] = 0;
  ab_put_u32_le(payload + 4, final_position_ms);
  return ab_encode_event_packet(out, out_cap, AB_EVENT_STREAM_DONE, payload, sizeof(payload));
}

static inline size_t ab_encode_volume_event(uint8_t* out, size_t out_cap, uint8_t volume) {
  if (volume > 100u) return 0;
  uint8_t payload[1] = {volume};
  return ab_encode_event_packet(out, out_cap, AB_EVENT_VOLUME, payload, sizeof(payload));
}

static inline size_t ab_encode_media_control_event(uint8_t* out, size_t out_cap, uint8_t action) {
  if (action < (uint8_t)AB_MEDIA_ACTION_PLAY || action > (uint8_t)AB_MEDIA_ACTION_STOP) return 0;
  uint8_t payload[1] = {action};
  return ab_encode_event_packet(out, out_cap, AB_EVENT_MEDIA_CONTROL, payload, sizeof(payload));
}

static inline size_t ab_encode_hello_payload(uint8_t* out, size_t out_cap) {
  if (out == NULL || out_cap < 4) return 0;
  ab_put_u16_le(out, (uint16_t)AB_PROTOCOL_VERSION);
  ab_put_u16_le(out + 2, (uint16_t)AB_MAX_DATA_PAYLOAD);
  return 4;
}

static inline size_t ab_encode_stream_start_payload(uint8_t* out, size_t out_cap, uint8_t codec, uint8_t flags,
                                                    uint16_t stream_id) {
  if (out == NULL || out_cap < 4) return 0;
  out[0] = codec;
  out[1] = flags;
  ab_put_u16_le(out + 2, stream_id);
  return 4;
}

static inline size_t ab_encode_ping_payload(uint8_t* out, size_t out_cap, uint32_t cookie) {
  if (out == NULL || out_cap < 4) return 0;
  ab_put_u32_le(out, cookie);
  return 4;
}

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_BRIDGE_PROTOCOL_H */
