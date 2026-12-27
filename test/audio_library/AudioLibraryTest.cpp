#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "audio/AudioLibrary.h"
#include "audio/Mp3Metadata.h"
#include "audio/PlayQueue.h"

TEST(AudioLibrary, RecognizesMp3Extensions) {
  EXPECT_TRUE(audio::hasMp3Extension("song.mp3"));
  EXPECT_TRUE(audio::hasMp3Extension("SONG.MP3"));
  EXPECT_TRUE(audio::hasMp3Extension("track.Mp3"));
  EXPECT_FALSE(audio::hasMp3Extension("song.mp3.bak"));
  EXPECT_FALSE(audio::hasMp3Extension(".mp3"));
  EXPECT_FALSE(audio::hasMp3Extension("song.wav"));
  EXPECT_FALSE(audio::hasMp3Extension("song"));
}

TEST(AudioLibrary, MakesTitleFromFilename) {
  EXPECT_EQ(audio::trackTitle("01 - Intro.mp3"), "01 - Intro");
  EXPECT_EQ(audio::trackTitle("no extension"), "no extension");
  EXPECT_EQ(audio::trackTitle("a.b.mp3"), "a.b");
  EXPECT_EQ(audio::trackTitle("/Music/Rock/song.mp3"), "song");
}

TEST(AudioLibrary, SortsCaseInsensitively) {
  std::vector<std::string> names = {"beta.mp3", "Alpha.mp3", "gamma.mp3", "alpha2.mp3"};
  audio::sortTrackNames(names);
  EXPECT_EQ(names, (std::vector<std::string>{"Alpha.mp3", "alpha2.mp3", "beta.mp3", "gamma.mp3"}));
}

TEST(AudioLibrary, HandlesPaths) {
  EXPECT_EQ(audio::joinPath("/Music", "Rock"), "/Music/Rock");
  EXPECT_EQ(audio::joinPath("/", "song.mp3"), "/song.mp3");
  EXPECT_EQ(audio::joinPath("/Music/", "song.mp3"), "/Music/song.mp3");
  EXPECT_EQ(audio::parentPath("/Music/Rock"), "/Music");
  EXPECT_EQ(audio::parentPath("/Music"), "/");
  EXPECT_EQ(audio::parentPath("/"), "/");
  EXPECT_TRUE(audio::isRootPath("/"));
}

TEST(AudioLibrary, MatchesSearchQueryCaseInsensitively) {
  EXPECT_TRUE(audio::trackNameMatchesQuery("01 - Yesterday.mp3", "yester"));
  EXPECT_TRUE(audio::trackNameMatchesQuery("01 - Yesterday.mp3", "YESTER"));
  EXPECT_TRUE(audio::trackNameMatchesQuery("사랑의 노래.mp3", "사랑"));
  EXPECT_FALSE(audio::trackNameMatchesQuery("01 - Yesterday.mp3", "beatles"));
  EXPECT_FALSE(audio::trackNameMatchesQuery("short.mp3", "a longer query"));
  EXPECT_TRUE(audio::trackNameMatchesQuery("anything.mp3", ""));
}

TEST(AudioLibrary, ExtractsBaseName) {
  EXPECT_EQ(audio::baseName("/Music/Rock/song.mp3"), "song.mp3");
  EXPECT_EQ(audio::baseName("song.mp3"), "song.mp3");
  EXPECT_EQ(audio::baseName("/"), "");
}

TEST(AudioLibrary, SortsDirectoriesBeforeFiles) {
  std::vector<audio::DirectoryEntry> entries = {
      {"/Music/b.mp3", false},
      {"/Music/Rock", true},
      {"/Music/a.mp3", false},
      {"/Music/Jazz", true},
  };
  audio::sortDirectoryEntries(entries);
  ASSERT_EQ(entries.size(), 4u);
  EXPECT_EQ(audio::baseName(entries[0].path), "Jazz");
  EXPECT_EQ(audio::baseName(entries[1].path), "Rock");
  EXPECT_EQ(audio::baseName(entries[2].path), "a.mp3");
  EXPECT_EQ(audio::baseName(entries[3].path), "b.mp3");
}

TEST(PlayQueue, NavigatesInNaturalOrder) {
  audio::PlayQueue queue;
  queue.add({"a.mp3"});
  queue.add({"b.mp3"});
  queue.add({"c.mp3"});
  queue.setCurrent(0);
  EXPECT_EQ(queue.nextIndex(false), 1);
  queue.setCurrent(2);
  EXPECT_EQ(queue.nextIndex(false), -1);
  EXPECT_EQ(queue.nextIndex(true), 0);
  queue.setCurrent(0);
  EXPECT_EQ(queue.previousIndex(false), -1);
  EXPECT_EQ(queue.previousIndex(true), 2);
}

