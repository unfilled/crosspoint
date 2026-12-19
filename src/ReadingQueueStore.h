#pragma once

#include <PersistableStore.h>

#include <cstddef>
#include <cstdint>
#include <string>

#include "util/ReadingQueueModel.h"

class ReadingQueueStore : public PersistableStore<ReadingQueueStore> {
 private:
  ReadingQueueModel queue;

  ReadingQueueStore() = default;
  ~ReadingQueueStore() = default;

  friend class PersistableStore<ReadingQueueStore>;

 public:
  static const char* getFilePath() { return "/.crosspoint/reading_queue.json"; }
  void toJson(JsonDocument& doc) const;
  bool fromJson(JsonVariantConst doc);

  bool addBook(const std::string& path, int64_t addedAt);
  bool removeByPath(const std::string& path);
  bool updatePath(const std::string& oldPath, const std::string& newPath);
  bool move(size_t from, size_t to);
  bool pruneMissing();

  bool contains(const std::string& path) const { return queue.contains(path); }
  bool isFull() const { return queue.isFull(); }
  const std::vector<ReadingQueueEntry>& getEntries() const { return queue.getEntries(); }
};

#define READING_QUEUE ReadingQueueStore::getInstance()
