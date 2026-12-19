#include "ReadingQueueStore.h"

#include <HalStorage.h>
#include <Logging.h>

void ReadingQueueStore::toJson(JsonDocument& doc) const {
  doc["version"] = 1;
  JsonArray books = doc["books"].to<JsonArray>();
  for (const auto& entry : queue.getEntries()) {
    JsonObject obj = books.add<JsonObject>();
    obj["path"] = entry.path;
    obj["addedAt"] = entry.addedAt;
  }
}

bool ReadingQueueStore::fromJson(JsonVariantConst doc) {
  queue.clear();
  const int version = doc["version"] | 1;
  if (version != 1) {
    LOG_ERR("QUEUE", "Unsupported queue file version: %d", version);
    return false;
  }

  JsonArrayConst books = doc["books"].as<JsonArrayConst>();
  for (JsonObjectConst obj : books) {
    const char* path = obj["path"] | "";
    const int64_t addedAt = obj["addedAt"].is<int64_t>() ? obj["addedAt"].as<int64_t>() : 0;
    queue.add(path, addedAt);
  }
  LOG_DBG("QUEUE", "Loaded %u books", static_cast<unsigned>(queue.size()));
  return true;
}

bool ReadingQueueStore::addBook(const std::string& path, const int64_t addedAt) {
  if (!queue.add(path, addedAt)) return false;
  if (saveToFile()) return true;
  queue.remove(path);
  LOG_ERR("QUEUE", "Failed to persist added book: %s", path.c_str());
  return false;
}

bool ReadingQueueStore::removeByPath(const std::string& path) {
  if (!queue.remove(path)) return false;
  if (!saveToFile()) LOG_ERR("QUEUE", "Failed to persist removed book: %s", path.c_str());
  return true;
}

bool ReadingQueueStore::updatePath(const std::string& oldPath, const std::string& newPath) {
  if (!queue.updatePath(oldPath, newPath)) return false;
  if (!saveToFile()) LOG_ERR("QUEUE", "Failed to persist renamed book: %s", newPath.c_str());
  return true;
}

bool ReadingQueueStore::move(const size_t from, const size_t to) {
  if (!queue.move(from, to)) return false;
  if (from != to && !saveToFile()) LOG_ERR("QUEUE", "Failed to persist queue order");
  return true;
}

bool ReadingQueueStore::pruneMissing() {
  bool changed = false;
  for (size_t i = 0; i < queue.getEntries().size();) {
    const std::string& path = queue.getEntries()[i].path;
    if (Storage.exists(path.c_str())) {
      ++i;
      continue;
    }
    queue.remove(path);
    changed = true;
  }
  if (changed && !saveToFile()) LOG_ERR("QUEUE", "Failed to persist missing-book cleanup");
  return changed;
}