TEST(PlayQueue, ShuffleVisitsEachItemOnceAndRestoresNaturalOrder) {
  audio::PlayQueue queue;
  for (int i = 0; i < 4; ++i) {
    const std::string n = std::to_string(i);
    queue.add({"track" + n + ".mp3"});
  }
  queue.setCurrent(1);
  queue.setShuffle(true, 12345u);
  EXPECT_TRUE(queue.shuffleEnabled());

  std::vector<bool> seen(4, false);
  int current = queue.currentIndex();
  seen[static_cast<size_t>(current)] = true;
  for (int step = 1; step < 4; ++step) {
    const int next = queue.nextIndex(false);
    ASSERT_GE(next, 0);
    EXPECT_FALSE(seen[static_cast<size_t>(next)]);
    seen[static_cast<size_t>(next)] = true;
    queue.setCurrent(next);
  }
  EXPECT_EQ(queue.nextIndex(false), -1);

  queue.setCurrent(1);
  queue.setShuffle(false, 0);
  EXPECT_FALSE(queue.shuffleEnabled());
  EXPECT_EQ(queue.nextIndex(false), 2);
}

TEST(PlayQueue, RemovesAndMovesWithoutBreakingCurrent) {
  audio::PlayQueue queue;
  queue.add({"a.mp3"});
  queue.add({"b.mp3"});
  queue.add({"c.mp3"});
  queue.setCurrent(1);
  EXPECT_TRUE(queue.move(1, 1));
  EXPECT_EQ(queue.currentIndex(), 2);
  EXPECT_EQ(queue.current()->path, "b.mp3");
  EXPECT_TRUE(queue.removeAt(0));
  EXPECT_EQ(queue.currentIndex(), 1);
  EXPECT_EQ(queue.current()->path, "b.mp3");
  EXPECT_TRUE(queue.removeAt(1));
  EXPECT_EQ(queue.size(), 1u);
  EXPECT_EQ(queue.currentIndex(), 0);
  EXPECT_EQ(queue.current()->path, "c.mp3");
}

TEST(PlayQueue, RemovesAllMatchingPaths) {
  audio::PlayQueue queue;
  queue.add({"a.mp3"});
  queue.add({"b.mp3"});
  queue.add({"a.mp3"});
  queue.setCurrent(1);
  EXPECT_EQ(queue.removeAllByPath("a.mp3"), 2);
  ASSERT_EQ(queue.size(), 1u);
  EXPECT_EQ(queue.current()->path, "b.mp3");
  EXPECT_EQ(queue.currentIndex(), 0);
}

// Mirrors the explorer crash fix: the queue is rebuilt in place (clear, then
// add moved paths, then setCurrent) instead of deep-copying every path into
// a temporary vector. Exercising clear()+add()+setCurrent()+shuffle rebuild
// here guards the sequence MusicActivity now relies on.
TEST(PlayQueue, RebuildsInPlaceAfterClear) {
  audio::PlayQueue queue;
  queue.add({"/Music/old1.mp3"});
  queue.add({"/Music/old2.mp3"});
  queue.setCurrent(0);
  queue.setShuffle(true, 7u);
  ASSERT_TRUE(queue.shuffleEnabled());

  queue.clear();
  EXPECT_TRUE(queue.empty());
  EXPECT_EQ(queue.currentIndex(), -1);

  std::vector<std::string> paths = {"/Music/a longer path with spaces.mp3", "/Music/b.mp3", "/Music/c.mp3"};
  for (auto& path : paths) queue.add(audio::QueueItem{std::move(path)});
  EXPECT_EQ(queue.size(), 3u);
  EXPECT_TRUE(queue.setCurrent(2));
  EXPECT_EQ(queue.current()->path, "/Music/c.mp3");

  queue.setShuffle(true, 42u);
  EXPECT_TRUE(queue.shuffleEnabled());
  EXPECT_EQ(queue.currentIndex(), 2);
  // Shuffled playback must visit every other index exactly once, then stop.
  bool visited[3] = {false, false, true};
  for (int step = 0; step < 2; ++step) {
    const int next = queue.nextIndex(false);
    ASSERT_GE(next, 0);
    ASSERT_LT(next, 3);
    EXPECT_FALSE(visited[next]);
    visited[next] = true;
    queue.setCurrent(next);
  }
  EXPECT_TRUE(visited[0] && visited[1] && visited[2]);
  EXPECT_EQ(queue.nextIndex(false), -1);
}

