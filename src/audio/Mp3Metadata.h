#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace audio {

struct Mp3Metadata {
  std::string title;
  std::string artist;
  uint32_t durationMs = 0;
  bool hasDuration = false;
  // Byte offset where streaming should start: the first MPEG frame after
  // leading ID3v2 tag(s), or the end of those tags if no frame was found in
  // the probe window (0 when no leading tag exists).
  uint64_t audioOffset = 0;
};

namespace mp3 {

struct FrameInfo {
  uint8_t versionBits = 0;
  uint32_t bitrateBps = 0;
  uint32_t sampleRate = 0;
  uint32_t frameLength = 0;
  uint32_t samplesPerFrame = 0;
  uint8_t sideInfoSize = 0;
};

inline void appendUtf8(std::string& out, const uint32_t cp) {
  if (cp <= 0x7Fu) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFu) {
    out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0xFFFFu) {
    out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else {
    out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

inline std::string trimText(std::string value) {
  while (!value.empty() && (value.back() == '\0' || value.back() == ' ' || value.back() == '\r' ||
                            value.back() == '\n' || value.back() == '\t')) {
    value.pop_back();
  }
  return value;
}

inline std::string decodeLatin1(const uint8_t* data, const size_t len) {
  std::string out;
  if (data == nullptr) return out;
  out.reserve(len);
  for (size_t i = 0; i < len && data[i] != 0; ++i) appendUtf8(out, data[i]);
  return trimText(std::move(out));
}

// ID3 text frame payload: encoding byte followed by text. Supports the three
// encodings used by MP3 tags: ISO-8859-1, UTF-16 with/without BOM, UTF-8.
inline std::string decodeId3Text(const uint8_t* data, const size_t len) {
  if (data == nullptr || len == 0) return {};
  const uint8_t encoding = data[0];
  const uint8_t* payload = data + 1;
  const size_t payloadLen = len - 1;

  if (encoding == 0) return decodeLatin1(payload, payloadLen);
  if (encoding == 3) {
    std::string out;
    out.reserve(payloadLen);
    for (size_t i = 0; i < payloadLen && payload[i] != 0; ++i) out.push_back(static_cast<char>(payload[i]));
    return trimText(std::move(out));
  }
  if (encoding != 1 && encoding != 2) return {};

  bool littleEndian = encoding == 1;
  size_t start = 0;
  if (payloadLen >= 2) {
    if (payload[0] == 0xFF && payload[1] == 0xFE) {
      littleEndian = true;
      start = 2;
    } else if (payload[0] == 0xFE && payload[1] == 0xFF) {
      littleEndian = false;
      start = 2;
    }
  }
  std::string out;
  for (size_t i = start; i + 1 < payloadLen; i += 2) {
    const uint16_t unit = littleEndian ? static_cast<uint16_t>(payload[i] | (payload[i + 1] << 8))
                                       : static_cast<uint16_t>((payload[i] << 8) | payload[i + 1]);
    if (unit == 0) break;
    uint32_t cp = unit;
    if (unit >= 0xD800u && unit <= 0xDBFFu && i + 3 < payloadLen) {
      const uint16_t low = littleEndian ? static_cast<uint16_t>(payload[i + 2] | (payload[i + 3] << 8))
                                        : static_cast<uint16_t>((payload[i + 2] << 8) | payload[i + 3]);
      if (low >= 0xDC00u && low <= 0xDFFFu) {
        cp = 0x10000u + ((static_cast<uint32_t>(unit) - 0xD800u) << 10) + (low - 0xDC00u);
        i += 2;
      }
    }
    appendUtf8(out, cp);
  }
  return trimText(std::move(out));
}

inline bool parseSyncSafe32(const uint8_t* data, uint32_t& out) {
  if (data == nullptr) return false;
  if ((data[0] | data[1] | data[2] | data[3]) & 0x80u) return false;
  out = (static_cast<uint32_t>(data[0]) << 21) | (static_cast<uint32_t>(data[1]) << 14) |
        (static_cast<uint32_t>(data[2]) << 7) | static_cast<uint32_t>(data[3]);
  return true;
}

inline bool parseId3v2Header(const uint8_t* header, uint32_t& tagSize) {
  if (header == nullptr || header[0] != 'I' || header[1] != 'D' || header[2] != '3') return false;
  if (header[3] == 0xFF || header[4] == 0xFF) return false;
  return parseSyncSafe32(header + 6, tagSize);
}

// Total bytes occupied by one ID3v2 tag including its 10-byte header and an
// optional ID3v2.4 footer. Returns 0 when the header is not a valid ID3v2 tag.
inline uint64_t id3v2TagSpan(const uint8_t* header) {
  uint32_t tagSize = 0;
  if (!parseId3v2Header(header, tagSize)) return 0;
  const bool hasFooter = header[3] >= 4 && (header[5] & 0x10u) != 0;
  return 10ull + static_cast<uint64_t>(tagSize) + (hasFooter ? 10ull : 0ull);
}

inline bool parseFrameHeader(const uint8_t* h, FrameInfo& out) {
  if (h == nullptr || h[0] != 0xFF || (h[1] & 0xE0u) != 0xE0u) return false;
  const uint8_t versionBits = (h[1] >> 3) & 0x03u;
  const uint8_t layerBits = (h[1] >> 1) & 0x03u;
  if (versionBits == 1 || layerBits != 1) return false;  // MPEG Layer III only.

  const uint8_t bitrateIndex = (h[2] >> 4) & 0x0Fu;
  const uint8_t sampleRateIndex = (h[2] >> 2) & 0x03u;
  const uint8_t padding = (h[2] >> 1) & 0x01u;
  if (bitrateIndex == 0 || bitrateIndex == 15 || sampleRateIndex == 3) return false;

  static constexpr uint16_t kMpeg1Layer3Bitrates[16] = {0,   32,  40,  48,  56,  64,  80,  96,
                                                        112, 128, 160, 192, 224, 256, 320, 0};
  static constexpr uint16_t kMpeg2Layer3Bitrates[16] = {0,  8,  16, 24,  32,  40,  48,  56,
                                                        64, 80, 96, 112, 128, 144, 160, 0};
  static constexpr uint32_t kMpeg1SampleRates[3] = {44100, 48000, 32000};
  static constexpr uint32_t kMpeg2SampleRates[3] = {22050, 24000, 16000};
  static constexpr uint32_t kMpeg25SampleRates[3] = {11025, 12000, 8000};

  const bool mpeg1 = versionBits == 3;
  const uint32_t bitrateKbps = mpeg1 ? kMpeg1Layer3Bitrates[bitrateIndex] : kMpeg2Layer3Bitrates[bitrateIndex];
  const uint32_t sampleRate =
      mpeg1 ? kMpeg1SampleRates[sampleRateIndex]
            : (versionBits == 2 ? kMpeg2SampleRates[sampleRateIndex] : kMpeg25SampleRates[sampleRateIndex]);
  if (bitrateKbps == 0 || sampleRate == 0) return false;

  out.versionBits = versionBits;
  out.bitrateBps = bitrateKbps * 1000u;
  out.sampleRate = sampleRate;
  out.samplesPerFrame = mpeg1 ? 1152u : 576u;
  out.frameLength = (out.samplesPerFrame / 8u) * out.bitrateBps / sampleRate + padding;
  const bool mono = ((h[3] >> 6) & 0x03u) == 3;
  out.sideInfoSize = static_cast<uint8_t>(mpeg1 ? (mono ? 17 : 32) : (mono ? 9 : 17));
  return out.frameLength > 0;
}

inline bool durationFromFrames(const uint32_t frames, const uint32_t samplesPerFrame, const uint32_t sampleRate,
                               uint32_t& durationMs) {
  if (frames == 0 || samplesPerFrame == 0 || sampleRate == 0) return false;
  const uint64_t value = static_cast<uint64_t>(frames) * samplesPerFrame * 1000ull / sampleRate;
  if (value == 0 || value > 0xFFFFFFFFull) return false;
  durationMs = static_cast<uint32_t>(value);
  return true;
}

inline bool durationFromBytes(const uint64_t audioBytes, const uint32_t bitrateBps, uint32_t& durationMs) {
  if (audioBytes == 0 || bitrateBps == 0) return false;
  const uint64_t value = audioBytes * 8ull * 1000ull / bitrateBps;
  if (value == 0 || value > 0xFFFFFFFFull) return false;
  durationMs = static_cast<uint32_t>(value);
  return true;
}

}  // namespace mp3

// Reads ID3 title/artist and estimates duration from the MP3 header without
// scanning the whole file. Opens its own read handle; missing/unreadable files
// return an empty result.
Mp3Metadata readMp3Metadata(const std::string& path);

}  // namespace audio
