#include "audio/Mp3Metadata.h"

#include <HalStorage.h>
#include <Memory.h>

#include <algorithm>
#include <cstring>
#include <memory>

namespace audio {
namespace {

constexpr size_t kProbeBytes = 2048;
constexpr size_t kMaxId3TextBytes = 240;

uint32_t readBigEndian32(const uint8_t* data) {
  return (static_cast<uint32_t>(data[0]) << 24) | (static_cast<uint32_t>(data[1]) << 16) |
         (static_cast<uint32_t>(data[2]) << 8) | static_cast<uint32_t>(data[3]);
}

bool readAt(HalFile& file, const uint64_t offset, uint8_t* out, const size_t len) {
  if (!file.seek(static_cast<size_t>(offset))) return false;
  const int got = file.read(out, len);
  return got == static_cast<int>(len);
}

void parseId3v2Frames(HalFile& file, const uint64_t tagStart, const uint64_t tagEnd, const uint8_t majorVersion,
                      Mp3Metadata& out) {
  if (majorVersion < 3) return;
  uint64_t pos = tagStart;
  uint8_t header[10];
  uint8_t text[kMaxId3TextBytes];
  for (int frame = 0; frame < 64 && pos + sizeof(header) <= tagEnd; ++frame) {
    if (!readAt(file, pos, header, sizeof(header))) break;
    if (header[0] == 0) break;

    uint32_t frameSize = 0;
    if (majorVersion == 4) {
      if (!mp3::parseSyncSafe32(header + 4, frameSize)) break;
    } else {
      frameSize = readBigEndian32(header + 4);
    }
    if (frameSize == 0 || pos + sizeof(header) + frameSize > tagEnd) break;

    const bool title = std::memcmp(header, "TIT2", 4) == 0;
    const bool artist = std::memcmp(header, "TPE1", 4) == 0;
    if ((title && out.title.empty()) || (artist && out.artist.empty())) {
      const size_t readLen = std::min<size_t>(frameSize, sizeof(text));
      if (readAt(file, pos + sizeof(header), text, readLen)) {
        std::string decoded = mp3::decodeId3Text(text, readLen);
        if (!decoded.empty()) {
          if (title) {
            out.title = std::move(decoded);
          } else {
            out.artist = std::move(decoded);
          }
        }
      }
    }
    pos += sizeof(header) + frameSize;
  }
}

void readId3v1(HalFile& file, const uint64_t fileSize, Mp3Metadata& out) {
  if (fileSize < 128) return;
  uint8_t tag[128];
  if (!readAt(file, fileSize - 128, tag, sizeof(tag))) return;
  if (std::memcmp(tag, "TAG", 3) != 0) return;
  if (out.title.empty()) out.title = mp3::decodeLatin1(tag + 3, 30);
  if (out.artist.empty()) out.artist = mp3::decodeLatin1(tag + 33, 30);
}

}  // namespace

Mp3Metadata readMp3Metadata(const std::string& path) {
  Mp3Metadata metadata;
  HalFile file;
  if (!Storage.openFileForRead("AUD", path, file)) return metadata;
  const uint64_t fileSize = file.fileSize64();
  if (fileSize == 0) {
    file.close();
    return metadata;
  }

  uint64_t offset = 0;
  uint8_t header[10];
  for (int tag = 0; tag < 4 && offset + sizeof(header) <= fileSize; ++tag) {
    if (!readAt(file, offset, header, sizeof(header))) break;
    uint32_t tagSize = 0;
    if (!mp3::parseId3v2Header(header, tagSize)) break;
    const uint64_t frameEnd = std::min<uint64_t>(offset + sizeof(header) + tagSize, fileSize);
    parseId3v2Frames(file, offset + sizeof(header), frameEnd, header[3], metadata);
    offset = std::min<uint64_t>(offset + mp3::id3v2TagSpan(header), fileSize);
  }
  metadata.audioOffset = offset;

  readId3v1(file, fileSize, metadata);
  if (offset >= fileSize) {
    file.close();
    return metadata;
  }

  std::unique_ptr<uint8_t[]> probe = makeUniqueNoThrow<uint8_t[]>(kProbeBytes);
  if (!probe) {
    file.close();
    return metadata;
  }
  const size_t available = static_cast<size_t>(std::min<uint64_t>(kProbeBytes, fileSize - offset));
  if (!readAt(file, offset, probe.get(), available)) {
    file.close();
    return metadata;
  }

  mp3::FrameInfo frameInfo{};
  size_t frameOffset = 0;
  bool found = false;
  for (size_t i = 0; i + 4 <= available; ++i) {
    mp3::FrameInfo candidate{};
    if (!mp3::parseFrameHeader(probe.get() + i, candidate)) continue;
    const size_t next = i + candidate.frameLength;
    if (next + 4 <= available) {
      mp3::FrameInfo following{};
      if (!mp3::parseFrameHeader(probe.get() + next, following)) continue;
    }
    frameInfo = candidate;
    frameOffset = i;
    found = true;
    break;
  }
  if (!found) {
    file.close();
    return metadata;
  }
  metadata.audioOffset = offset + frameOffset;

  bool haveDuration = false;
  uint32_t durationMs = 0;
  const size_t xingOffset = frameOffset + 4 + frameInfo.sideInfoSize;
  if (xingOffset + 12 <= available && (std::memcmp(probe.get() + xingOffset, "Xing", 4) == 0 ||
                                       std::memcmp(probe.get() + xingOffset, "Info", 4) == 0)) {
    const uint32_t flags = readBigEndian32(probe.get() + xingOffset + 4);
    if ((flags & 0x01u) != 0) {
      const uint32_t frames = readBigEndian32(probe.get() + xingOffset + 8);
      haveDuration = mp3::durationFromFrames(frames, frameInfo.samplesPerFrame, frameInfo.sampleRate, durationMs);
    }
  }
  const size_t vbriOffset = frameOffset + 4 + 32;
  if (!haveDuration && vbriOffset + 18 <= available && std::memcmp(probe.get() + vbriOffset, "VBRI", 4) == 0) {
    const uint32_t frames = readBigEndian32(probe.get() + vbriOffset + 14);
    haveDuration = mp3::durationFromFrames(frames, frameInfo.samplesPerFrame, frameInfo.sampleRate, durationMs);
  }
  if (!haveDuration) {
    const uint64_t audioStart = offset + frameOffset;
    const uint64_t audioBytes = fileSize > audioStart ? fileSize - audioStart : 0;
    haveDuration = mp3::durationFromBytes(audioBytes, frameInfo.bitrateBps, durationMs);
  }

  metadata.durationMs = haveDuration ? durationMs : 0;
  metadata.hasDuration = haveDuration;
  file.close();
  return metadata;
}

}  // namespace audio
