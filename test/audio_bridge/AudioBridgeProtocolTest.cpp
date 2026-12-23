#include <gtest/gtest.h>

#include <cstring>
#include <vector>

#include "audio_bridge_protocol.h"

TEST(AudioBridgeProtocol, DataPacketRoundTrip) {
  uint8_t payload[AB_MAX_DATA_PAYLOAD];
  for (size_t i = 0; i < sizeof(payload); ++i) payload[i] = static_cast<uint8_t>(i * 3u + 1u);
  uint8_t packet[AB_MAX_DATA_PACKET];

  const size_t size = ab_encode_data_packet(packet, sizeof(packet), 0x1234, payload, sizeof(payload));
  ASSERT_EQ(size, AB_MAX_DATA_PACKET);
  EXPECT_EQ(packet[0], 0x34);
  EXPECT_EQ(packet[1], 0x12);
  EXPECT_EQ(packet[2], 0xf0);
  EXPECT_EQ(packet[3], 0x00);

  uint16_t seq = 0;
  const uint8_t* decodedPayload = nullptr;
  size_t decodedLen = 0;
  ASSERT_TRUE(ab_decode_data_packet(packet, size, &seq, &decodedPayload, &decodedLen));
  EXPECT_EQ(seq, 0x1234);
  ASSERT_EQ(decodedLen, sizeof(payload));
  EXPECT_EQ(std::memcmp(decodedPayload, payload, sizeof(payload)), 0);
}

TEST(AudioBridgeProtocol, DataPacketRejectsMalformedInput) {
  uint8_t payload[4] = {1, 2, 3, 4};
  uint8_t packet[AB_MAX_DATA_PACKET];
  const size_t size = ab_encode_data_packet(packet, sizeof(packet), 7, payload, sizeof(payload));
  ASSERT_EQ(size, 8);

  uint16_t seq = 0;
  const uint8_t* decodedPayload = nullptr;
  size_t decodedLen = 0;
  EXPECT_FALSE(ab_decode_data_packet(packet, 3, &seq, &decodedPayload, &decodedLen));
  EXPECT_FALSE(ab_decode_data_packet(packet, size - 1, &seq, &decodedPayload, &decodedLen));

  packet[2] = 0;
  packet[3] = 0;
  EXPECT_FALSE(ab_decode_data_packet(packet, size, &seq, &decodedPayload, &decodedLen));
  packet[2] = static_cast<uint8_t>(AB_MAX_DATA_PAYLOAD + 1);
  EXPECT_FALSE(ab_decode_data_packet(packet, size, &seq, &decodedPayload, &decodedLen));
}

TEST(AudioBridgeProtocol, RejectsOversizedPayloads) {
  uint8_t payload[AB_MAX_DATA_PAYLOAD + 1] = {};
  uint8_t packet[AB_MAX_DATA_PACKET + 8];
  EXPECT_EQ(ab_encode_data_packet(packet, sizeof(packet), 0, payload, sizeof(payload)), 0);
  EXPECT_EQ(ab_encode_data_packet(packet, sizeof(packet), 0, payload, 0), 0);

  uint8_t small[AB_MAX_DATA_PACKET];
  EXPECT_EQ(ab_encode_data_packet(small, 8, 0, payload, 5), 0);
}

TEST(AudioBridgeProtocol, ControlPacketRoundTrip) {
  uint8_t payload[4];
  ASSERT_EQ(ab_encode_hello_payload(payload, sizeof(payload)), 4);
  EXPECT_EQ(ab_get_u16_le(payload), AB_PROTOCOL_VERSION);
  EXPECT_EQ(ab_get_u16_le(payload + 2), AB_MAX_DATA_PAYLOAD);

  uint8_t packet[AB_MAX_CONTROL_PACKET];
  const size_t size = ab_encode_control_packet(packet, sizeof(packet), AB_OP_HELLO, payload, sizeof(payload));
  ASSERT_EQ(size, 6);

  uint8_t opcode = 0;
  const uint8_t* decodedPayload = nullptr;
  size_t decodedLen = 0;
  ASSERT_TRUE(ab_decode_control_packet(packet, size, &opcode, &decodedPayload, &decodedLen));
  EXPECT_EQ(opcode, AB_OP_HELLO);
  ASSERT_EQ(decodedLen, sizeof(payload));
  EXPECT_EQ(std::memcmp(decodedPayload, payload, sizeof(payload)), 0);

  uint8_t start[4];
  ASSERT_EQ(ab_encode_stream_start_payload(start, sizeof(start), AB_CODEC_MP3, 0, 0x1234), 4);
  EXPECT_EQ(start[0], AB_CODEC_MP3);
  EXPECT_EQ(start[1], 0);
  EXPECT_EQ(ab_get_u16_le(start + 2), 0x1234);
}

TEST(AudioBridgeProtocol, ControlPacketRejectsMalformedInput) {
  uint8_t packet[2] = {AB_OP_PING, 4};
  uint8_t opcode = 0;
  const uint8_t* payload = nullptr;
  size_t len = 0;
  EXPECT_FALSE(ab_decode_control_packet(packet, sizeof(packet), &opcode, &payload, &len));

  uint8_t payloadOut[AB_MAX_CONTROL_PAYLOAD + 1] = {};
  uint8_t out[AB_MAX_CONTROL_PACKET];
  EXPECT_EQ(ab_encode_control_packet(out, sizeof(out), AB_OP_PING, payloadOut, sizeof(payloadOut)), 0);
}

