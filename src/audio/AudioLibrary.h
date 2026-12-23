#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace audio {

inline constexpr const char* kMusicDirectory = "/Music";
inline constexpr size_t kMaxTracks = 200;

struct DirectoryEntry {
  std::string path;
  std::string name;
  bool isDirectory = false;
};

inline char asciiLower(const char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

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

inline bool trackNameLess(const std::string& a, const std::string& b) {
  const size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; ++i) {
    const unsigned char ca = static_cast<unsigned char>(asciiLower(a[i]));
    const unsigned char cb = static_cast<unsigned char>(asciiLower(b[i]));
    if (ca != cb) return ca < cb;
  }
  return a.size() < b.size();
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
  return trackNameLess(a.name, b.name);
}

inline void sortDirectoryEntries(std::vector<DirectoryEntry>& entries) {
  std::sort(entries.begin(), entries.end(), directoryEntryLess);
}

std::vector<DirectoryEntry> listDirectory(const std::string& path, size_t maxEntries = kMaxTracks);

}  // namespace audio
