#pragma once

#include <cstddef>
#include <cstdint>

// TXT reader progress.bin v2. Shared by TxtReaderActivity (writer/reader),
// BookProgress (reader) and AI conversations (a start offset after appending a
// turn), so a version or layout change cannot leave one copy behind.
//
// Little-endian layout:
//   0  magic u32            4  version u8         5  file size u32
//   9  viewport width i32   13 max lines i32      17 font id i32
//   21 screen margin i32    25 alignment u8       26 wrap u8
//   27 extra spacing u8     28 indent u8          29 compression f32
//   33 byte offset u64
namespace txtprogress {

inline constexpr uint32_t MAGIC = 0x54585450;  // "TXTP"
inline constexpr uint8_t VERSION = 2;
inline constexpr size_t BYTES = 41;
inline constexpr size_t FILE_SIZE_OFFSET = 5;
inline constexpr size_t COMPRESSION_OFFSET = 29;
inline constexpr size_t OFFSET_OFFSET = 33;

inline void putLe32(uint8_t* out, const size_t offset, const uint32_t value) {
  out[offset] = static_cast<uint8_t>(value);
  out[offset + 1] = static_cast<uint8_t>(value >> 8);
  out[offset + 2] = static_cast<uint8_t>(value >> 16);
  out[offset + 3] = static_cast<uint8_t>(value >> 24);
}

inline void putLe64(uint8_t* out, const size_t offset, const uint64_t value) {
  for (size_t i = 0; i < 8; ++i) out[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}

// A start-only record: the reader ignores the layout fields on load and
// re-paginates around the byte offset, but keep 1.0 line compression so a
// future reader that does use them starts from a sane value.
inline void encodeStart(uint8_t out[BYTES], const uint32_t fileSize, const uint64_t offset) {
  for (size_t i = 0; i < BYTES; ++i) out[i] = 0;
  putLe32(out, 0, MAGIC);
  out[4] = VERSION;
  putLe32(out, FILE_SIZE_OFFSET, fileSize);
  putLe32(out, COMPRESSION_OFFSET, 0x3F800000u);  // 1.0f
  putLe64(out, OFFSET_OFFSET, offset);
}

}  // namespace txtprogress
