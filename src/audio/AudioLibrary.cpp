#include "audio/AudioLibrary.h"

#include <HalStorage.h>

#include <cstring>

namespace audio {

std::vector<DirectoryEntry> listDirectory(const std::string& path, const size_t maxEntries) {
  std::vector<DirectoryEntry> entries;
  if (path.empty() || maxEntries == 0) return entries;

  HalFile root = Storage.open(path.c_str());
  if (!root || !root.isDirectory()) return entries;
  root.rewindDirectory();

  char nameBuf[256];
  size_t fileCount = 0;
  size_t directoryCount = 0;
  for (HalFile file = root.openNextFile(); file; file = root.openNextFile()) {
    if (fileCount >= maxEntries && directoryCount >= kMaxDirectoryEntries) break;
    nameBuf[0] = '\0';
    file.getName(nameBuf, sizeof(nameBuf));
    if (nameBuf[0] == '\0' || nameBuf[0] == '.') continue;
    if (std::strcmp(nameBuf, "System Volume Information") == 0) continue;

    const bool isDirectory = file.isDirectory();
    if (isDirectory) {
      if (directoryCount >= kMaxDirectoryEntries) continue;
      ++directoryCount;
    } else {
      if (!hasMp3Extension(nameBuf) || fileCount >= maxEntries) continue;
      ++fileCount;
    }

    DirectoryEntry entry;
    entry.path = joinPath(path, nameBuf);
    entry.isDirectory = isDirectory;
    entries.push_back(std::move(entry));
  }
  root.close();
  sortDirectoryEntries(entries);
  return entries;
}

std::vector<std::string> listMp3Files(const std::string& path, const size_t maxEntries) {
  std::vector<std::string> files;
  if (path.empty() || maxEntries == 0) return files;

  HalFile root = Storage.open(path.c_str());
  if (!root || !root.isDirectory()) return files;
  root.rewindDirectory();

  char nameBuf[256];
  for (HalFile file = root.openNextFile(); file && files.size() < maxEntries; file = root.openNextFile()) {
    nameBuf[0] = '\0';
    file.getName(nameBuf, sizeof(nameBuf));
    if (nameBuf[0] == '\0' || nameBuf[0] == '.') continue;
    if (std::strcmp(nameBuf, "System Volume Information") == 0) continue;
    if (file.isDirectory() || !hasMp3Extension(nameBuf)) continue;
    files.push_back(joinPath(path, nameBuf));
  }
  root.close();
  std::sort(files.begin(), files.end(), trackNameLess);
  return files;
}

static void searchMp3Directory(const std::string& directory, const std::string& query,
                               std::vector<DirectoryEntry>& results, const size_t maxResults, const int depth) {
  constexpr int kMaxSearchDepth = 8;
  if (depth > kMaxSearchDepth || results.size() >= maxResults) return;

  HalFile root = Storage.open(directory.c_str());
  if (!root || !root.isDirectory()) return;
  root.rewindDirectory();

  std::vector<std::string> subdirs;
  char nameBuf[256];
  while (results.size() < maxResults) {
    HalFile file = root.openNextFile();
    if (!file) break;
    nameBuf[0] = '\0';
    file.getName(nameBuf, sizeof(nameBuf));
    if (nameBuf[0] == '\0' || nameBuf[0] == '.') continue;
    if (std::strcmp(nameBuf, "System Volume Information") == 0) continue;
    if (file.isDirectory()) {
      if (subdirs.size() < kMaxDirectoryEntries) subdirs.push_back(joinPath(directory, nameBuf));
      continue;
    }
    if (!hasMp3Extension(nameBuf) || !trackNameMatchesQuery(nameBuf, query)) continue;
    DirectoryEntry entry;
    entry.path = joinPath(directory, nameBuf);
    entry.isDirectory = false;
    results.push_back(std::move(entry));
  }
  root.close();

  for (const auto& subdir : subdirs) {
    if (results.size() >= maxResults) break;
    searchMp3Directory(subdir, query, results, maxResults, depth + 1);
  }
}

std::vector<DirectoryEntry> searchMp3Files(const std::string& root, const std::string& query, const size_t maxResults) {
  std::vector<DirectoryEntry> results;
  if (root.empty() || query.empty() || maxResults == 0) return results;
  searchMp3Directory(root, query, results, maxResults, 0);
  sortDirectoryEntries(results);
  return results;
}

bool hasMp3File(const std::string& path) {
  if (path.empty()) return false;
  HalFile root = Storage.open(path.c_str());
  if (!root || !root.isDirectory()) return false;
  root.rewindDirectory();

  char nameBuf[256];
  bool found = false;
  for (HalFile file = root.openNextFile(); file; file = root.openNextFile()) {
    nameBuf[0] = '\0';
    file.getName(nameBuf, sizeof(nameBuf));
    if (nameBuf[0] == '\0' || nameBuf[0] == '.') continue;
    if (std::strcmp(nameBuf, "System Volume Information") == 0) continue;
    if (!file.isDirectory() && hasMp3Extension(nameBuf)) {
      found = true;
      break;
    }
  }
  root.close();
  return found;
}

}  // namespace audio
