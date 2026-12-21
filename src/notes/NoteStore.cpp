#include "NoteStore.h"

#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace notes {
namespace {

constexpr char TEMP_SUFFIX[] = ".tmp";
constexpr char NAME_PREFIX[] = "note-";
constexpr size_t RESERVED_BYTES = MAX_BYTES + 1;

std::string pathOf(const std::string_view name) {
  std::string path;
  path.reserve(sizeof(DIRECTORY) + name.size() + sizeof(TEMP_SUFFIX));
  path = DIRECTORY;
  path += '/';
  path += name;
  return path;
}

// A power cut between replaceFile()'s remove and rename leaves only the temp file: put it back.
bool recoverTemp(const std::string& tempName, std::string& name) {
  constexpr size_t SUFFIX_LENGTH = sizeof(TEMP_SUFFIX) - 1;
  if (tempName.size() <= SUFFIX_LENGTH ||
      tempName.compare(tempName.size() - SUFFIX_LENGTH, SUFFIX_LENGTH, TEMP_SUFFIX) != 0) {
    return false;
  }
  name = tempName.substr(0, tempName.size() - SUFFIX_LENGTH);
  if (!isNoteName(name)) return false;
  const std::string path = pathOf(name);
  if (Storage.exists(path.c_str())) return false;
  return Storage.rename(pathOf(tempName).c_str(), path.c_str());
}

std::string readTitle(const std::string& name) {
  // Blank lines may precede the title; a title further down than this shows as blank.
  char head[160];
  const size_t length = Storage.readFileToBuffer(pathOf(name).c_str(), head, sizeof(head));
  const std::string_view text(head, utf8SafeTruncateBuffer(head, static_cast<int>(length)));
  return isEditableText(text) ? titleOf(text, MAX_TITLE_BYTES) : name;
}

}  // namespace

std::vector<Entry> list() {
  std::vector<Entry> entries;
  if (!Storage.exists(DIRECTORY)) return entries;
  {
    const auto files = Storage.listFiles(DIRECTORY);
    entries.reserve(std::min(files.size(), MAX_LISTED));
    for (const auto& file : files) {
      std::string name = file.c_str();
      if (!isNoteName(name)) {
        std::string recovered;
        if (!recoverTemp(name, recovered)) continue;
        name = std::move(recovered);
      }
      const auto above = [&name](const Entry& entry) { return entry.name > name; };
      const auto position = std::partition_point(entries.begin(), entries.end(), above) - entries.begin();
      if (entries.size() == MAX_LISTED) {
        if (position == static_cast<std::ptrdiff_t>(MAX_LISTED)) continue;
        entries.pop_back();
      }
      entries.insert(entries.begin() + position, {std::move(name), {}});
    }
  }  // the file list is freed before the titles are read
  for (auto& entry : entries) entry.title = readTitle(entry.name);
  return entries;
}

LoadResult load(const std::string& name, std::string& text) {
  text.clear();
  // std::string growth aborts on failure, so check for the whole buffer first.
  if (text.capacity() < RESERVED_BYTES) {
    if (HalMemory::getDefaultHeap().largestBlockBytes < RESERVED_BYTES + 512) {
      LOG_ERR("NOTE", "OOM: note buffer (%u bytes)", static_cast<unsigned>(RESERVED_BYTES));
      return LoadResult::NoMemory;
    }
    text.reserve(RESERVED_BYTES);
  }
  if (name.empty()) return LoadResult::Ok;

  const std::string path = pathOf(name);
  if (!isNoteName(name) || !Storage.exists(path.c_str())) return LoadResult::Missing;
  HalFile file;
  if (!Storage.openFileForRead("NOTE", path, file) || file.isDirectory()) return LoadResult::Missing;
  const size_t size = file.fileSize();
  if (size > MAX_BYTES) return LoadResult::TooLarge;
  text.resize(size);
  if (size > 0 && file.read(text.data(), size) != static_cast<int>(size)) {
    LOG_ERR("NOTE", "Short read: %s", path.c_str());
    text.clear();
    return LoadResult::Missing;
  }
  if (!isEditableText(text)) {
    text.clear();
    return LoadResult::NotText;
  }
  normalizeText(text);
  return LoadResult::Ok;
}

bool save(const std::string& name, const std::string_view text) {
  if (!isNoteName(name) || text.size() > MAX_BYTES) return false;
  if (!Storage.ensureDirectoryExists(DIRECTORY)) {
    LOG_ERR("NOTE", "Cannot create %s", DIRECTORY);
    return false;
  }
  const std::string path = pathOf(name);
  const std::string temp = path + TEMP_SUFFIX;
  HalFile file;
  bool written = Storage.openFileForWrite("NOTE", temp, file);
  if (written) {
    written = text.empty() || file.write(reinterpret_cast<const uint8_t*>(text.data()), text.size()) == text.size();
    written = file.close() && written;
  }
  if (!written || !Storage.replaceFile(temp.c_str(), path.c_str())) {
    LOG_ERR("NOTE", "Cannot save %s", path.c_str());
    // After a failed replace the temp file may be the only copy; list() restores it.
    if (!written) Storage.remove(temp.c_str());
    return false;
  }
  return true;
}

bool remove(const std::string& name) {
  if (!isNoteName(name)) return false;
  const std::string path = pathOf(name);
  // A leftover temp file would bring the note back on the next list().
  const std::string temp = path + TEMP_SUFFIX;
  if (Storage.exists(temp.c_str())) Storage.remove(temp.c_str());
  return Storage.remove(path.c_str());
}

std::string newName() {
  unsigned highest = 0;
  for (const auto& file : Storage.listFiles(DIRECTORY)) {
    if (strncmp(file.c_str(), NAME_PREFIX, sizeof(NAME_PREFIX) - 1) != 0) continue;
    highest = std::max(highest, static_cast<unsigned>(strtoul(file.c_str() + sizeof(NAME_PREFIX) - 1, nullptr, 10)));
  }
  char name[24];
  // The listing is capped, so a higher name may exist beyond it.
  do {
    snprintf(name, sizeof(name), "%s%04u.txt", NAME_PREFIX, ++highest);
  } while (Storage.exists(pathOf(name).c_str()));
  return name;
}

}  // namespace notes
