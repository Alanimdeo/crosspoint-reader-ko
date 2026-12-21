#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "NoteText.h"

// Notes are plain UTF-8 text files in /notes, shared by the on-device editor and the web editor.
namespace notes {

constexpr char DIRECTORY[] = "/notes";
constexpr size_t MAX_LISTED = 100;
constexpr size_t MAX_TITLE_BYTES = 60;

struct Entry {
  std::string name;   // file name inside DIRECTORY
  std::string title;  // first line; empty for a blank note
};

enum class LoadResult : uint8_t { Ok, Missing, TooLarge, NotText, NoMemory };

// Newest created first (by file name), at most MAX_LISTED.
std::vector<Entry> list();

// Reserves the full MAX_BYTES in `text`, so editing it never reallocates.
LoadResult load(const std::string& name, std::string& text);

// Replaces the note through a temp file. Creates the folder when needed.
bool save(const std::string& name, std::string_view text);

bool remove(const std::string& name);

// An unused "note-NNNN.txt".
std::string newName();

}  // namespace notes
