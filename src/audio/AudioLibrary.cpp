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
  for (HalFile file = root.openNextFile(); file; file = root.openNextFile()) {
    if (entries.size() >= maxEntries) break;
    nameBuf[0] = '\0';
    file.getName(nameBuf, sizeof(nameBuf));
    if (nameBuf[0] == '\0' || nameBuf[0] == '.') continue;
    if (std::strcmp(nameBuf, "System Volume Information") == 0) continue;

    const bool isDirectory = file.isDirectory();
    if (!isDirectory && !hasMp3Extension(nameBuf)) continue;

    DirectoryEntry entry;
    entry.name = nameBuf;
    entry.path = joinPath(path, entry.name);
    entry.isDirectory = isDirectory;
    entries.push_back(std::move(entry));
  }
  root.close();
  sortDirectoryEntries(entries);
  return entries;
}

}  // namespace audio