TEST(AudioBridgeProtocol, EventPacketsRoundTrip) {
  uint8_t packet[AB_MAX_EVENT_PACKET];

  size_t size = ab_encode_status_event(packet, sizeof(packet), AB_PROTOCOL_VERSION, AB_A2DP_CONNECTED, AB_ERROR_NONE);
  ASSERT_EQ(size, 8);
  uint8_t event = 0;
  const uint8_t* payload = nullptr;
  size_t len = 0;
  ASSERT_TRUE(ab_decode_event_packet(packet, size, &event, &payload, &len));
  EXPECT_EQ(event, AB_EVENT_STATUS);
  ASSERT_EQ(len, 6);
  EXPECT_EQ(ab_get_u16_le(payload), AB_PROTOCOL_VERSION);
  EXPECT_EQ(payload[2], AB_A2DP_CONNECTED);
  EXPECT_EQ(payload[3], AB_ERROR_NONE);
  EXPECT_EQ(ab_get_u16_le(payload + 4), 0);

  size = ab_encode_credit_event(packet, sizeof(packet), 0x0102);
  ASSERT_EQ(size, 4);
  ASSERT_TRUE(ab_decode_event_packet(packet, size, &event, &payload, &len));
  EXPECT_EQ(event, AB_EVENT_CREDIT);
  ASSERT_EQ(len, 2);
  EXPECT_EQ(ab_get_u16_le(payload), 0x0102);

  size = ab_encode_error_event(packet, sizeof(packet), AB_ERROR_DECODER, 3);
  ASSERT_EQ(size, 4);
  ASSERT_TRUE(ab_decode_event_packet(packet, size, &event, &payload, &len));
  EXPECT_EQ(event, AB_EVENT_ERROR);
  ASSERT_EQ(len, 2);
  EXPECT_EQ(payload[0], AB_ERROR_DECODER);
  EXPECT_EQ(payload[1], 3);

  size = ab_encode_pong_event(packet, sizeof(packet), 0xdeadbeefu);
  ASSERT_EQ(size, 6);
  ASSERT_TRUE(ab_decode_event_packet(packet, size, &event, &payload, &len));
  EXPECT_EQ(event, AB_EVENT_PONG);
  ASSERT_EQ(len, 4);
  EXPECT_EQ(ab_get_u32_le(payload), 0xdeadbeefu);

  size = ab_encode_position_event(packet, sizeof(packet), 0x1234, 0x01020304u);
  ASSERT_EQ(size, 10);
  ASSERT_TRUE(ab_decode_event_packet(packet, size, &event, &payload, &len));
  EXPECT_EQ(event, AB_EVENT_POSITION);
  ASSERT_EQ(len, 8);
  EXPECT_EQ(ab_get_u16_le(payload), 0x1234);
  EXPECT_EQ(ab_get_u16_le(payload + 2), 0);
  EXPECT_EQ(ab_get_u32_le(payload + 4), 0x01020304u);

  size = ab_encode_stream_done_event(packet, sizeof(packet), 0x1234, AB_DONE_EOS, 0x01020304u);
  ASSERT_EQ(size, 10);
  ASSERT_TRUE(ab_decode_event_packet(packet, size, &event, &payload, &len));
  EXPECT_EQ(event, AB_EVENT_STREAM_DONE);
  ASSERT_EQ(len, 8);
  EXPECT_EQ(ab_get_u16_le(payload), 0x1234);
  EXPECT_EQ(payload[2], AB_DONE_EOS);
  EXPECT_EQ(payload[3], 0);
  EXPECT_EQ(ab_get_u32_le(payload + 4), 0x01020304u);

  size = ab_encode_volume_event(packet, sizeof(packet), 60);
  ASSERT_EQ(size, 3);
  ASSERT_TRUE(ab_decode_event_packet(packet, size, &event, &payload, &len));
  EXPECT_EQ(event, AB_EVENT_VOLUME);
  ASSERT_EQ(len, 1);
  EXPECT_EQ(payload[0], 60);
  EXPECT_EQ(ab_encode_volume_event(packet, sizeof(packet), 101), 0);

  size = ab_encode_media_control_event(packet, sizeof(packet), AB_MEDIA_ACTION_NEXT);
  ASSERT_EQ(size, 3);
  ASSERT_TRUE(ab_decode_event_packet(packet, size, &event, &payload, &len));
  EXPECT_EQ(event, AB_EVENT_MEDIA_CONTROL);
  ASSERT_EQ(len, 1);
  EXPECT_EQ(payload[0], AB_MEDIA_ACTION_NEXT);
  EXPECT_EQ(ab_encode_media_control_event(packet, sizeof(packet), 0), 0);
  EXPECT_EQ(ab_encode_media_control_event(packet, sizeof(packet), 6), 0);
}

TEST(AudioBridgeProtocol, UuidBytesMatchCanonicalStrings) {
  // The first UUID in the 128-bit base is 0x0001 in the last two bytes of the wire order.
  EXPECT_EQ(AB_SERVICE_UUID_LE[12], 0x01);
  EXPECT_EQ(AB_SERVICE_UUID_LE[13], 0x00);
  EXPECT_EQ(AB_CONTROL_CHAR_UUID_LE[12], 0x02);
  EXPECT_EQ(AB_DATA_CHAR_UUID_LE[12], 0x03);
  EXPECT_EQ(AB_STATUS_CHAR_UUID_LE[12], 0x04);
  EXPECT_STREQ(AB_SERVICE_UUID, "7d9a0001-2c4b-4e8f-9a51-6b0f2d3c4e01");
}