TEST(Mp3Metadata, DecodesTextEncodings) {
  const uint8_t latin[] = {0, 'C', 'a', 'f', 0xE9};
  EXPECT_EQ(audio::mp3::decodeId3Text(latin, sizeof(latin)), "Café");

  const uint8_t utf8[] = {3, 'T', 'i', 0xED, 0x95, 0x9C};
  EXPECT_EQ(audio::mp3::decodeId3Text(utf8, sizeof(utf8)), "Ti한");

  const uint8_t utf16le[] = {1, 0xFF, 0xFE, 'H', 0, 'i', 0};
  EXPECT_EQ(audio::mp3::decodeId3Text(utf16le, sizeof(utf16le)), "Hi");
}

TEST(Mp3Metadata, ParsesId3HeaderAndFrame) {
  const uint8_t id3[10] = {'I', 'D', '3', 3, 0, 0, 0, 0, 0, 10};
  uint32_t tagSize = 0;
  EXPECT_TRUE(audio::mp3::parseId3v2Header(id3, tagSize));
  EXPECT_EQ(tagSize, 10u);
  EXPECT_EQ(audio::mp3::id3v2TagSpan(id3), 20u);

  const uint8_t id3v24Footer[10] = {'I', 'D', '3', 4, 0, 0x10, 0, 0, 0, 10};
  EXPECT_EQ(audio::mp3::id3v2TagSpan(id3v24Footer), 30u);

  const uint8_t notId3[10] = {'I', 'D', '4', 3, 0, 0, 0, 0, 0, 10};
  EXPECT_EQ(audio::mp3::id3v2TagSpan(notId3), 0u);

  const uint8_t frame[4] = {0xFF, 0xFB, 0x90, 0x00};
  audio::mp3::FrameInfo info{};
  EXPECT_TRUE(audio::mp3::parseFrameHeader(frame, info));
  EXPECT_EQ(info.bitrateBps, 128000u);
  EXPECT_EQ(info.sampleRate, 44100u);
  EXPECT_EQ(info.samplesPerFrame, 1152u);
  EXPECT_EQ(info.frameLength, 417u);
  EXPECT_EQ(info.sideInfoSize, 32u);

  uint32_t durationMs = 0;
  EXPECT_TRUE(audio::mp3::durationFromFrames(100, 1152, 44100, durationMs));
  EXPECT_EQ(durationMs, 2612u);
  EXPECT_TRUE(audio::mp3::durationFromBytes(128000u, 128000u, durationMs));
  EXPECT_EQ(durationMs, 8000u);
}

namespace {

std::vector<uint8_t> makeId3Tag(const uint8_t version, const uint8_t flags, const uint32_t payloadSize) {
  const bool hasFooter = version >= 4 && (flags & 0x10u) != 0;
  std::vector<uint8_t> tag(10 + payloadSize + (hasFooter ? 10 : 0), 0);
  tag[0] = 'I';
  tag[1] = 'D';
  tag[2] = '3';
  tag[3] = version;
  tag[4] = 0;
  tag[5] = flags;
  tag[6] = static_cast<uint8_t>((payloadSize >> 21) & 0x7fu);
  tag[7] = static_cast<uint8_t>((payloadSize >> 14) & 0x7fu);
  tag[8] = static_cast<uint8_t>((payloadSize >> 7) & 0x7fu);
  tag[9] = static_cast<uint8_t>(payloadSize & 0x7fu);
  return tag;
}

std::filesystem::path writeTempMp3(const std::vector<uint8_t>& bytes) {
  const auto path = std::filesystem::temp_directory_path() / "crosspoint_audio_offset_test.mp3";
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return path;
}

}  // namespace

TEST(Mp3Metadata, FindsAudioOffsetAfterMultipleId3Tags) {
  std::vector<uint8_t> bytes = makeId3Tag(3, 0, 10);
  const auto second = makeId3Tag(4, 0x10, 10);
  bytes.insert(bytes.end(), second.begin(), second.end());
  const size_t padding = 2;
  bytes.insert(bytes.end(), padding, 0);
  const size_t frameOffset = bytes.size();
  const uint8_t frame[4] = {0xFF, 0xFB, 0x90, 0x00};
  bytes.insert(bytes.end(), frame, frame + 4);
  bytes.resize(frameOffset + 417, 0);
  bytes.insert(bytes.end(), frame, frame + 4);

  const auto path = writeTempMp3(bytes);
  const auto metadata = audio::readMp3Metadata(path.string());
  std::filesystem::remove(path);
  EXPECT_EQ(metadata.audioOffset, frameOffset);
  EXPECT_TRUE(metadata.hasDuration);
  EXPECT_GT(metadata.durationMs, 0u);
}

TEST(Mp3Metadata, AudioOffsetFallsBackToId3TagEndWithoutFrame) {
  auto bytes = makeId3Tag(3, 0, 10);
  bytes.resize(bytes.size() + 100, 0);
  const auto path = writeTempMp3(bytes);
  const auto metadata = audio::readMp3Metadata(path.string());
  std::filesystem::remove(path);
  EXPECT_EQ(metadata.audioOffset, 20u);
}
