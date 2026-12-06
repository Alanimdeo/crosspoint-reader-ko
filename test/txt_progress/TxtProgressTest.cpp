#include <gtest/gtest.h>

#include "activities/reader/TxtProgress.h"

namespace {
uint32_t readLe32(const uint8_t* data) {
  return uint32_t(data[0]) | (uint32_t(data[1]) << 8) | (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24);
}
uint64_t readLe64(const uint8_t* data) {
  uint64_t value = 0;
  for (size_t i = 0; i < 8; ++i) value |= uint64_t(data[i]) << (8 * i);
  return value;
}
}  // namespace

TEST(TxtProgress, LayoutMatchesTheReader) {
  uint8_t data[txtprogress::BYTES];
  txtprogress::encodeStart(data, 123456, 0x1122334455667788ULL);

  EXPECT_EQ(txtprogress::BYTES, 41u);
  EXPECT_EQ(readLe32(data), 0x54585450u);  // "TXTP"
  EXPECT_EQ(data[4], 2u);
  EXPECT_EQ(readLe32(data + 5), 123456u);
  EXPECT_EQ(readLe32(data + 29), 0x3F800000u);  // 1.0f line compression
  EXPECT_EQ(readLe64(data + 33), 0x1122334455667788ULL);
}

TEST(TxtProgress, StartRecordLeavesLayoutFieldsZero) {
  uint8_t data[txtprogress::BYTES];
  txtprogress::encodeStart(data, 1, 0);
  for (size_t i = 9; i < 29; ++i) {
    EXPECT_EQ(data[i], 0u) << "offset " << i;
  }
}
