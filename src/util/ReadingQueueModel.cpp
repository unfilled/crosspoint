#include "ReadingQueueModel.h"

#include <algorithm>

bool ReadingQueueModel::add(const std::string& path, const int64_t addedAt) {
  if (path.empty() || isFull() || contains(path)) return false;
  entries.push_back({path, addedAt});
  return true;
}

bool ReadingQueueModel::remove(const std::string& path) {
  const auto it = std::find_if(entries.begin(), entries.end(), [&](const ReadingQueueEntry& entry) {
    return entry.path == path;
  });
  if (it == entries.end()) return false;
  entries.erase(it);
  return true;
}

bool ReadingQueueModel::updatePath(const std::string& oldPath, const std::string& newPath) {
  if (newPath.empty() || (oldPath != newPath && contains(newPath))) return false;
  const auto it = std::find_if(entries.begin(), entries.end(), [&](const ReadingQueueEntry& entry) {
    return entry.path == oldPath;
  });
  if (it == entries.end()) return false;
  it->path = newPath;
  return true;
}

bool ReadingQueueModel::move(const size_t from, const size_t to) {
  if (from >= entries.size() || to >= entries.size()) return false;
  if (from == to) return true;
  if (from < to) {
    std::rotate(entries.begin() + from, entries.begin() + from + 1, entries.begin() + to + 1);
  } else {
    std::rotate(entries.begin() + to, entries.begin() + from, entries.begin() + from + 1);
  }
  return true;
}

bool ReadingQueueModel::contains(const std::string& path) const {
  return std::any_of(entries.begin(), entries.end(), [&](const ReadingQueueEntry& entry) {
    return entry.path == path;
  });
}
