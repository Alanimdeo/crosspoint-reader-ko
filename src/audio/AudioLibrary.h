#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace audio {

inline constexpr const char* kMusicDirectory = "/Music";
// Song-file limit per directory; subfolders have their own smaller budget so
// they never displace songs from the 500-track listing.
inline constexpr size_t kMaxTracks = 500;
inline constexpr size_t kMaxDirectoryEntries = 100;

// Entries keep only their path: one string allocation per row instead of the
// separate path + basename pair, and callers derive the display name on render.
struct DirectoryEntry {
  std::string path;
  bool isDirectory = false;
};

inline char asciiLower(const char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

inline std::string_view baseName(const std::string_view path) {
  const size_t slash = path.rfind('/');
  return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

inline bool hasMp3Extension(const std::string_view name) {
  if (name.size() <= 4) return false;
  const std::string_view ext = name.substr(name.size() - 4);
  return ext[0] == '.' && asciiLower(ext[1]) == 'm' && asciiLower(ext[2]) == 'p' && asciiLower(ext[3]) == '3';
}

inline std::string trackTitle(const std::string_view filename) {
  const size_t slash = filename.rfind('/');
  const std::string_view base = slash == std::string_view::npos ? filename : filename.substr(slash + 1);
  const size_t dot = base.rfind('.');
  const std::string_view stem = dot == std::string_view::npos ? base : base.substr(0, dot);
  return std::string(stem);
}

inline bool trackNameLessView(const std::string_view a, const std::string_view b) {
  const size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; ++i) {
    const unsigned char ca = static_cast<unsigned char>(asciiLower(a[i]));
    const unsigned char cb = static_cast<unsigned char>(asciiLower(b[i]));
    if (ca != cb) return ca < cb;
  }
  return a.size() < b.size();
}

inline bool trackNameLess(const std::string& a, const std::string& b) { return trackNameLessView(a, b); }

inline bool trackNameMatchesQuery(const std::string_view name, const std::string_view query) {
  if (query.empty()) return true;
  if (query.size() > name.size()) return false;
  for (size_t i = 0; i + query.size() <= name.size(); ++i) {
    size_t j = 0;
    while (j < query.size() && asciiLower(name[i + j]) == asciiLower(query[j])) ++j;
    if (j == query.size()) return true;
  }
  return false;
}

inline void sortTrackNames(std::vector<std::string>& names) { std::sort(names.begin(), names.end(), trackNameLess); }

inline std::string joinPath(const std::string& directory, const std::string& name) {
  if (name.empty()) return directory.empty() ? "/" : directory;
  if (name.front() == '/') return name;
  if (directory.empty() || directory == "/") return "/" + name;
  if (directory.back() == '/') return directory + name;
  return directory + "/" + name;
}

inline std::string parentPath(std::string path) {
  if (path.empty() || path == "/") return "/";
  while (path.size() > 1 && path.back() == '/') path.pop_back();
  const size_t slash = path.rfind('/');
  if (slash == std::string::npos || slash == 0) return "/";
  return path.substr(0, slash);
}

inline bool isRootPath(const std::string& path) { return path.empty() || path == "/"; }

inline bool directoryEntryLess(const DirectoryEntry& a, const DirectoryEntry& b) {
  if (a.isDirectory != b.isDirectory) return a.isDirectory;
  return trackNameLessView(baseName(a.path), baseName(b.path));
}

inline void sortDirectoryEntries(std::vector<DirectoryEntry>& entries) {
  std::sort(entries.begin(), entries.end(), directoryEntryLess);
}

std::vector<DirectoryEntry> listDirectory(const std::string& path, size_t maxEntries = kMaxTracks);
// MP3 file paths only (no subfolders), sorted by filename, capped at maxEntries.
std::vector<std::string> listMp3Files(const std::string& path, size_t maxEntries);
// Recursively searches `root` for MP3 files whose filename contains `query`
// (ASCII case-insensitive). Stops at maxResults to bound memory use.
std::vector<DirectoryEntry> searchMp3Files(const std::string& root, const std::string& query,
                                           size_t maxResults = kMaxTracks);
// True when the directory contains at least one MP3 file. Scans with no
// vector allocation so callers can check before releasing existing state.
bool hasMp3File(const std::string& path);

}  // namespace audio
