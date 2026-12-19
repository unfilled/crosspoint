#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct ReadingQueueEntry {
  std::string path;
  int64_t addedAt = 0;
};

// Platform-independent queue semantics. Persistence and SD checks live in
// ReadingQueueStore; this type keeps ordering and duplicate rules host-testable.
class ReadingQueueModel {
 public:
  static constexpr size_t MAX_BOOKS = 50;

  bool add(const std::string& path, int64_t addedAt);
  bool remove(const std::string& path);
  bool updatePath(const std::string& oldPath, const std::string& newPath);
  bool move(size_t from, size_t to);
  bool contains(const std::string& path) const;
  void clear() { entries.clear(); }

  const std::vector<ReadingQueueEntry>& getEntries() const { return entries; }
  size_t size() const { return entries.size(); }
  bool isFull() const { return entries.size() >= MAX_BOOKS; }

 private:
  std::vector<ReadingQueueEntry> entries;
};
