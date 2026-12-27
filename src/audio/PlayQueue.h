#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace audio {

struct QueueItem {
  std::string path;
};

enum class RepeatMode : uint8_t { Off, All, One };

inline RepeatMode nextRepeatMode(const RepeatMode mode) {
  switch (mode) {
    case RepeatMode::Off:
      return RepeatMode::All;
    case RepeatMode::All:
      return RepeatMode::One;
    case RepeatMode::One:
      return RepeatMode::Off;
  }
  return RepeatMode::Off;
}

// Playback order over a natural (display) queue. Shuffle never changes the
// displayed order; it keeps a separate index order so turning shuffle off
// restores the queue the user built.
class PlayQueue {
 public:
  void clear() {
    items_.clear();
    currentIndex_ = -1;
    shuffleOrder_.clear();
    shufflePos_ = -1;
  }

  size_t size() const { return items_.size(); }
  bool empty() const { return items_.empty(); }
  const std::vector<QueueItem>& items() const { return items_; }

  int currentIndex() const { return currentIndex_; }
  bool hasCurrent() const { return currentIndex_ >= 0 && currentIndex_ < static_cast<int>(items_.size()); }
  const QueueItem* current() const { return hasCurrent() ? &items_[static_cast<size_t>(currentIndex_)] : nullptr; }

  bool setCurrent(const int index) {
    if (index < 0 || index >= static_cast<int>(items_.size())) return false;
    currentIndex_ = index;
    syncShufflePos();
    return true;
  }

  void replaceWith(std::vector<QueueItem> newItems, const int startIndex) {
    items_ = std::move(newItems);
    if (items_.empty()) {
      currentIndex_ = -1;
    } else if (startIndex >= 0 && startIndex < static_cast<int>(items_.size())) {
      currentIndex_ = startIndex;
    } else {
      currentIndex_ = 0;
    }
    if (shuffleEnabled_) {
      rebuildShuffle();
    } else {
      shuffleOrder_.clear();
      shufflePos_ = -1;
    }
  }

  // Reserves room for count items so bulk rebuilds grow the storage once
  // instead of through repeated doubling reallocations. No-op when the
  // retained capacity (kept across clear()) already covers count.
  void reserve(const size_t count) {
    items_.reserve(count);
    if (shuffleEnabled_) shuffleOrder_.reserve(count);
  }

  int add(QueueItem item) {
    items_.push_back(std::move(item));
    const int index = static_cast<int>(items_.size()) - 1;
    if (shuffleEnabled_) shuffleOrder_.push_back(index);
    return index;
  }

  // Removing the current item advances the selection to the next remaining
  // item (or the previous last item); it never starts playback by itself.
  bool removeAt(const int index) {
    if (index < 0 || index >= static_cast<int>(items_.size())) return false;
    const int removedShufflePos = shufflePositionOf(index);
    const bool removingCurrent = currentIndex_ == index;
    items_.erase(items_.begin() + index);

    if (removingCurrent) {
      if (items_.empty()) {
        currentIndex_ = -1;
      } else {
        currentIndex_ = std::min(index, static_cast<int>(items_.size()) - 1);
      }
    } else if (currentIndex_ > index) {
      --currentIndex_;
    }

    if (shuffleEnabled_) {
      shuffleOrder_.erase(std::remove(shuffleOrder_.begin(), shuffleOrder_.end(), index), shuffleOrder_.end());
      for (int& value : shuffleOrder_) {
        if (value > index) --value;
      }
      if (shufflePos_ >= 0) {
        if (removedShufflePos == shufflePos_) {
          shufflePos_ = shuffleOrder_.empty() ? -1 : std::min(shufflePos_, static_cast<int>(shuffleOrder_.size()) - 1);
        } else if (removedShufflePos >= 0 && removedShufflePos < shufflePos_) {
          --shufflePos_;
        }
      }
      if (shuffleOrder_.size() != items_.size()) rebuildShuffle();
      syncShufflePos();
    }
    return true;
  }

  int removeAllByPath(const std::string& path) {
    int removed = 0;
    for (int i = static_cast<int>(items_.size()) - 1; i >= 0; --i) {
      if (items_[static_cast<size_t>(i)].path == path) {
        removeAt(i);
        ++removed;
      }
    }
    return removed;
  }

  bool move(const int index, const int delta) {
    if (index < 0 || index >= static_cast<int>(items_.size())) return false;
    const int target = index + delta;
    if (target < 0 || target >= static_cast<int>(items_.size()) || target == index) return false;
    std::swap(items_[static_cast<size_t>(index)], items_[static_cast<size_t>(target)]);
    if (currentIndex_ == index) {
      currentIndex_ = target;
    } else if (currentIndex_ == target) {
      currentIndex_ = index;
    }
    if (shuffleEnabled_) {
      for (int& value : shuffleOrder_) {
        if (value == index) {
          value = target;
        } else if (value == target) {
          value = index;
        }
      }
    }
    return true;
  }

  bool shuffleEnabled() const { return shuffleEnabled_; }

  void setShuffle(const bool enabled, const uint32_t seed) {
    shuffleEnabled_ = enabled;
    shuffleSeed_ = seed;
    if (enabled) {
      rebuildShuffle();
    } else {
      shuffleOrder_.clear();
      shufflePos_ = -1;
    }
  }

  // Returns the next item index without changing the current pointer. With
  // wrap=false, returns -1 at the end of the current playback order.
  int nextIndex(const bool wrap) const {
    if (items_.empty()) return -1;
    if (shuffleEnabled_ && shuffleOrder_.size() == items_.size()) {
      int pos = shufflePos_;
      if (pos < 0 || pos >= static_cast<int>(shuffleOrder_.size()) ||
          shuffleOrder_[static_cast<size_t>(pos)] != currentIndex_) {
        pos = shufflePositionOf(currentIndex_);
      }
      if (pos < 0) return shuffleOrder_.empty() ? -1 : shuffleOrder_.front();
      int next = pos + 1;
      if (next >= static_cast<int>(shuffleOrder_.size())) {
        if (!wrap) return -1;
        next = 0;
      }
      return shuffleOrder_[static_cast<size_t>(next)];
    }
    if (currentIndex_ < 0 || currentIndex_ >= static_cast<int>(items_.size())) return 0;
    int next = currentIndex_ + 1;
    if (next >= static_cast<int>(items_.size())) {
      if (!wrap) return -1;
      next = 0;
    }
    return next;
  }

  int previousIndex(const bool wrap) const {
    if (items_.empty()) return -1;
    if (shuffleEnabled_ && shuffleOrder_.size() == items_.size()) {
      int pos = shufflePos_;
      if (pos < 0 || pos >= static_cast<int>(shuffleOrder_.size()) ||
          shuffleOrder_[static_cast<size_t>(pos)] != currentIndex_) {
        pos = shufflePositionOf(currentIndex_);
      }
      if (pos < 0) return shuffleOrder_.empty() ? -1 : shuffleOrder_.front();
      int prev = pos - 1;
      if (prev < 0) {
        if (!wrap) return -1;
        prev = static_cast<int>(shuffleOrder_.size()) - 1;
      }
      return shuffleOrder_[static_cast<size_t>(prev)];
    }
    if (currentIndex_ < 0 || currentIndex_ >= static_cast<int>(items_.size())) return 0;
    int prev = currentIndex_ - 1;
    if (prev < 0) {
      if (!wrap) return -1;
      prev = static_cast<int>(items_.size()) - 1;
    }
    return prev;
  }

 private:
  static uint32_t nextRandom(uint32_t& state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
  }

  void rebuildShuffle() {
    shuffleOrder_.clear();
    shuffleOrder_.reserve(items_.size());
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) shuffleOrder_.push_back(i);
    uint32_t rng = shuffleSeed_ ? shuffleSeed_ : 0x9e3779b9u;
    for (int i = static_cast<int>(shuffleOrder_.size()) - 1; i > 0; --i) {
      const uint32_t j = nextRandom(rng) % static_cast<uint32_t>(i + 1);
      std::swap(shuffleOrder_[static_cast<size_t>(i)], shuffleOrder_[static_cast<size_t>(j)]);
    }
    if (hasCurrent()) {
      const int currentPos = shufflePositionOf(currentIndex_);
      if (currentPos > 0) std::swap(shuffleOrder_[0], shuffleOrder_[static_cast<size_t>(currentPos)]);
      shufflePos_ = 0;
    } else {
      shufflePos_ = -1;
    }
  }

  int shufflePositionOf(const int itemIndex) const {
    if (itemIndex < 0) return -1;
    for (int i = 0; i < static_cast<int>(shuffleOrder_.size()); ++i) {
      if (shuffleOrder_[static_cast<size_t>(i)] == itemIndex) return i;
    }
    return -1;
  }

  void syncShufflePos() {
    if (!shuffleEnabled_) {
      shufflePos_ = -1;
      return;
    }
    shufflePos_ = hasCurrent() ? shufflePositionOf(currentIndex_) : -1;
  }

  std::vector<QueueItem> items_;
  int currentIndex_ = -1;
  bool shuffleEnabled_ = false;
  uint32_t shuffleSeed_ = 0;
  std::vector<int> shuffleOrder_;
  int shufflePos_ = -1;
};

}  // namespace audio
